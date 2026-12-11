#define _POSIX_C_SOURCE 200809L

#include "publisher.h"
#include "sensors.h"
#include "telemetry.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) \
    do \
    { \
        if (!(condition)) \
        { \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            status = EINVAL; \
            goto cleanup; \
        } \
    } while (0)

extern char **environ;

static int wait_for_broker(int *broker_coid)
{
    const struct timespec pause = {.tv_sec = 0, .tv_nsec = 50000000L};
    for (unsigned int attempt = 0U; attempt < 100U; ++attempt)
    {
        int coid = name_open(BROKER_NAME, 0);
        if (coid >= 0)
        {
            *broker_coid = coid;
            return 0;
        }
        (void)nanosleep(&pause, NULL);
    }
    return ETIMEDOUT;
}

static int stop_broker(pid_t broker_pid)
{
    const struct timespec pause = {.tv_sec = 0, .tv_nsec = 50000000L};
    int child_status = 0;
    if (kill(broker_pid, SIGINT) == -1 && errno != ESRCH)
    {
        perror("kill broker SIGINT");
        return -1;
    }

    for (unsigned int attempt = 0U; attempt < 100U; ++attempt)
    {
        pid_t result = waitpid(broker_pid, &child_status, WNOHANG);
        if (result == broker_pid)
        {
            if (!WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0)
            {
                fprintf(stderr, "FAIL broker shutdown status=%d\n", child_status);
                return -1;
            }
            puts("PASS owned broker stopped cleanly");
            return 0;
        }
        if (result == -1)
        {
            perror("waitpid broker");
            return -1;
        }
        (void)nanosleep(&pause, NULL);
    }

    fputs("FAIL broker did not stop after SIGINT\n", stderr);
    (void)kill(broker_pid, SIGTERM);
    (void)waitpid(broker_pid, &child_status, 0);
    return -1;
}

static int fetch_latest(int coid, uint32_t sequence, ems_reply_t *reply)
{
    uint8_t wire[EMS_MAX_WIRE];
    size_t wire_size = ems_encode(
        wire, MSG_FETCH_LATEST, CLIENT_ID, CLIENT_TOKEN,
        sequence, NULL, 0U);
    if (wire_size == 0U)
    {
        return EINVAL;
    }

    uint64_t timeout_ns = UINT64_C(3000000000);
    if (TimerTimeout(CLOCK_MONOTONIC,
                     _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
                     NULL, &timeout_ns, NULL) == -1)
    {
        return errno;
    }
    if (MsgSend(coid, wire, wire_size, reply, sizeof(*reply)) == -1)
    {
        return errno;
    }
    if (reply->status != EMS_OK || !reply->has_data)
    {
        fprintf(stderr, "FAIL broker fetch status=%s (%u), has_data=%u\n",
                ems_status_name(reply->status), reply->status, reply->has_data);
        return EPROTO;
    }
    return 0;
}

static int publish_and_fetch(
    ems_publisher_t *publisher,
    const SensorReading snapshot[TOTAL_CLASSROOMS],
    uint32_t client_sequence,
    ems_reply_t *reply)
{
    ems_batch_t batch;
    int status = sensor_build_telemetry_batch(
        snapshot, publisher->next_seq, &batch);
    if (status != 0)
    {
        fprintf(stderr, "FAIL telemetry build status=%d\n", status);
        return status;
    }

    ems_reply_t publish_reply = {0};
    if (ems_publisher_send(publisher, &batch, &publish_reply, NULL) == -1)
    {
        perror("ems_publisher_send");
        return errno != 0 ? errno : EIO;
    }
    if (publish_reply.status != EMS_OK)
    {
        fprintf(stderr, "FAIL broker publish rejected: %s (%u)\n",
                ems_status_name(publish_reply.status), publish_reply.status);
        return EPROTO;
    }

    return fetch_latest(publisher->coid, client_sequence, reply);
}

