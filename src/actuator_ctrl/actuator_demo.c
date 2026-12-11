#define _GNU_SOURCE
/* Stand-alone harness for Member 2. It plays the sensor and publisher roles so
 * the actuator and watchdog can be measured before the other modules exist.
 *   --lock none|sem|mutex   Run A | Run B | Run C lock type   (default mutex)
 *   --inversion             publisher holds the lock 10 ms, fault load bursts 150 ms
 *   --delay                 delay the actuator once (watchdog test, FR6)
 *   --seconds N             run length, default 144 (one simulated school day)
 *   --out DIR               directory for actuator.csv and watchdog.csv (default .)
 *   --selftest              table-driven check of the decision rule (FR4)       */
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "actuator.h"

static sem_t semL, semH;
static atomic_bool run;

static void *publisher_thread(void *a) {      /* priority 25: holds the lock 10 ms */
    (void)a;
    while (1) {
        sem_wait(&semL);
        if (!atomic_load_explicit(&run, memory_order_acquire)) break;
        state_lock();
        busy_ns(10000000ULL);
        state_unlock();
    }
    return NULL;
}
static void *fault_load_thread(void *a) {     /* priority 30: 150 ms CPU burst */
    (void)a;
    while (1) {
        sem_wait(&semH);
        if (!atomic_load_explicit(&run, memory_order_acquire)) break;
        busy_ns(150000000ULL);
    }
    return NULL;
}

static int selftest(void) {
    static const struct { int occ; int temp; int lamp, ac; } t[] = {
        {0, 20000, 0, 0}, {0, 30000, 0, 0}, {1, 20000, 1, 0},
        {1, 24000, 1, 0}, {1, 24001, 1, 1}, {1, 30000, 1, 1},
    };
    int fails = 0;
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        uint8_t l, a; act_decide((uint8_t)t[i].occ, t[i].temp, &l, &a);
        int ok = (l == t[i].lamp && a == t[i].ac);
        printf("%s occ=%d temp=%d -> lamp=%d ac=%d (expected %d %d)\n", ok ? "PASS" : "FAIL",
               t[i].occ, t[i].temp, l, a, t[i].lamp, t[i].ac);
        fails += !ok;
    }
    printf("RESULT %d/%d passed\n", (int)(sizeof t / sizeof t[0]) - fails, (int)(sizeof t / sizeof t[0]));
    return fails ? 1 : 0;
}

static void commit_sample(uint64_t ts, int n) {   /* sensor stand-in: write all 15 rooms */
    state_lock();
    for (int i = 0; i < ROOM_COUNT; i++) {
        room_state_t *r = &room_state[i];
        r->seq_begin++;
        r->timestamp_ns = ts;
        r->occupied = (uint8_t)(((n / 10) + i) % 3 != 0);
        r->room_temp_mc = 22000 + ((n + i * 7) % 9) * 600;
        r->outdoor_temp_mc = 31000;
        r->reserved = 0U;
        r->seq_end = r->seq_begin;
    }
    state_unlock();
}

