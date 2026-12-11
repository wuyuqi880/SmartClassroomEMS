#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include "actuator.h"
#ifdef __QNX__
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include "protocol.h"
#endif

extern atomic_ullong act_pending_ns;
typedef struct { uint64_t release_ns, start_ns, finish_ns; } wd_sample_t;
static wd_sample_t wlog[WD_LOG_MAX];
static int nwlog;
static pthread_t wd_tid;
static atomic_bool wd_run;
static int wd_started;
static atomic_uint wd_alarms;

/* Every 50 ms: if an actuation request has been pending longer than D1 = 20 ms,
 * count a deadline miss, log it and send PULSE_ALARM to the broker (FR6). */
static void *watchdog_thread(void *arg) {
    (void)arg;
    int coid = -1; unsigned long long last_alarm = 0;
    (void)coid;
#ifdef __QNX__
    coid = name_open(BROKER_NAME, 0);
    if (coid < 0) perror("[watchdog] name_open (broker not running, alarms are only logged)");
#endif
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    while (atomic_load_explicit(&wd_run, memory_order_acquire)) {
        next.tv_nsec += WD_PERIOD_MS * 1000000L;
        if (next.tv_nsec >= 1000000000L) { next.tv_sec++; next.tv_nsec -= 1000000000L; }
        uint64_t sched = (uint64_t)next.tv_sec * 1000000000ULL + (uint64_t)next.tv_nsec;
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        if (!atomic_load_explicit(&wd_run, memory_order_acquire)) break;
        uint64_t st = now_ns();

        unsigned long long rel = atomic_load(&act_pending_ns);
        if (rel && st - rel > ACT_DEADLINE_NS && rel != last_alarm) {
            last_alarm = rel;
            unsigned alarm_number = atomic_fetch_add_explicit(
                &wd_alarms, 1U, memory_order_relaxed) + 1U;
            printf("[watchdog] ALARM actuation pending %.1f ms (D=%.0f ms)\n",
                   (st - rel) / 1e6, ACT_DEADLINE_NS / 1e6);
#ifdef __QNX__
            if (coid >= 0 && MsgSendPulse(coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_ALARM, (int)alarm_number) < 0)
                perror("[watchdog] MsgSendPulse");
#else
            (void)alarm_number;
#endif
        }
        uint64_t fin = now_ns();
        if (nwlog < WD_LOG_MAX) { wlog[nwlog].release_ns = sched; wlog[nwlog].start_ns = st; wlog[nwlog].finish_ns = fin; nwlog++; }
    }
#ifdef __QNX__
    if (coid >= 0) name_close(coid);
#endif
    return NULL;
}

int watchdog_start(void) {
    if (wd_started) return EALREADY;
    nwlog = 0;
    atomic_init(&wd_alarms, 0U);
    atomic_init(&wd_run, true);
    int e = act_spawn(&wd_tid, WD_PRIO, watchdog_thread, NULL);
    if (!e) wd_started = 1;
    else atomic_store_explicit(&wd_run, false, memory_order_release);
    return e;
}
int watchdog_stop(void) {
    if (!wd_started) return 0;
    atomic_store_explicit(&wd_run, false, memory_order_release);
    int e = pthread_join(wd_tid, NULL);
    if (!e) wd_started = 0;
    return e;
}
unsigned watchdog_alarms(void) { return atomic_load_explicit(&wd_alarms, memory_order_relaxed); }

int watchdog_get_schedule(int *policy, int *priority) {
    if (!wd_started) return ESRCH;
    return act_get_thread_schedule(wd_tid, policy, priority);
}

void watchdog_report(const char *csv_path) {
    uint64_t max_r = 0, max_x = 0;
    FILE *f = csv_path ? fopen(csv_path, "w") : NULL;
    if (f) fprintf(f, "release_ns,start_ns,finish_ns,response_ms,exec_ms\n");
    for (int i = 0; i < nwlog; i++) {
        uint64_t r = wlog[i].finish_ns - wlog[i].release_ns, x = wlog[i].finish_ns - wlog[i].start_ns;
        if (r > max_r) max_r = r;
        if (x > max_x) max_x = x;
        if (f) fprintf(f, "%llu,%llu,%llu,%.3f,%.3f\n", (unsigned long long)wlog[i].release_ns,
                       (unsigned long long)wlog[i].start_ns, (unsigned long long)wlog[i].finish_ns, r / 1e6, x / 1e6);
    }
    if (f) fclose(f);
    printf("[watchdog] alarms=%u iterations=%d max response ms=%.3f max execution ms=%.3f\n",
           watchdog_alarms(), nwlog, max_r / 1e6, max_x / 1e6);
}
