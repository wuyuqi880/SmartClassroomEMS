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

static int parse_first_sequence(
    int argc,
    char *argv[],
    uint32_t *first_sequence)
{
    if (first_sequence == NULL)
    {
        return EINVAL;
    }

    if (argc == 1)
    {
        *first_sequence = 1U;
        return 0;
    }

    if (argc != 3 || strcmp(argv[1], "--first-seq") != 0 ||
        argv[2][0] == '\0' || argv[2][0] == '-')
    {
        return EINVAL;
    }

    errno = 0;
    char *end = NULL;
    unsigned long parsed = strtoul(argv[2], &end, 10);
    if (errno == ERANGE || end == argv[2] || *end != '\0' ||
        parsed == 0UL || parsed > UINT32_MAX)
    {
        return ERANGE;
    }

    *first_sequence = (uint32_t)parsed;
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

static int sleep_until_next_sample(void)
{
    struct timespec delay = {
        .tv_sec = SENSOR_INTERVAL_MS / 1000,
        .tv_nsec = (long)(SENSOR_INTERVAL_MS % 1000) * 1000000L
    };

    while (nanosleep(&delay, &delay) == -1)
    {
        if (errno != EINTR)
        {
            return errno;
        }

        if (atomic_load_explicit(&shutdown_requested, memory_order_relaxed))
        {
            break;
        }
    }

    return 0;
}

int main(int argc, char *argv[])
{
    pthread_t building_threads[TOTAL_BUILDINGS];
    BuildingThreadArgs thread_args[TOTAL_BUILDINGS];
    int created_threads = 0;
    int exit_status = 0;
    int all_created_threads_joined = 1;
    ems_publisher_t publisher = {.coid = -1, .next_seq = 1U};
    int publisher_open = 0;
    int sequence_exhausted = 0;
    uint64_t publisher_retry_at_ns = 0U;
    unsigned int active_anomalies[TOTAL_CLASSROOMS] = {0U};
    unsigned int pending_anomalies[TOTAL_CLASSROOMS] = {0U};

    int status = parse_first_sequence(argc, argv, &publisher.next_seq);
    if (status != 0)
    {
        fprintf(stderr,
                "Usage: %s [--first-seq positive_uint32] (error %d)\n",
                argv[0],
                status);
        return EXIT_FAILURE;
    }

    atomic_init(&shutdown_requested, false);

    status = install_shutdown_handlers();

    if (status != 0)
    {
        fprintf(stderr, "Failed to install shutdown handlers: %d\n", status);
        return 1;
    }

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

    status = actuator_init(LOCK_PI_MUTEX);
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

        status = pthread_create(
            &building_threads[i],
            NULL,
            building_sensor_thread,
            &thread_args[i]
        );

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
    }

    while (!atomic_load_explicit(&shutdown_requested, memory_order_relaxed))
    {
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
            const uint32_t local_sequence = publisher.next_seq == 0U
                ? 1U : publisher.next_seq;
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

            if (!publisher_open && !sequence_exhausted &&
                now_ns >= publisher_retry_at_ns)
            {
                if (ems_publisher_open(&publisher, publisher.next_seq) == 0)
                {
                    publisher_open = 1;
                    printf("Sensor publisher connected; next sequence=%u\n",
                           publisher.next_seq);
                }
                else
                {
                    int error_status = errno;
                    fprintf(stderr,
                            "Sensor publisher connect failed: %d; retrying in 1 s\n",
                            error_status);
                    schedule_publisher_retry(&publisher_retry_at_ns);
                }
            }

            for (size_t i = 0; i < TOTAL_CLASSROOMS; i++)
            {
                const unsigned int current =
                    sensor_reading_anomaly_flags(&snapshot[i]);
                pending_anomalies[i] |= current & ~active_anomalies[i];
                const unsigned int recovered = active_anomalies[i] & ~current;
                if (recovered != 0U)
                {
                    printf("Sensor anomaly recovered: room_id=%u flags=0x%x\n",
                           (unsigned int)i + 1U,
                           recovered);
                }
                active_anomalies[i] = current;
            }

            if (publisher_open)
            {
                int alert_failed = 0;
                for (size_t i = 0; i < TOTAL_CLASSROOMS; i++)
                {
                    if (pending_anomalies[i] == 0U)
                    {
                        continue;
                    }

                    const int alert_value =
                        (int)(((uint32_t)i + 1U) << 8) |
                        (int)pending_anomalies[i];
                    if (ems_publisher_alert(
                            publisher.coid,
                            PULSE_ANOMALY,
                            alert_value
                        ) == -1)
                    {
                        int error_status = errno;
                        fprintf(stderr,
                                "Sensor anomaly alert failed: %d; reconnecting\n",
                                error_status);
                        ems_publisher_close(&publisher);
                        publisher_open = 0;
                        schedule_publisher_retry(&publisher_retry_at_ns);
                        alert_failed = 1;
                        break;
                    }

                    pending_anomalies[i] = 0U;
                }

                if (!alert_failed)
                {
                    const uint32_t sequence = publisher.next_seq;
                    ems_reply_t reply = {0};
                    uint64_t rtt_ns = 0U;
                    int send_status = ems_publisher_send(
                        &publisher,
                        &batch,
                        &reply,
                        &rtt_ns
                    );

                    if (send_status == -1)
                    {
                        int error_status = errno;
                        fprintf(stderr,
                                "Sensor telemetry transport failed at sequence %u: %d; reconnecting\n",
                                sequence,
                                error_status);
                        ems_publisher_close(&publisher);
                        publisher_open = 0;
                        schedule_publisher_retry(&publisher_retry_at_ns);
                    }
                    else if (reply.status != EMS_OK)
                    {
                        fprintf(stderr,
                                "Broker rejected sensor batch sequence %u: status=%s (%u)\n",
                                sequence,
                                ems_status_name(reply.status),
                                reply.status);
                    }
                    else
                    {
                        printf("Sensor batch accepted: sequence=%u rtt_ns=%" PRIu64 "\n",
                               sequence,
                               rtt_ns);
                    }

                    if (publisher.next_seq == 0U)
                    {
                        fprintf(stderr,
                                "Sensor publisher sequence exhausted; no further batches will be sent\n");
                        sequence_exhausted = 1;
                        ems_publisher_close(&publisher);
                        publisher_open = 0;
                    }
                }
            }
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

        status = sleep_until_next_sample();
        if (status != 0)
        {
            fprintf(stderr, "Publisher loop sleep failed: %d\n", status);
            exit_status = 1;
            atomic_store_explicit(
                &shutdown_requested,
                true,
                memory_order_relaxed
            );
            break;
        }
    }

    if (publisher_open)
    {
        ems_publisher_close(&publisher);
    }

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
        actuator_report(NULL);
        watchdog_report(NULL);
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