static int process_and_insert(SensorReading *reading)
{
    unsigned int anomaly_flags = 0U;
    int status = sensor_process_reading(reading, &anomaly_flags);
    if (status != 0)
    {
        return status;
    }
    /* The test exercises normal fault processing, but does not emit alert pulses. */
    return sensor_data_buffer_insert(reading);
}

static int run_handoff_regression(void)
{
    ems_publisher_t publisher = {.coid = -1, .next_seq = 1U};
    SensorReading snapshot[TOTAL_CLASSROOMS];
    ems_reply_t fetched = {0};
    int status = 0;

    if (ems_publisher_open(&publisher, 1U) == -1)
    {
        perror("ems_publisher_open");
        return errno != 0 ? errno : EIO;
    }
    for (unsigned int pass = 0U; pass < 3U; ++pass)
    {
        for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
        {
            SensorReading reading = {0};
            reading.building_id = (int)(i / ROOMS_PER_BUILDING) + 1;
            reading.room_id = (int)(i % ROOMS_PER_BUILDING) + 1;
            reading.occupancy = 5;
            reading.indoor_temperature = 20.0f + (float)i;
            reading.outdoor_temperature = 10.0f + (float)i;
            status = process_and_insert(&reading);
            if (status != 0)
            {
                fprintf(stderr, "FAIL valid sensor/history update status=%d\n", status);
                goto cleanup;
            }
        }
    }

    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(publish_and_fetch(&publisher, snapshot, 1U, &fetched) == 0);
    for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
    {
        const ems_room_t *room = &fetched.latest.rooms[i];
        CHECK(room->room_id == i + 1U);
        CHECK(room->reserved == 0U);
        CHECK((room->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
        CHECK(room->timestamp_ns != 0U);
        CHECK(room->room_temp_mc == (int32_t)((20U + i) * 1000U));
        CHECK(room->outdoor_temp_mc == (int32_t)((10U + i) * 1000U));
    }
    puts("PASS initial valid 15-room batch published and fetched");

    const size_t target_index = 5U;
    const ems_batch_t original_batch = fetched.latest;
    const ems_room_t original = fetched.latest.rooms[target_index];
    SensorReading invalid = {0};
    invalid.building_id = (int)(target_index / ROOMS_PER_BUILDING) + 1;
    invalid.room_id = (int)(target_index % ROOMS_PER_BUILDING) + 1;
    invalid.occupancy = 5;
    invalid.indoor_temperature = NAN;
    invalid.outdoor_temperature = 15.0f;
    CHECK(process_and_insert(&invalid) == 0);
    CHECK(!invalid.indoor_temperature_valid);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[target_index].timestamp_ns != 0U);
    CHECK(snapshot[target_index].timestamp_ns == original.timestamp_ns);
    CHECK(snapshot[target_index].indoor_temperature == 25.0f);
    CHECK(snapshot[target_index].outdoor_temperature == 15.0f);
    CHECK(publish_and_fetch(&publisher, snapshot, 2U, &fetched) == 0);

    const ems_room_t *stale = &fetched.latest.rooms[target_index];
    CHECK(stale->reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK((stale->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
    CHECK(stale->timestamp_ns == original.timestamp_ns);
    CHECK(stale->room_temp_mc == original.room_temp_mc);
    CHECK(stale->outdoor_temp_mc == original.outdoor_temp_mc);
    CHECK(stale->occupied == original.occupied);
    for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
    {
        const ems_room_t *room = &fetched.latest.rooms[i];
        CHECK(room->room_id == i + 1U);
        CHECK((room->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
        if (i != target_index)
        {
            CHECK(room->reserved == 0U);
            CHECK(room->timestamp_ns == original_batch.rooms[i].timestamp_ns);
            CHECK(room->occupied == original_batch.rooms[i].occupied);
            CHECK(room->room_temp_mc == original_batch.rooms[i].room_temp_mc);
            CHECK(room->outdoor_temp_mc == original_batch.rooms[i].outdoor_temp_mc);
        }
    }
    puts("PASS invalid-room bit, retained values, and timestamp survived broker round trip");

    struct timespec timestamp_gap = {.tv_sec = 0, .tv_nsec = 1000000L};
    (void)nanosleep(&timestamp_gap, NULL);
    SensorReading recovered = {0};
    recovered.building_id = invalid.building_id;
    recovered.room_id = invalid.room_id;
    recovered.occupancy = 5;
    recovered.indoor_temperature = 29.0f;
    recovered.outdoor_temperature = 19.0f;
    CHECK(process_and_insert(&recovered) == 0);
    CHECK(recovered.indoor_temperature_valid && recovered.outdoor_temperature_valid);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[target_index].timestamp_ns > original.timestamp_ns);
    CHECK(publish_and_fetch(&publisher, snapshot, 3U, &fetched) == 0);
    const ems_room_t *valid_again = &fetched.latest.rooms[target_index];
    CHECK(valid_again->reserved == 0U);
    CHECK(valid_again->timestamp_ns == snapshot[target_index].timestamp_ns);
    CHECK(valid_again->timestamp_ns > original.timestamp_ns);
    CHECK(valid_again->room_temp_mc == 29000);
    CHECK(valid_again->outdoor_temp_mc == 19000);
    CHECK(valid_again->occupied == original.occupied);
    CHECK((valid_again->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
    for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
    {
        const ems_room_t *room = &fetched.latest.rooms[i];
        CHECK(room->room_id == i + 1U);
        CHECK((room->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
        if (i != target_index)
        {
            CHECK(room->reserved == 0U);
            CHECK(room->timestamp_ns == original_batch.rooms[i].timestamp_ns);
            CHECK(room->occupied == original_batch.rooms[i].occupied);
            CHECK(room->room_temp_mc == original_batch.rooms[i].room_temp_mc);
            CHECK(room->outdoor_temp_mc == original_batch.rooms[i].outdoor_temp_mc);
        }
    }
    puts("PASS valid recovery cleared invalid bit and published fresh values/timestamp");
    status = 0;

cleanup:
    ems_publisher_close(&publisher);
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr,
                "Usage: %s <path-to-ipc_security_broker>\n"
                "The test starts and stops its own fresh broker.\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    int existing_coid = name_open(BROKER_NAME, 0);
    if (existing_coid >= 0)
    {
        (void)name_close(existing_coid);
        fprintf(stderr,
                "FAIL broker %s is already running; stop it before this test\n",
                BROKER_NAME);
        return EXIT_FAILURE;
    }

    char *const broker_argv[] = {argv[1], "--quiet", NULL};
    pid_t broker_pid = -1;
    int spawn_status = posix_spawn(
        &broker_pid, argv[1], NULL, NULL, broker_argv, environ);
    if (spawn_status != 0)
    {
        fprintf(stderr, "posix_spawn broker: %s\n", strerror(spawn_status));
        return EXIT_FAILURE;
    }

    int broker_coid = -1;
    int result = EXIT_FAILURE;
    if (wait_for_broker(&broker_coid) != 0)
    {
        fputs("FAIL fresh broker did not become ready\n", stderr);
        goto shutdown_broker;
    }
    puts("PASS started dedicated fresh broker");
    (void)name_close(broker_coid);
    broker_coid = -1;

    if (sensor_module_init() != 0)
    {
        fputs("FAIL sensor_module_init\n", stderr);
        goto shutdown_broker;
    }
    if (run_handoff_regression() == 0)
    {
        result = EXIT_SUCCESS;
    }
    else
    {
        (void)sensor_module_shutdown();
        goto shutdown_broker;
    }

    if (sensor_module_shutdown() != 0)
    {
        fputs("FAIL sensor_module_shutdown\n", stderr);
        result = EXIT_FAILURE;
    }

shutdown_broker:
    if (stop_broker(broker_pid) != 0)
    {
        result = EXIT_FAILURE;
    }
    if (result == EXIT_SUCCESS)
    {
        puts("RESULT sensor invalid-room broker handoff checks passed");
    }
    return result;
}
