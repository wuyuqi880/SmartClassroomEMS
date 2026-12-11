#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "publisher.h"
#include "sensors.h"
#include "telemetry.h"
#include "actuator_adapter.h"
#include "actuator.h"
#include "simulation_time.h"
#include <sched.h>
#include <sys/stat.h>

static atomic_bool shutdown_requested;

#if ATOMIC_BOOL_LOCK_FREE != 2
#error "The signal handler requires lock-free atomic_bool operations"
#endif

static void handle_shutdown_signal(int signal_number)
{
    (void)signal_number;
    atomic_store_explicit(&shutdown_requested, true, memory_order_relaxed);
}

static int install_shutdown_handlers(void)
{
    struct sigaction action = {0};
    action.sa_handler = handle_shutdown_signal;

    if (sigemptyset(&action.sa_mask) == -1)
    {
        return errno;
    }

    if (sigaction(SIGINT, &action, NULL) == -1)
    {
        return errno;
    }

    if (sigaction(SIGTERM, &action, NULL) == -1)
    {
        return errno;
    }

    return 0;
}

typedef struct {
    uint32_t first_seq;
    lock_mode_t lock_mode;
    int experiment_hold;
    uint32_t seconds;
    const char *timing_dir;
} run_options_t;

static int parse_positive(const char *s, uint32_t *out) {
    char *end=NULL;
    if (!s || !*s || *s=='-') return EINVAL;
    errno=0;
    unsigned long long n=strtoull(s,&end,10);
    if(errno || *end || n==0 || n>UINT32_MAX) return EINVAL;
    *out=(uint32_t)n;
    return 0;
}
static int parse_options(int argc,char **argv,run_options_t *o) {
    for(int i=1;i<argc;i++) {
        if(i+1>=argc) return EINVAL;
        if(!strcmp(argv[i],"--first-seq")) {
            if(parse_positive(argv[++i],&o->first_seq)) return EINVAL;
        } else if(!strcmp(argv[i],"--seconds")) {
            if(parse_positive(argv[++i],&o->seconds) || o->seconds>180) return EINVAL;
        } else if(!strcmp(argv[i],"--timing-dir")) {
            o->timing_dir=argv[++i];
            if(!*o->timing_dir || strlen(o->timing_dir)>400) return EINVAL;
        } else if(!strcmp(argv[i],"--experiment-lock")) {
            const char *mode=argv[++i];
            if(!strcmp(mode,"sem")) o->lock_mode=LOCK_SEM;
            else if(!strcmp(mode,"mutex")) o->lock_mode=LOCK_PI_MUTEX;
            else return EINVAL;
            o->experiment_hold=1;
        } else return EINVAL;
    }
    if(o->experiment_hold && (!o->seconds || !o->timing_dir)) return EINVAL;
    return 0;
}
static int monotonic_now_ns(uint64_t *now_ns)
{
    if (now_ns == NULL)
    {
        return EINVAL;
    }

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    {
        return errno;
    }

    if (now.tv_sec < 0 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000L)
    {
        return EINVAL;
    }

    const uint64_t seconds = (uint64_t)now.tv_sec;
    const uint64_t nanoseconds = (uint64_t)now.tv_nsec;
    const uint64_t scale = UINT64_C(1000000000);
    if (seconds > (UINT64_MAX - nanoseconds) / scale)
    {
        return EOVERFLOW;
    }

    *now_ns = seconds * scale + nanoseconds;
    return 0;
}

static void schedule_publisher_retry(uint64_t *retry_at_ns)
{
    uint64_t now_ns;
    if (monotonic_now_ns(&now_ns) != 0)
    {
        *retry_at_ns = UINT64_MAX;
        return;
    }

    const uint64_t retry_delay_ns = UINT64_C(1000000000);
    *retry_at_ns = UINT64_MAX - now_ns < retry_delay_ns
        ? UINT64_MAX
        : now_ns + retry_delay_ns;
}

#define SENSOR_WORKER_PRIO 40
#define PUBLISHER_PRIO 25
#define PUBLISH_PERIOD_NS UINT64_C(500000000)

