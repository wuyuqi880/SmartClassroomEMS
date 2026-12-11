#define _POSIX_C_SOURCE 200809L

#include "actuator.h"
#include "actuator_adapter.h"
#include "publisher.h"

#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #x, errno); \
    goto cleanup; \
} } while (0)

static int fetch_reply(int coid, uint32_t sequence, ems_reply_t *reply)
{
    uint8_t wire[EMS_MAX_WIRE];
    size_t size = ems_encode(wire, MSG_FETCH_LATEST, CLIENT_ID, CLIENT_TOKEN,
                             sequence, NULL, 0U);
    uint64_t timeout = UINT64_C(1000000000);
    if (!size || TimerTimeout(CLOCK_MONOTONIC,
            _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout, NULL) == -1)
        return -1;
    return MsgSend(coid, wire, size, reply, sizeof *reply);
}

static void sleep_ms(long milliseconds)
{
    struct timespec delay = { milliseconds / 1000,
        (milliseconds % 1000) * 1000000L };
    while (nanosleep(&delay, &delay) == -1 && errno == EINTR) { }
}

static void *empty_thread(void *argument)
{
    return argument;
}

int main(void)
{
    int result = EXIT_FAILURE;
    int actuator_ready = 0, actuator_running = 0;
    int watchdog_running = 0, client = -1;
    ems_publisher_t publisher = { .coid = -1, .next_seq = 1U };
    ems_reply_t reply = {0};
    ems_batch_t batch = {0};
    SensorReading readings[TOTAL_CLASSROOMS] = {0};
    uint32_t fetch_sequence = 1U;
    uint32_t baseline_alarm_count = 0U;
    uint64_t release_ns;
    int policy, priority;
    setvbuf(stdout, NULL, _IOLBF, 0);

    CHECK(actuator_init((lock_mode_t)99) == EINVAL);
    for (int stage = 1; stage <= 3; stage++) {
        actuator_test_fail_init_stage(stage);
        CHECK(actuator_init(LOCK_PI_MUTEX) == EIO);
    }
    puts("PASS partial actuator initialization failures unwind resources");
    pthread_t rejected_thread;
    int rejected_status = act_spawn(&rejected_thread, INT_MAX, empty_thread, NULL);
    if (rejected_status == 0) {
        int join_status = pthread_join(rejected_thread, NULL);
        CHECK(join_status == 0);
        fputs("FAIL invalid FIFO priority unexpectedly created a thread\n", stderr);
        goto cleanup;
    }
    puts("PASS invalid FIFO scheduling request fails without fallback");
    CHECK(actuator_init(LOCK_PI_MUTEX) == 0);
    actuator_ready = 1;
    CHECK(actuator_start() == 0);
    actuator_running = 1;
    CHECK(actuator_get_schedule(&policy, &priority) == 0);
    CHECK(policy == SCHED_FIFO && priority == ACT_PRIO);
    puts("PASS actuator runs at configured SCHED_FIFO priority");

    CHECK(ems_publisher_open(&publisher, 1U) == 0);
    client = name_open(BROKER_NAME, 0);
    CHECK(client >= 0);

    struct timespec now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    uint64_t sample_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000) +
                         (uint64_t)now.tv_nsec;
    for (unsigned i = 0; i < ROOM_COUNT; i++) {
        batch.rooms[i].room_id = i + 1U;
        batch.rooms[i].timestamp_ns = sample_ns;
        batch.rooms[i].room_temp_mc = 20000;
        batch.rooms[i].outdoor_temp_mc = 30000;
        batch.rooms[i].occupied = 0U;
        batch.rooms[i].seq_begin = batch.rooms[i].seq_end = 1U;
    }
    CHECK(ems_publisher_send(&publisher, &batch, &reply, NULL) == 0);
    CHECK(reply.status == EMS_OK);
    CHECK(fetch_reply(client, fetch_sequence++, &reply) == 0 && reply.status == EMS_OK);
    baseline_alarm_count = reply.counters.alarm;
    puts("PASS live broker available and alarm baseline captured");

    CHECK(watchdog_start() == 0);
    watchdog_running = 1;
    CHECK(watchdog_get_schedule(&policy, &priority) == 0);
    CHECK(policy == SCHED_FIFO && priority == WD_PRIO);
    puts("PASS watchdog runs at configured SCHED_FIFO priority");
    sleep_ms(10L); /* allow the watchdog to open the live broker connection */

    for (unsigned i = 0; i < TOTAL_CLASSROOMS; i++) {
        readings[i].building_id = (int)(i / ROOMS_PER_BUILDING) + 1;
        readings[i].room_id = (int)(i % ROOMS_PER_BUILDING) + 1;
        readings[i].timestamp_ns = sample_ns;
        readings[i].indoor_temperature = 20.0f;
        readings[i].outdoor_temperature = 30.0f;
        readings[i].indoor_temperature_valid = 1;
        readings[i].outdoor_temperature_valid = 1;
        readings[i].occupancy_valid = 1;
        readings[i].room_seq_begin = readings[i].room_seq_end = 1U;
    }
    readings[0].indoor_temperature = 30.0f; /* empty room stays off */
    readings[1].confirmed_occupancy = 1;
    readings[1].indoor_temperature = 30.0f;
    readings[1].indoor_temperature_valid = 0; /* batch invalid bit */
    readings[2].confirmed_occupancy = 1;
    readings[2].indoor_temperature = 30.0f;
    readings[2].room_seq_end = 2U; /* torn snapshot is fail-safe too */
    readings[3].confirmed_occupancy = 1;
    readings[3].indoor_temperature = 24.0f;
    readings[4].confirmed_occupancy = 1;
    readings[4].indoor_temperature = 24.001f;
    readings[5].confirmed_occupancy = 1;
    readings[5].indoor_temperature = 30.0f;
    readings[5].timestamp_ns = 0U; /* missing/stale record */
    readings[14].confirmed_occupancy = 1;
    readings[14].indoor_temperature = 30.0f;

    release_ns = now_ns();
    CHECK(sensor_actuator_process_snapshot(readings, 2U, release_ns, &batch) == 0);
    CHECK((batch.rooms[1].reserved & ACT_ROOM_INVALID_MASK) != 0U);
    CHECK((batch.rooms[5].reserved & ACT_ROOM_INVALID_MASK) != 0U);
    CHECK(batch.rooms[0].lamp_on == 0U && batch.rooms[0].ac_on == 0U);
    CHECK(batch.rooms[1].lamp_on == 0U && batch.rooms[1].ac_on == 0U);
    CHECK(batch.rooms[2].lamp_on == 0U && batch.rooms[2].ac_on == 0U);
    CHECK(batch.rooms[3].lamp_on == 1U && batch.rooms[3].ac_on == 0U);
    CHECK(batch.rooms[4].lamp_on == 1U && batch.rooms[4].ac_on == 1U);
    CHECK(batch.rooms[5].lamp_on == 0U && batch.rooms[5].ac_on == 0U);
    CHECK(batch.rooms[14].lamp_on == 1U && batch.rooms[14].ac_on == 1U);
    puts("PASS normal sensor-to-actuator handoff and relay outputs");

    actuator_inject_delay_ms(60U);
    release_ns = now_ns();
    CHECK(sensor_actuator_process_snapshot(readings, 3U, release_ns, &batch) == 0);
    CHECK(batch.rooms[1].lamp_on == 0U && batch.rooms[1].ac_on == 0U);
    CHECK(batch.rooms[2].lamp_on == 0U && batch.rooms[2].ac_on == 0U);
    CHECK(batch.rooms[3].lamp_on == 1U && batch.rooms[3].ac_on == 0U);
    CHECK(batch.rooms[4].lamp_on == 1U && batch.rooms[4].ac_on == 1U);
    CHECK(batch.rooms[5].lamp_on == 0U && batch.rooms[5].ac_on == 0U);
    CHECK(batch.rooms[14].lamp_on == 1U && batch.rooms[14].ac_on == 1U);
    puts("PASS invalid/stale fail-safe, torn-record fail-safe, and room mapping under delay injection");

    for (unsigned attempt = 0; attempt < 100U && watchdog_alarms() == 0U; attempt++)
        sleep_ms(10L);
    CHECK(watchdog_alarms() == 1U);
    int alarm_seen = 0;
    for (unsigned attempt = 0; attempt < 100U; attempt++) {
        CHECK(fetch_reply(client, fetch_sequence++, &reply) == 0 &&
              reply.status == EMS_OK);
        if (reply.counters.alarm == baseline_alarm_count + 1U) {
            alarm_seen = 1;
            break;
        }
        sleep_ms(10L);
    }
    CHECK(alarm_seen);
    puts("PASS delayed actuation alarm reached live broker");

    CHECK(watchdog_stop() == 0);
    watchdog_running = 0;
    CHECK(actuator_stop() == 0);
    actuator_running = 0;
    CHECK(actuator_destroy() == 0);
    actuator_ready = 0;
    CHECK(actuator_init(LOCK_SEM) == 0);
    actuator_ready = 1;
    CHECK(actuator_destroy() == 0);
    actuator_ready = 0;
    puts("PASS stop, join, cleanup, and reinitialization");

    result = EXIT_SUCCESS;
cleanup:
    if (client >= 0) name_close(client);
    ems_publisher_close(&publisher);
    if (watchdog_running) {
        int e = watchdog_stop();
        if (e) { fprintf(stderr, "watchdog join failed: %d\n", e); result = EXIT_FAILURE; }
    }
    if (actuator_running) {
        int e = actuator_stop();
        if (e) { fprintf(stderr, "actuator join failed: %d\n", e); result = EXIT_FAILURE; }
    }
    if (actuator_ready) {
        int e = actuator_destroy();
        if (e) { fprintf(stderr, "actuator cleanup failed: %d\n", e); result = EXIT_FAILURE; }
    }
    if (result == EXIT_SUCCESS) puts("RESULT actuator integration checks passed");
    return result;
}
