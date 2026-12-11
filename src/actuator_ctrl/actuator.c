#define _GNU_SOURCE
#include <semaphore.h>
#include <stdatomic.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "actuator.h"
#include "../sensor_node/telemetry.h"

room_state_t room_state[ROOM_COUNT];
atomic_ullong act_pending_ns;          /* release time of the request in flight, 0 = none */

typedef struct { uint64_t release_ns, start_ns, finish_ns; uint32_t torn; } act_sample_t;
typedef struct { uint8_t lamp, ac; } relay_t;

static struct {
    pthread_mutex_t m;                 /* signalling mutex, protects the pending flag only */
    pthread_cond_t  c;
    int      pending, stop, started;
    uint64_t release_ns;
    uint64_t completed_release_ns;
    uint32_t overwritten;
    unsigned delay_ms;
    relay_t  relay[ROOM_COUNT];
    act_sample_t log[ACT_LOG_MAX];
    int      nlog;
    uint32_t torn_total;
    pthread_t tid;
} g;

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
        fprintf(stderr, "[rt] SCHED_FIFO priority %d refused (%s), using default scheduling\n", prio, strerror(e));
        e = pthread_create(t, NULL, fn, arg);
    }
    pthread_attr_destroy(&a);
    return e;
}

/* ---- room_state lock, type chosen per run ---- */
static lock_mode_t lmode;
static sem_t lsem;
static pthread_mutex_t lmutex;

int state_lock_init(lock_mode_t mode) {
    pthread_mutexattr_t a; int e = 0;
    lmode = mode;
    if (mode == LOCK_SEM) return sem_init(&lsem, 0, 1);
    if (mode == LOCK_PI_MUTEX) {
        pthread_mutexattr_init(&a);
        e = pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);   /* set explicitly */
        if (!e) e = pthread_mutex_init(&lmutex, &a);
        pthread_mutexattr_destroy(&a);
    }
    return e;
}
void state_lock(void) {
    if (lmode == LOCK_SEM) { while (sem_wait(&lsem) != 0) { } }
    else if (lmode == LOCK_PI_MUTEX) pthread_mutex_lock(&lmutex);
}
void state_unlock(void) {
    if (lmode == LOCK_SEM) sem_post(&lsem);
    else if (lmode == LOCK_PI_MUTEX) pthread_mutex_unlock(&lmutex);
}

void act_decide(uint8_t occupied, int32_t temp_mc, uint8_t *lamp, uint8_t *ac) {
    *lamp = occupied ? 1 : 0;
    *ac = (occupied && temp_mc > TEMP_LIMIT_MC) ? 1 : 0;
}
void actuator_relay(uint32_t room_id, uint8_t *lamp, uint8_t *ac) {
    uint32_t index = room_id == 0U ? 0U : (room_id - 1U) % ROOM_COUNT;
    pthread_mutex_lock(&g.m);
    *lamp = g.relay[index].lamp; *ac = g.relay[index].ac;
    pthread_mutex_unlock(&g.m);
}

int actuator_init(lock_mode_t mode) {
    int e;
    memset(&g, 0, sizeof g);
    memset(room_state, 0, sizeof room_state);
    atomic_store(&act_pending_ns, 0);
    if ((e = state_lock_init(mode))) return e;
    if ((e = pthread_mutex_init(&g.m, NULL))) return e;
    return pthread_cond_init(&g.c, NULL);
}

void actuator_inject_delay_ms(unsigned ms) {
    pthread_mutex_lock(&g.m);
    g.delay_ms = ms;
    pthread_mutex_unlock(&g.m);
}

void actuator_sample_released(uint64_t release_ns) { atomic_store(&act_pending_ns, release_ns); }

void actuator_trigger(uint64_t release_ns) {
    pthread_mutex_lock(&g.m);
    if (g.pending) g.overwritten++;          /* keep the older release time */
    else { g.release_ns = release_ns; g.pending = 1; }
    pthread_cond_signal(&g.c);
    pthread_mutex_unlock(&g.m);
}

