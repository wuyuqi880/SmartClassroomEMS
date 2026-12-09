#define _GNU_SOURCE
/* Stand-alone test harness for Member 2. It plays the sensor role so the
 * actuator and watchdog can be tested before the sensor module exists.
 *   --no-inherit   baseline run (PTHREAD_PRIO_NONE)
 *   --inversion    force a priority inversion (needs a one-CPU target)
 *   --stall        freeze the actuator once to trigger the watchdog
 *   --seconds N    run length (default 10)                          */
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "actuator.h"

static sem_t semL, semH;
static volatile int run = 1;

static void *low_thread(void *a) {          /* priority 10: holds the shared lock */
    (void)a;
    while (1) {
        sem_wait(&semL);
        if (!run) break;
        pthread_mutex_lock(actuator_state_lock());
        busy_ns(10000000ULL);                /* 10 ms inside the critical section */
        pthread_mutex_unlock(actuator_state_lock());
    }
    return NULL;
}
static void *hog_thread(void *a) {          /* priority 30: unrelated CPU load */
    (void)a;
    while (1) {
        sem_wait(&semH);
        if (!run) break;
        busy_ns(60000000ULL);                /* 60 ms burst */
    }
    return NULL;
}

int main(int argc, char **argv) {
    int inherit = 1, inversion = 0, stall = 0, seconds = 10;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-inherit")) inherit = 0;
        else if (!strcmp(argv[i], "--inversion")) inversion = 1;
        else if (!strcmp(argv[i], "--stall")) stall = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
    }
    printf("[demo] protocol=%s inversion_scenario=%d stall=%d seconds=%d\n",
           inherit ? "PTHREAD_PRIO_INHERIT" : "PTHREAD_PRIO_NONE", inversion, stall, seconds);

    if (actuator_init(inherit)) { perror("actuator_init"); return 1; }
    sem_init(&semL, 0, 0); sem_init(&semH, 0, 0);

    struct sched_param sp = { .sched_priority = 40 };     /* sensor stand-in */
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp))
        fprintf(stderr, "[demo] could not set main thread to priority 40\n");

    pthread_t tl, th;
    if (inversion) { act_spawn(&tl, 10, low_thread, NULL); act_spawn(&th, 30, hog_thread, NULL); }
    if (actuator_start()) { perror("actuator_start"); return 1; }
    if (watchdog_start()) { perror("watchdog_start"); return 1; }

    uint64_t end = now_ns() + (uint64_t)seconds * 1000000000ULL;
    int n = 0, stalled = 0;
    while (now_ns() < end) {
        if (inversion) { sem_post(&semL); usleep(3000); sem_post(&semH); }
        if (stall && !stalled && n == 20) { actuator_inject_stall_ms(400); stalled = 1; }
        actuator_post_breach((uint32_t)(n % 15), 29000 + (n % 5) * 100);
        n++;
        usleep(150000);
    }
    run = 0;
    if (inversion) { sem_post(&semL); sem_post(&semH); pthread_join(tl, NULL); pthread_join(th, NULL); }
    watchdog_stop();
    actuator_stop();
    actuator_report(inherit ? "actuator_log_inherit.csv" : "actuator_log_baseline.csv");
    return 0;
}