typedef struct {
    pthread_mutex_t lock;
    ems_batch_t latest;
    unsigned pending[TOTAL_CLASSROOMS];
    unsigned active[TOTAL_CLASSROOMS];
    int have;
    uint32_t first_seq;
    int result;
    int experiment_hold;
} publisher_mailbox_t;

static int wait_period(uint64_t *deadline, uint64_t period)
{
    uint64_t now;
    int e = monotonic_now_ns(&now);
    if (e) return e;
    if (!*deadline) *deadline = now;
    *deadline += period;
    if (*deadline <= now) *deadline = now + period;
    struct timespec ts = { .tv_sec = (time_t)(*deadline / UINT64_C(1000000000)),
                           .tv_nsec = (long)(*deadline % UINT64_C(1000000000)) };
    do {
        e = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    } while (e == EINTR && !atomic_load(&shutdown_requested));
    return e == EINTR && atomic_load(&shutdown_requested) ? 0 : e;
}

static int mailbox_init(publisher_mailbox_t *m)
{
    pthread_mutexattr_t attr;
    int e = pthread_mutexattr_init(&attr);
    if (e) return e;
    e = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    if (!e) e = pthread_mutex_init(&m->lock, &attr);
    pthread_mutexattr_destroy(&attr);
    return e;
}

static int mailbox_submit(publisher_mailbox_t *m, const ems_batch_t *batch,
                          const SensorReading readings[TOTAL_CLASSROOMS])
{
    int e = pthread_mutex_lock(&m->lock);
    if (e) return e;
    m->latest = *batch;
    m->have = 1;
    for (size_t i=0;i<TOTAL_CLASSROOMS;i++) {
        unsigned current = sensor_reading_anomaly_flags(&readings[i]);
        m->pending[i] |= current & ~m->active[i];
        m->active[i] = current;
    }
    return pthread_mutex_unlock(&m->lock);
}

