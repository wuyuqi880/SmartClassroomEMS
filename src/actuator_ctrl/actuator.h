#ifndef EMS_ACTUATOR_H
#define EMS_ACTUATOR_H
/* Member 2: hard real-time actuator thread (tau1) and watchdog (tau2).
 * Values follow Table 6 of the report. Both threads live in Process 1. */
#include <stdint.h>
#include <pthread.h>
#include "config.h"                  /* ROOM_COUNT */
#include "protocol.h"

#define ACT_PRIO         50          /* tau1, Table 6 */
#define WD_PRIO          45          /* tau2, Table 6 */
#define WD_PERIOD_MS     50          /* tau2 period, FR6 */
#define ACT_DEADLINE_NS  20000000ULL /* D1 = 20 ms, FR5 */
#define TEMP_LIMIT_MC    24000       /* AC on above 24 C, rule from Sulistiawati et al. */
#include "../sensor_node/telemetry.h"
#define ACT_ROOM_INVALID_MASK SENSOR_ROOM_RESERVED_INVALID /* shared bit definition */
#define ACT_LOG_MAX      4096
#define WD_LOG_MAX       4096

/* Actuator's copied classroom state. The sensor adapter submits snapshots.
 * seq_begin is incremented before a write and seq_end set after it, so a reader
 * that sees seq_begin != seq_end has caught a torn record. */
typedef struct {
    uint64_t timestamp_ns;
    int32_t  room_temp_mc, outdoor_temp_mc;
    uint8_t  occupied, reserved; /* preserve protocol validity/stale bits */
    uint32_t seq_begin, seq_end;
} room_state_t;
extern room_state_t room_state[ROOM_COUNT];

/* Lock type of the room_state lock, one per experimental run. */
typedef enum { LOCK_NONE, LOCK_SEM, LOCK_PI_MUTEX } lock_mode_t;
/* LOCK_NONE     = Run A (no synchronisation)
 * LOCK_SEM      = Run B (binary semaphore, no priority inheritance)
 * LOCK_PI_MUTEX = Run C (pthread mutex with PTHREAD_PRIO_INHERIT) */

uint64_t now_ns(void);                         /* CLOCK_MONOTONIC */
void     busy_ns(uint64_t ns);
int      act_spawn(pthread_t *t, int prio, void *(*fn)(void *), void *arg);
int      act_get_thread_schedule(pthread_t t, int *policy, int *priority);

int      state_lock_init(lock_mode_t mode);
void     state_lock(void);
void     state_unlock(void);

/* Decision rule: lamp on iff occupied; AC on iff occupied and temp > 24 C. */
void     act_decide(uint8_t occupied, int32_t temp_mc, uint8_t *lamp, uint8_t *ac);
void     actuator_relay(uint32_t room_id, uint8_t *lamp, uint8_t *ac);

int      actuator_init(lock_mode_t mode);
int      actuator_start(void);
/* Copy and trigger a batch. Invalid/stale rooms and torn records force both relays off. */
int      actuator_submit_batch(const ems_batch_t *batch, uint64_t release_ns);
/* Wait until the actuator has applied the job released at release_ns. */
int      actuator_wait(uint64_t release_ns);
int      actuator_get_schedule(int *policy, int *priority);
/* Sensor side, in this order for every sample:
 *   ts = now_ns();  actuator_sample_released(ts);   (sample read)
 *   ... commit the record to room_state under state_lock() ...
 *   actuator_trigger(ts);                           (wake the actuator)      */
void     actuator_sample_released(uint64_t release_ns);
void     actuator_trigger(uint64_t release_ns);
void     actuator_inject_delay_ms(unsigned ms);  /* delay injection test (FR6) */
int      actuator_stop(void);
int      actuator_destroy(void);
#ifdef ACTUATOR_TESTING
void     actuator_test_fail_init_stage(int stage);
#endif
void     actuator_report(const char *csv_path);

int      watchdog_start(void);
int      watchdog_stop(void);
unsigned watchdog_alarms(void);
int      watchdog_get_schedule(int *policy, int *priority);
void     watchdog_report(const char *csv_path);
#endif
