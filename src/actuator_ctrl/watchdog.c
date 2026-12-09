#define _GNU_SOURCE
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include "actuator.h"
#include "config.h"
#ifdef __QNX__
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include "protocol.h"
#endif

extern atomic_ullong act_heartbeat_ns;
static pthread_t wd_tid;
static volatile int wd_run, wd_started;
static volatile unsigned wd_alarms;

static void *watchdog_thread(void *arg) {
    (void)arg;
    int coid = -1, latched = 0;
    (void)coid;
#ifdef __QNX__
    coid = name_open(BROKER_NAME, 0);
    if (coid < 0) perror("[watchdog] name_open (broker not running? alarms will only be logged)");
#endif
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    while (wd_run) {
        next.tv_nsec += WD_PERIOD_MS * 1000000L;
        if (next.tv_nsec >= 1000000000L) { next.tv_sec++; next.tv_nsec -= 1000000000L; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        uint64_t age = now_ns() - atomic_load(&act_heartbeat_ns);
        if (age > (uint64_t)WD_TIMEOUT_MS * 1000000ULL) {
            if (!latched) {                       /* one alarm per stall */
                latched = 1; wd_alarms++;
                printf("[watchdog] ALARM actuator heartbeat age=%.1f ms\n", age / 1e6);
#ifdef __QNX__
                if (coid >= 0 && MsgSendPulse(coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_ALARM, (int)wd_alarms) < 0)
                    perror("[watchdog] MsgSendPulse");
#endif
            }
        } else if (latched) {
            latched = 0;
            printf("[watchdog] actuator recovered\n");
        }
    }
#ifdef __QNX__
    if (coid >= 0) name_close(coid);
#endif
    return NULL;
}

int watchdog_start(void) {
    wd_run = 1;
    int e = act_spawn(&wd_tid, WD_PRIO, watchdog_thread, NULL);
    if (!e) wd_started = 1;
    return e;
}
void watchdog_stop(void) {
    if (!wd_started) return;
    wd_run = 0; pthread_join(wd_tid, NULL); wd_started = 0;
    printf("[watchdog] total alarms=%u\n", wd_alarms);
}