int main(int argc, char **argv) {
    lock_mode_t mode = LOCK_PI_MUTEX; int inversion = 0, delay = 0, seconds = 144;
    const char *out = "."; char p1[512], p2[512];
    int rc = 1, actuator_ready = 0, actuator_running = 0, watchdog_running = 0;
    int semL_ready = 0, semH_ready = 0, publisher_running = 0, fault_running = 0;
    pthread_t tp, tf;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--selftest")) return selftest();
        else if (!strcmp(argv[i], "--lock") && i + 1 < argc) {
            i++;
            if (!strcmp(argv[i], "none")) mode = LOCK_NONE;
            else if (!strcmp(argv[i], "sem")) mode = LOCK_SEM;
            else mode = LOCK_PI_MUTEX;
        }
        else if (!strcmp(argv[i], "--inversion")) inversion = 1;
        else if (!strcmp(argv[i], "--delay")) delay = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    }
    mkdir(out, 0755);
    snprintf(p1, sizeof p1, "%s/actuator.csv", out);
    snprintf(p2, sizeof p2, "%s/watchdog.csv", out);
    printf("[demo] lock=%s inversion=%d delay=%d seconds=%d out=%s\n",
           mode == LOCK_NONE ? "none" : mode == LOCK_SEM ? "semaphore" : "PTHREAD_PRIO_INHERIT mutex",
           inversion, delay, seconds, out);

    atomic_init(&run, true);
    int e = actuator_init(mode);
    if (e) { fprintf(stderr, "actuator_init: %s\n", strerror(e)); goto cleanup; }
    actuator_ready = 1;
    if (sem_init(&semL, 0, 0) != 0) { fprintf(stderr, "sem_init semL: %s\n", strerror(errno)); goto cleanup; }
    semL_ready = 1;
    if (sem_init(&semH, 0, 0) != 0) { fprintf(stderr, "sem_init semH: %s\n", strerror(errno)); goto cleanup; }
    semH_ready = 1;

    struct sched_param sp = { .sched_priority = 40 };       /* sensor stand-in, Table 6 */
    e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (e) { fprintf(stderr, "[demo] SCHED_FIFO priority 40 required: %s\n", strerror(e)); goto cleanup; }
    int actual_policy, actual_priority;
    e = pthread_getschedparam(pthread_self(), &actual_policy, &sp);
    actual_priority = sp.sched_priority;
    if (e || actual_policy != SCHED_FIFO || actual_priority != 40) {
        fprintf(stderr, "[demo] sensor stand-in scheduling verification failed\n");
        goto cleanup;
    }

    if (inversion) {
        e = act_spawn(&tp, 25, publisher_thread, NULL);
        if (e) goto scheduling_failure;
        publisher_running = 1;
        e = act_spawn(&tf, 30, fault_load_thread, NULL);
        if (e) goto scheduling_failure;
        fault_running = 1;
    }
    e = actuator_start();
    if (e) goto scheduling_failure;
    actuator_running = 1;
    e = watchdog_start();
    if (e) goto scheduling_failure;
    watchdog_running = 1;

    long period_ms = inversion ? 200 : 100;      /* fault load period is 200 ms */
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    uint64_t end = now_ns() + (uint64_t)seconds * 1000000000ULL;
    int n = 0, delayed = 0;
    while (now_ns() < end) {
        if (inversion) { sem_post(&semL); usleep(3000); sem_post(&semH); }   /* publisher takes the lock, then load starts */
        uint64_t ts = now_ns();
        actuator_sample_released(ts);
        commit_sample(ts, n);                    /* blocks here in Run B while the publisher is starved */
        if (delay && !delayed && n == 20) { actuator_inject_delay_ms(60); delayed = 1; }
        actuator_trigger(ts);
        n++;
        next.tv_nsec += period_ms * 1000000L;
        while (next.tv_nsec >= 1000000000L) { next.tv_sec++; next.tv_nsec -= 1000000000L; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    rc = 0;
cleanup:
    atomic_store_explicit(&run, false, memory_order_release);
    if (publisher_running) sem_post(&semL);
    if (fault_running) sem_post(&semH);
    if (publisher_running) { e = pthread_join(tp, NULL); if (e) { fprintf(stderr, "publisher join: %s\n", strerror(e)); rc = 1; } }
    if (fault_running) { e = pthread_join(tf, NULL); if (e) { fprintf(stderr, "fault-load join: %s\n", strerror(e)); rc = 1; } }
    if (watchdog_running) { e = watchdog_stop(); if (e) { fprintf(stderr, "watchdog join: %s\n", strerror(e)); rc = 1; } }
    if (actuator_running) { e = actuator_stop(); if (e) { fprintf(stderr, "actuator join: %s\n", strerror(e)); rc = 1; } }
    if (actuator_ready) {
        if (actuator_running && !rc) actuator_report(p1);
        if (watchdog_running && !rc) watchdog_report(p2);
        e = actuator_destroy();
        if (e) { fprintf(stderr, "actuator cleanup: %s\n", strerror(e)); rc = 1; }
    }
    if (semH_ready && sem_destroy(&semH) != 0) rc = 1;
    if (semL_ready && sem_destroy(&semL) != 0) rc = 1;
    return rc;

scheduling_failure:
    fprintf(stderr, "[demo] requested SCHED_FIFO scheduling unavailable: %s\n", strerror(e));
    goto cleanup;
}
