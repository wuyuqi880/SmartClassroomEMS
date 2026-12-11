#define _POSIX_C_SOURCE 200809L
#include "fault_injector.h"
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <stdbool.h>
uint64_t monotonic_ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC,&t) != 0) return 0;
    return (uint64_t)t.tv_sec*1000000000ULL+(uint64_t)t.tv_nsec;
}
void sleep_period_until(uint64_t ns) {
    struct timespec t = {(time_t)(ns/1000000000ULL),(long)(ns%1000000000ULL)};
    int rc;
    do { rc=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL); } while(rc==EINTR);
}
void *cpu_load_worker(void *arg) {
    cpu_load_args_t *load=arg;
    atomic_bool *stop=load->stop;
    uint64_t start=monotonic_ns();
    if (!start) return NULL;
    for (unsigned i=0; i<load->cycles && !atomic_load(stop); ++i) {
        uint64_t now=monotonic_ns();
        if (!now) break;
        uint64_t busy=now+150000000ULL;
        while (!atomic_load(stop)) {
            now=monotonic_ns();
            if (!now || now>=busy) break;
            atomic_signal_fence(memory_order_seq_cst);
        }
        if (!now) break;
        start+=200000000ULL;
        if (start<now) start=now;
        sleep_period_until(start);
    }
    puts("[load] bounded CPU-load worker stopped");
    return NULL;
}
/* Isolated circular-wait experiment: hold opposite locks, detect contention,
   never block waiting for the second lock, and release in bounded time. */
typedef struct {
    pthread_mutex_t *first,*second;
    atomic_uint *held,*attempted;
    int status;
} contention_arg_t;
static int wait_for_two(atomic_uint *n) {
    uint64_t start=monotonic_ns();
    if(!start)return EIO;
    while(atomic_load(n)<2) {
        uint64_t now=monotonic_ns();
        if(!now || now-start>=1000000000ULL)return ETIMEDOUT;
        sleep_period_until(now+1000000ULL);
    }
    return 0;
}
static void *contention_worker(void *arg) {
    contention_arg_t *a=arg;
    int rc=pthread_mutex_lock(a->first);
    if(rc){a->status=rc;return NULL;}
    atomic_fetch_add(a->held,1);
    rc=wait_for_two(a->held);
    if(!rc) {
        int got=pthread_mutex_trylock(a->second);
        if(!got) pthread_mutex_unlock(a->second);
        rc=(got==EBUSY)?0:EINVAL;
        atomic_fetch_add(a->attempted,1);
        int barrier=wait_for_two(a->attempted);
        if(!rc)rc=barrier;
    }
    int unlock=pthread_mutex_unlock(a->first);
    a->status=rc?rc:unlock;
    return NULL;
}
int contention_selftest(void) {
    pthread_mutex_t a,b;
    atomic_uint held=0,attempted=0;
    int rc=pthread_mutex_init(&a,NULL);
    if(rc)return rc;
    rc=pthread_mutex_init(&b,NULL);
    if(rc){pthread_mutex_destroy(&a);return rc;}
    pthread_t t1,t2;
    contention_arg_t x={&a,&b,&held,&attempted,0}, y={&b,&a,&held,&attempted,0};
    rc=pthread_create(&t1,NULL,contention_worker,&x);
    if(rc){pthread_mutex_destroy(&b);pthread_mutex_destroy(&a);return rc;}
    int second=pthread_create(&t2,NULL,contention_worker,&y);
    int join1=pthread_join(t1,NULL);
    int join2=second?0:pthread_join(t2,NULL);
    if(join1||join2)return join1?join1:join2;
    rc=second?second:(x.status?x.status:y.status);
    /* Resolution: a single consistent A-then-B lock order. */
    if(!rc) {
        rc=pthread_mutex_lock(&a);
        if(!rc) {
            rc=pthread_mutex_lock(&b);
            if(!rc)rc=pthread_mutex_unlock(&b);
            int unlock=pthread_mutex_unlock(&a);if(!rc)rc=unlock;
        }
    }
    int d1=pthread_mutex_destroy(&a),d2=pthread_mutex_destroy(&b);
    if(!rc)rc=d1?d1:d2;
    if(!rc)puts("PASS circular-wait risk detected by two workers; locks released; ordered acquisition succeeded");
    return rc;
}
