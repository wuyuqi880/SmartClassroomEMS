#ifndef EMS_ACTUATOR_H
#define EMS_ACTUATOR_H
/* Member 2: hard real-time actuator thread and watchdog.
 * Both run inside the sensor/actuator process (process 1). The sensor side
 * calls actuator_post_breach(); everything else is internal. */
#include <stdint.h>
#include <pthread.h>

#define ACT_PRIO 50                 /* highest SCHED_FIFO priority in the system */
#define WD_PRIO 45                  /* watchdog: above sensor, below actuator    */
#define ACT_PERIOD_MS 50            /* actuator heartbeat wake-up                */
#define WD_PERIOD_MS 50             /* watchdog check period                     */
#define WD_TIMEOUT_MS 150           /* heartbeat older than this = alarm         */
#define ACT_DEADLINE_NS 20000000ULL /* relative deadline D = 20 ms               */
#define TEMP_LIMIT_MC 28000         /* breach threshold, milli-degrees Celsius   */
#define ACT_LOG_MAX 2048

typedef struct
{
    uint32_t room_id;
    int32_t room_temp_mc;
    uint64_t release_ns; /* breach posted by the sensor side */
    uint64_t start_ns;   /* actuator began the control response */
    uint64_t finish_ns;  /* control response finished */
} act_sample_t;

uint64_t now_ns(void);     /* CLOCK_MONOTONIC */
void busy_ns(uint64_t ns); /* CPU spin, used by the demo */
int act_spawn(pthread_t *t, int prio, void *(*fn)(void *), void *arg);

/* use_inherit=1: PTHREAD_PRIO_INHERIT (QNX resolution run)
 * use_inherit=0: PTHREAD_PRIO_NONE    (baseline run) */
int actuator_init(int use_inherit);
int actuator_start(void);
void actuator_post_breach(uint32_t room, int32_t temp_mc);
void actuator_inject_stall_ms(unsigned ms); /* test hook for the watchdog */
pthread_mutex_t *actuator_state_lock(void); /* guards the room command table */
void actuator_stop(void);
void actuator_report(const char *csv_path);

int watchdog_start(void);
void watchdog_stop(void);
#endif