static void *actuator_thread(void *arg) {
    (void)arg;
    room_state_t snap[ROOM_COUNT];
    relay_t decisions[ROOM_COUNT];
    for (;;) {
        pthread_mutex_lock(&g.m);
        while (!g.pending && !g.stop) pthread_cond_wait(&g.c, &g.m);
        if (g.stop) { pthread_mutex_unlock(&g.m); break; }
        uint64_t rel = g.release_ns; g.pending = 0;
        unsigned delay_ms = g.delay_ms;
        g.delay_ms = 0U;
        pthread_mutex_unlock(&g.m);

        if (delay_ms) usleep(delay_ms * 1000u);

        uint64_t st = now_ns();
        state_lock();                                   /* copy all 15 records under the lock */
        memcpy(snap, room_state, sizeof snap);
        state_unlock();
        uint32_t torn = 0;
        for (int i = 0; i < ROOM_COUNT; i++) {
            if (snap[i].seq_begin != snap[i].seq_end) torn++;
            if ((snap[i].reserved & SENSOR_ROOM_RESERVED_INVALID) != 0U) {
                decisions[i].lamp = 0U;
                decisions[i].ac = 0U;
            } else {
                act_decide(snap[i].occupied, snap[i].room_temp_mc,
                           &decisions[i].lamp, &decisions[i].ac);
            }
        }
        uint64_t fin = now_ns();

        unsigned long long expect = rel;                /* request done unless a newer one arrived */
        atomic_compare_exchange_strong(&act_pending_ns, &expect, 0);

        pthread_mutex_lock(&g.m);
        memcpy(g.relay, decisions, sizeof decisions);
        g.torn_total += torn;
        if (g.nlog < ACT_LOG_MAX) {
            act_sample_t *s = &g.log[g.nlog++];
            s->release_ns = rel; s->start_ns = st; s->finish_ns = fin; s->torn = torn;
        }
        if (rel > g.completed_release_ns) g.completed_release_ns = rel;
        pthread_cond_broadcast(&g.c);
        pthread_mutex_unlock(&g.m);
    }
    return NULL;
}

int actuator_start(void) {
    int e = act_spawn(&g.tid, ACT_PRIO, actuator_thread, NULL);
    if (!e) g.started = 1;
    return e;
}

int actuator_submit_batch(const ems_batch_t *batch, uint64_t release_ns) {
    if (!batch || release_ns == 0U) return EINVAL;

    room_state_t next[ROOM_COUNT];
    for (int i = 0; i < ROOM_COUNT; i++) {
        const ems_room_t *room = &batch->rooms[i];
        if (room->room_id != (uint32_t)i + 1U) return EINVAL;
        next[i].timestamp_ns = room->timestamp_ns;
        next[i].room_temp_mc = room->room_temp_mc;
        next[i].outdoor_temp_mc = room->outdoor_temp_mc;
        next[i].occupied = room->occupied;
        next[i].reserved = room->reserved;
        next[i].seq_begin = room->seq_begin;
        next[i].seq_end = room->seq_end;
    }

    actuator_sample_released(release_ns);
    state_lock();
    memcpy(room_state, next, sizeof next);
    state_unlock();
    actuator_trigger(release_ns);
    return 0;
}

int actuator_wait(uint64_t release_ns) {
    if (release_ns == 0U) return EINVAL;
    int e = pthread_mutex_lock(&g.m);
    if (e) return e;
    while (g.completed_release_ns < release_ns && !g.stop) {
        e = pthread_cond_wait(&g.c, &g.m);
        if (e) break;
    }
    if (!e && g.completed_release_ns < release_ns) e = ECANCELED;
    pthread_mutex_unlock(&g.m);
    return e;
}

void actuator_stop(void) {
    if (!g.started) return;
    pthread_mutex_lock(&g.m); g.stop = 1; pthread_cond_signal(&g.c); pthread_mutex_unlock(&g.m);
    pthread_join(g.tid, NULL);
    g.started = 0;
}

void actuator_report(const char *csv_path) {
    uint64_t max_r = 0, sum_r = 0, max_x = 0; int miss = 0;
    FILE *f = csv_path ? fopen(csv_path, "w") : NULL;
    if (f) fprintf(f, "release_ns,start_ns,finish_ns,response_ms,exec_ms,deadline_met,torn_records\n");
    for (int i = 0; i < g.nlog; i++) {
        act_sample_t *s = &g.log[i];
        uint64_t r = s->finish_ns - s->release_ns, x = s->finish_ns - s->start_ns;
        int ok = r <= ACT_DEADLINE_NS;
        if (r > max_r) max_r = r;
        if (x > max_x) max_x = x;
        sum_r += r; miss += !ok;
        if (f) fprintf(f, "%llu,%llu,%llu,%.3f,%.3f,%d,%u\n", (unsigned long long)s->release_ns,
                       (unsigned long long)s->start_ns, (unsigned long long)s->finish_ns,
                       r / 1e6, x / 1e6, ok, s->torn);
    }
    if (f) fclose(f);
    if (!g.nlog) { printf("[actuator] no samples\n"); return; }
    printf("[actuator] jobs=%d merged_triggers=%u D=%.0fms deadline_misses=%d torn_records=%u\n",
           g.nlog, g.overwritten, ACT_DEADLINE_NS / 1e6, miss, g.torn_total);
    printf("[actuator] response ms: mean=%.3f max=%.3f | max execution (WCET observed) ms: %.3f\n",
           sum_r / 1e6 / g.nlog, max_r / 1e6, max_x / 1e6);
}