static void *publisher_worker(void *arg)
{
    publisher_mailbox_t *m = arg;
    ems_publisher_t pub = {.coid = -1, .next_seq = m->first_seq};
    unsigned pending[TOTAL_CLASSROOMS] = {0};
    uint64_t deadline = 0, retry_at = 0;
    int open = 0;
    int policy=0, priority=0;
    m->result=act_get_thread_schedule(pthread_self(),&policy,&priority);
    if(m->result || policy!=SCHED_FIFO || priority!=PUBLISHER_PRIO) {
        if(!m->result) m->result=EINVAL;
        fputs("Publisher scheduling verification failed\n",stderr);
        atomic_store(&shutdown_requested,true);
        return NULL;
    }
    printf("[publisher] actual FIFO priority %d, period 500 ms\n",priority);
    while (!atomic_load(&shutdown_requested)) {
        uint64_t now;
        int e = monotonic_now_ns(&now);
        if (e) { m->result=e; break; }
        ems_batch_t batch;
        e = pthread_mutex_lock(&m->lock);
        if (e) {m->result=e;break;}
        int have = m->have;
        if (have) batch=m->latest;
        for (size_t i=0;i<TOTAL_CLASSROOMS;i++) {
            pending[i] |= m->pending[i];
            m->pending[i]=0;
        }
        e=pthread_mutex_unlock(&m->lock);
        if(e){m->result=e;break;}
        if (have && !open && now >= retry_at) {
            if (ems_publisher_open(&pub, pub.next_seq) == 0) {
                open=1;
                printf("Sensor publisher connected; next sequence=%u\n", pub.next_seq);
            } else {
                perror("Sensor publisher connect; retrying");
                schedule_publisher_retry(&retry_at);
            }
        }
        if (have && open) {
            if(m->experiment_hold) {
                /* Deliberate bounded load on the actuator state lock. No IPC
                   or mailbox lock is held here. Normal mode omits this hold. */
                state_lock();
                busy_ns(UINT64_C(10000000));
                state_unlock();
            }
            for (size_t i=0;i<TOTAL_CLASSROOMS;i++) {
                if (!pending[i]) continue;
                int value=(int)(((uint32_t)i+1U)<<8)|(int)pending[i];
                if (ems_publisher_alert(pub.coid,PULSE_ANOMALY,value)==-1) {
                    perror("Sensor anomaly alert; reconnecting");
                    ems_publisher_close(&pub);open=0;
                    schedule_publisher_retry(&retry_at);break;
                }
                pending[i]=0;
            }
            if (open) {
                uint32_t sequence=pub.next_seq;
                ems_reply_t reply={0}; uint64_t rtt=0;
                if (ems_publisher_send(&pub,&batch,&reply,&rtt)==-1) {
                    perror("Sensor telemetry transport; reconnecting");
                    ems_publisher_close(&pub);open=0;
                    schedule_publisher_retry(&retry_at);
                } else if(reply.status!=EMS_OK) {
                    fprintf(stderr,"Broker rejected source-1 sequence %u: %s\n",sequence,ems_status_name(reply.status));
                    if(reply.status==EMS_REPLAY) {
                        fputs("Stop publisher and restart with a fresh broker or a correct --first-seq.\n",stderr);
                        m->result=EPROTO;break;
                    }
                } else {
                    printf("Sensor batch accepted: sequence=%u rtt_ns=%" PRIu64 "\n",sequence,rtt);
                }
                if (!pub.next_seq) {m->result=EOVERFLOW;break;}
            }
        }
        e=wait_period(&deadline,PUBLISH_PERIOD_NS);
        if(e){m->result=e;break;}
    }
    if(open) ems_publisher_close(&pub);
    if(m->result) atomic_store(&shutdown_requested,true);
    return NULL;
}
int main(int argc, char *argv[])
{
    pthread_t building_threads[TOTAL_BUILDINGS];
    BuildingThreadArgs thread_args[TOTAL_BUILDINGS];
    int created_threads = 0;
    int exit_status = 0;
    int all_created_threads_joined = 1;
    publisher_mailbox_t mailbox = {0};
    pthread_t publisher_thread;
    int publisher_started = 0, mailbox_ready = 0;
    uint64_t control_deadline = 0;
    uint32_t local_sequence = 1U;

    run_options_t options={.first_seq=1U,.lock_mode=LOCK_PI_MUTEX};
    int status=parse_options(argc,argv,&options);
    mailbox.first_seq=options.first_seq;
    mailbox.experiment_hold=options.experiment_hold;
    if (status != 0)
    {
        fprintf(stderr,
                "Usage: %s [--first-seq N] [--seconds 1..180] [--timing-dir NEW_DIR] [--experiment-lock sem|mutex] (error %d)\n",
                argv[0],
                status);
        return EXIT_FAILURE;
    }

    if(options.timing_dir && mkdir(options.timing_dir,0755)!=0) {
        perror("Create NEW timing output directory"); return EXIT_FAILURE;
    }
    atomic_init(&shutdown_requested, false);

    status = install_shutdown_handlers();

    if (status != 0)
    {
        fprintf(stderr, "Failed to install shutdown handlers: %d\n", status);
        return 1;
    }

    struct sched_param coordinator_sched = {.sched_priority=SENSOR_WORKER_PRIO};
    status=pthread_setschedparam(pthread_self(),SCHED_FIFO,&coordinator_sched);
    if(status) {
        fprintf(stderr,"Control coordinator FIFO setup failed: %d\n",status);
        return 1;
    }
    int policy=0, priority=0;
    status=act_get_thread_schedule(pthread_self(),&policy,&priority);
    if(status || policy!=SCHED_FIFO || priority!=SENSOR_WORKER_PRIO) {
        fputs("Control coordinator scheduling verification failed\n",stderr);
        return 1;
    }
    printf("[control] FIFO priority %d, 100 ms snapshot loop\n",priority);
    status = sensor_module_init();

    if (status != 0)
    {
        fprintf(stderr, "Sensor module initialization failed: %d\n", status);
        int cleanup_status = sensor_module_shutdown();

        if (cleanup_status != 0)
        {
            fprintf(stderr, "Sensor module cleanup failed: %d\n", cleanup_status);
        }

        return 1;
    }

    if(options.experiment_hold)
        printf("[experiment] publisher holds actuator state lock for 10ms; lock=%s\n",
               options.lock_mode==LOCK_SEM?"semaphore":"PI mutex");
    status = actuator_init(options.lock_mode);
    if (status != 0)
    {
        fprintf(stderr, "Actuator initialization failed: %d\n", status);
        sensor_module_shutdown();
        return 1;
    }

    status = actuator_start();
    if (status != 0)
    {
        fprintf(stderr, "Actuator thread start failed: %d\n", status);
        int cleanup_status = actuator_destroy();
        if (cleanup_status != 0)
            fprintf(stderr, "Actuator cleanup failed: %d\n", cleanup_status);
        cleanup_status = sensor_module_shutdown();
        if (cleanup_status != 0)
            fprintf(stderr, "Sensor module cleanup failed: %d\n", cleanup_status);
        return 1;
    }

    status = watchdog_start();
    if (status != 0)
    {
        fprintf(stderr, "Watchdog thread start failed: %d\n", status);
        int stop_status = actuator_stop();
        if (stop_status != 0)
            fprintf(stderr, "Actuator thread join failed: %d\n", stop_status);
        int destroy_status = actuator_destroy();
        if (destroy_status != 0)
            fprintf(stderr, "Actuator cleanup failed: %d\n", destroy_status);
        int sensor_cleanup_status = sensor_module_shutdown();
        if (sensor_cleanup_status != 0)
            fprintf(stderr, "Sensor module cleanup failed: %d\n", sensor_cleanup_status);
        return 1;
    }

    status = mailbox_init(&mailbox);
    if (status != 0) {
        fprintf(stderr,"Publisher mailbox initialization failed: %d\n",status);
        exit_status=1;
        atomic_store(&shutdown_requested,true);
    } else {
        mailbox_ready=1;
        status=act_spawn(&publisher_thread,PUBLISHER_PRIO,publisher_worker,&mailbox);
        if(status) {
            fprintf(stderr,"Publisher start failed: %d\n",status);
            exit_status=1;atomic_store(&shutdown_requested,true);
        } else publisher_started=1;
    }

    printf("\nStarting building sensor threads...\n");
    printf("Press Ctrl+C to stop the application.\n");

    /* Create one thread for each building */
    for (int i = 0; i < TOTAL_BUILDINGS; i++)
    {
        if (atomic_load_explicit(&shutdown_requested, memory_order_relaxed))
        {
            break;
        }

        thread_args[i].building_id = i + 1;
        thread_args[i].shutdown_requested = &shutdown_requested;
        thread_args[i].status = 0;

        status = act_spawn(&building_threads[i], SENSOR_WORKER_PRIO,
                           building_sensor_thread, &thread_args[i]);

        if (status != 0)
        {
            fprintf(
                stderr,
                "Failed to create Building %d thread. Error: %d\n",
                i + 1,
                status
            );

            atomic_store_explicit(&shutdown_requested, true, memory_order_relaxed);
            exit_status = 1;
            break;
        }

        created_threads++;
        status=act_get_thread_schedule(building_threads[i],&policy,&priority);
        if(status || policy!=SCHED_FIFO || priority!=SENSOR_WORKER_PRIO) {
            fprintf(stderr,"Building %d scheduling verification failed\n",i+1);
            atomic_store(&shutdown_requested,true);
            exit_status=1;
            break;
        }
        printf("[sensor] Building %d actual FIFO priority %d\n",i+1,priority);
    }

    uint64_t experiment_start=0;
    if(monotonic_now_ns(&experiment_start)) {
        exit_status=1;atomic_store(&shutdown_requested,true);
    }
    while (!atomic_load_explicit(&shutdown_requested, memory_order_relaxed))
    {
        if(options.seconds) {
            uint64_t current;
            if(monotonic_now_ns(&current)) {exit_status=1;break;}
            if(current-experiment_start >= (uint64_t)options.seconds*UINT64_C(1000000000)) break;
        }
        SensorReading snapshot[TOTAL_CLASSROOMS];
        status = sensor_data_buffer_get_latest_snapshot(snapshot);

        if (status == 0)
        {
            uint64_t now_ns;
            status = monotonic_now_ns(&now_ns);
            if (status != 0)
            {
                fprintf(stderr, "Monotonic clock read failed: %d\n", status);
                exit_status = 1;
                atomic_store_explicit(
                    &shutdown_requested,
                    true,
                    memory_order_relaxed
                );
                break;
            }

            ems_batch_t batch;

            const uint64_t release_ns = now_ns;
            status = sensor_actuator_process_snapshot(
                snapshot,
                local_sequence,
                release_ns,
                &batch
            );
            if (status != 0)
            {
                fprintf(stderr, "Sensor-to-actuator processing failed: %d\n", status);
                exit_status = 1;
                atomic_store_explicit(&shutdown_requested, true, memory_order_relaxed);
                break;
            }

            status=mailbox_submit(&mailbox,&batch,snapshot);
            if(status) {
                fprintf(stderr,"Publisher mailbox submit failed: %d\n",status);
                exit_status=1;atomic_store(&shutdown_requested,true);break;
            }
            if(++local_sequence==0U) local_sequence=1U;
        }
        else if (status != EAGAIN)
        {
            fprintf(stderr, "Sensor snapshot failed: %d\n", status);
            exit_status = 1;
            atomic_store_explicit(
                &shutdown_requested,
                true,
                memory_order_relaxed
            );
            break;
        }

        status = wait_period(&control_deadline, (uint64_t)SENSOR_INTERVAL_MS * UINT64_C(1000000));
        if (status != 0)
        {
            fprintf(stderr, "Control loop sleep failed: %d\n", status);
            exit_status = 1;
            atomic_store_explicit(
                &shutdown_requested,
                true,
                memory_order_relaxed
            );
            break;
        }
    }

    atomic_store(&shutdown_requested,true);
    if(publisher_started) {
        status=pthread_join(publisher_thread,NULL);
        if(status) {
            fprintf(stderr,"Publisher join failed: %d\n",status);
            exit_status=1;
            mailbox_ready=0; /* leave intact if worker may still access it */
        } else if(mailbox.result) exit_status=1;
    }
    if(mailbox_ready && pthread_mutex_destroy(&mailbox.lock)) exit_status=1;

    for (int i = 0; i < created_threads; i++)
    {
        status = pthread_join(building_threads[i], NULL);

        if (status != 0)
        {
            fprintf(
                stderr,
                "Failed to join Building %d thread: %d\n",
                i + 1,
                status
            );
            all_created_threads_joined = 0;
            exit_status = 1;
            continue;
        }

        if (thread_args[i].status != 0)
        {
            fprintf(
                stderr,
                "Building %d sensor worker failed: %d\n",
                i + 1,
                thread_args[i].status
            );
            exit_status = 1;
        }
    }

    status = watchdog_stop();
    if (status != 0)
    {
        fprintf(stderr, "Watchdog thread join failed: %d\n", status);
        exit_status = 1;
    }
    int actuator_join_status = actuator_stop();
    if (actuator_join_status != 0)
    {
        fprintf(stderr, "Actuator thread join failed: %d\n", actuator_join_status);
        exit_status = 1;
    }
    if (status == 0 && actuator_join_status == 0)
    {
        char actuator_csv[512], watchdog_csv[512];
        if(options.timing_dir) {
            snprintf(actuator_csv,sizeof actuator_csv,"%s/actuator.csv",options.timing_dir);
            snprintf(watchdog_csv,sizeof watchdog_csv,"%s/watchdog.csv",options.timing_dir);
        }
        actuator_report(options.timing_dir?actuator_csv:NULL);
        watchdog_report(options.timing_dir?watchdog_csv:NULL);
    }
    int actuator_cleanup_status = actuator_destroy();
    if (actuator_cleanup_status != 0)
    {
        fprintf(stderr, "Actuator synchronization cleanup failed: %d\n",
                actuator_cleanup_status);
        exit_status = 1;
    }

    if (all_created_threads_joined)
    {
        status = sensor_module_shutdown();

        if (status != 0)
        {
            fprintf(stderr, "Sensor module shutdown failed: %d\n", status);
            exit_status = 1;
        }
    }
    else
    {
        fprintf(
            stderr,
            "Sensor resources left intact because a building thread may still be active.\n"
        );
    }

    return exit_status;
}
