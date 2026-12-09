#define _GNU_SOURCE
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "actuator.h"
#include "config.h"

typedef struct { uint8_t lamp_on, ac_on; uint32_t commands; } room_cmd_t;

static struct {
    pthread_mutex_t m;          /* hand-off between sensor and actuator */
    pthread_cond_t  c;
    pthread_mutex_t state_m;    /* guards rooms[] (shared with other threads) */
    int      pending, stop;
    uint32_t room;
    int32_t  temp;
    uint64_t release_ns;
    uint32_t overwritten;
    unsigned stall_ms;
    room_cmd_t rooms[ROOM_COUNT];
    act_sample_t log[ACT_LOG_MAX];
    int      nlog;
    pthread_t tid;
    int      started;
} g;

atomic_ullong act_heartbeat_ns;   /* read by watchdog.c, no lock needed */

uint64_t now_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
void busy_ns(uint64_t ns) { uint64_t e = now_ns() + ns; while (now_ns() < e) { } }

int act_spawn(pthread_t *t, int prio, void *(*fn)(void *), void *arg) {
    pthread_attr_t a; struct sched_param sp; int e;
    memset(&sp, 0, sizeof sp); sp.sched_priority = prio;
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &sp);
    e = pthread_create(t, &a, fn, arg);
    if (e) {
        fprintf(stderr, "[rt] SCHED_FIFO prio %d refused (%s), using default scheduling\n", prio, strerror(e));
        e = pthread_create(t, NULL, fn, arg);
    }
    pthread_attr_destroy(&a);
    return e;
}

static int mutex_init(pthread_mutex_t *m, int inherit) {
    pthread_mutexattr_t a; int e;
    pthread_mutexattr_init(&a);
    e = pthread_mutexattr_setprotocol(&a, inherit ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE);
    if (!e) e = pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
    return e;
}

int actuator_init(int use_inherit) {
    pthread_condattr_t ca; int e;
    memset(&g, 0, sizeof g);
    if ((e = mutex_init(&g.m, use_inherit))) return e;
    if ((e = mutex_init(&g.state_m, use_inherit))) return e;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);   /* timedwait on monotonic time */
    e = pthread_cond_init(&g.c, &ca);
    pthread_condattr_destroy(&ca);
    atomic_store(&act_heartbeat_ns, now_ns());
    return e;
}

pthread_mutex_t *actuator_state_lock(void) { return &g.state_m; }
void actuator_inject_stall_ms(unsigned ms) { g.stall_ms = ms; }

void actuator_post_breach(uint32_t room, int32_t temp_mc) {
    uint64_t t = now_ns();
    pthread_mutex_lock(&g.m);
    if (g.pending) g.overwritten++;
    g.room = room; g.temp = temp_mc; g.release_ns = t; g.pending = 1;
    pthread_cond_signal(&g.c);
    pthread_mutex_unlock(&g.m);
}

/* The "control response": switch the AC on and the lamp off in a hot,
 * empty or occupied room. Placeholder logic, short and bounded. */
static void control_response(uint32_t room, int32_t temp_mc) {
    pthread_mutex_lock(&g.state_m);
    room_cmd_t *r = &g.rooms[room % ROOM_COUNT];
    r->ac_on = temp_mc > TEMP_LIMIT_MC;
    r->lamp_on = 0;
    r->commands++;
    pthread_mutex_unlock(&g.state_m);
}

static void *actuator_thread(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec dl;
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_nsec += ACT_PERIOD_MS * 1000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }

        pthread_mutex_lock(&g.m);
        while (!g.pending && !g.stop) {
            if (pthread_cond_timedwait(&g.c, &g.m, &dl) == ETIMEDOUT) break;
        }
        if (g.stop) { pthread_mutex_unlock(&g.m); break; }
        int have = g.pending;
        uint32_t room = g.room; int32_t temp = g.temp; uint64_t rel = g.release_ns;
        g.pending = 0;
        pthread_mutex_unlock(&g.m);

        atomic_store(&act_heartbeat_ns, now_ns());
        if (g.stall_ms) { unsigned s = g.stall_ms; g.stall_ms = 0; usleep(s * 1000u); }
        if (!have) continue;

        uint64_t st = now_ns();
        control_response(room, temp);
        uint64_t fin = now_ns();
        if (g.nlog < ACT_LOG_MAX) {
            act_sample_t *s = &g.log[g.nlog++];
            s->room_id = room; s->room_temp_mc = temp;
            s->release_ns = rel; s->start_ns = st; s->finish_ns = fin;
        }
    }
    return NULL;
}

int actuator_start(void) {
    int e = act_spawn(&g.tid, ACT_PRIO, actuator_thread, NULL);
    if (!e) g.started = 1;
    return e;
}

void actuator_stop(void) {
    if (!g.started) return;
    pthread_mutex_lock(&g.m); g.stop = 1; pthread_cond_signal(&g.c); pthread_mutex_unlock(&g.m);
    pthread_join(g.tid, NULL);
    g.started = 0;
}

void actuator_report(const char *csv_path) {
    uint64_t max_resp = 0, sum_resp = 0, min_resp = ~0ULL, wcet = 0;
    int misses = 0;
    FILE *f = csv_path ? fopen(csv_path, "w") : NULL;
    if (f) fprintf(f, "room,temp_mc,release_ns,start_ns,finish_ns,latency_us,exec_us,deadline_met\n");
    for (int i = 0; i < g.nlog; i++) {
        act_sample_t *s = &g.log[i];
        uint64_t resp = s->finish_ns - s->release_ns, ex = s->finish_ns - s->start_ns;
        int ok = resp <= ACT_DEADLINE_NS;
        if (resp > max_resp) max_resp = resp;
        if (resp < min_resp) min_resp = resp;
        if (ex > wcet) wcet = ex;
        sum_resp += resp; misses += !ok;
        if (f) fprintf(f, "%u,%d,%llu,%llu,%llu,%.1f,%.1f,%d\n", s->room_id, s->room_temp_mc,
                       (unsigned long long)s->release_ns, (unsigned long long)s->start_ns,
                       (unsigned long long)s->finish_ns, resp / 1000.0, ex / 1000.0, ok);
    }
    if (f) fclose(f);
    if (!g.nlog) { printf("[actuator] no samples\n"); return; }
    printf("[actuator] samples=%d overwritten=%u deadline=%.1fms misses=%d\n",
           g.nlog, g.overwritten, ACT_DEADLINE_NS / 1e6, misses);
    printf("[actuator] response latency us: min=%.1f avg=%.1f max=%.1f | WCET (start->finish) us: %.1f\n",
           min_resp / 1e3, sum_resp / 1e3 / g.nlog, max_resp / 1e3, wcet / 1e3);
}
