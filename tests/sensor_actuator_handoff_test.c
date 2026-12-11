#define _POSIX_C_SOURCE 200809L

#include "actuator.h"
#include "sensors.h"
#include "telemetry.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define CHECK(condition) \
    do \
    { \
        if (!(condition)) \
        { \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            result = EXIT_FAILURE; \
            goto cleanup; \
        } \
    } while (0)

static uint64_t last_release_ns;

static uint64_t next_release_ns(void)
{
    uint64_t release_ns = now_ns();
    if (release_ns <= last_release_ns)
    {
        release_ns = last_release_ns + 1U;
    }
    last_release_ns = release_ns;
    return release_ns;
}

static SensorReading make_reading(size_t index)
{
    SensorReading reading = {0};
    reading.building_id = (int)(index / ROOMS_PER_BUILDING) + 1;
    reading.room_id = (int)(index % ROOMS_PER_BUILDING) + 1;
    reading.occupancy = index == 1U ? 0 : 5;
    reading.indoor_temperature = 25.0f + (float)index;
    reading.outdoor_temperature = 15.0f + (float)index;
    return reading;
}

static int process_insert(SensorReading *reading)
{
    unsigned int anomaly_flags = 0U;
    int status = sensor_process_reading(reading, &anomaly_flags);
    return status != 0 ? status : sensor_data_buffer_insert(reading);
}

static int submit_telemetry(ems_batch_t *batch)
{
    const uint64_t release_ns = next_release_ns();
    int status = actuator_submit_batch(batch, release_ns);
    if (status != 0)
    {
        return status;
    }
    status = actuator_wait(release_ns);
    if (status != 0)
    {
        return status;
    }
    for (size_t i = 0U; i < ROOM_COUNT; ++i)
    {
        actuator_relay(batch->rooms[i].room_id,
                       &batch->rooms[i].lamp_on,
                       &batch->rooms[i].ac_on);
    }
    return 0;
}

static int room_output_is(
    const ems_room_t *room,
    uint8_t expected_lamp,
    uint8_t expected_ac)
{
    if (room->lamp_on != expected_lamp || room->ac_on != expected_ac)
    {
        fprintf(stderr,
                "FAIL room %u output=(%u,%u), expected=(%u,%u)\n",
                room->room_id, room->lamp_on, room->ac_on,
                expected_lamp, expected_ac);
        return 0;
    }
    return 1;
}

int main(void)
{
    SensorReading snapshot[TOTAL_CLASSROOMS];
    ems_batch_t batch;
    const size_t invalid_index = 7U;
    int result = EXIT_FAILURE;
    int sensor_ready = 0;
    int actuator_started = 0;

    int status = sensor_module_init();
    if (status != 0)
    {
        fprintf(stderr, "FAIL sensor_module_init status=%d\n", status);
        return EXIT_FAILURE;
    }
    sensor_ready = 1;

    status = actuator_init(LOCK_PI_MUTEX);
    if (status != 0)
    {
        fprintf(stderr, "FAIL actuator_init status=%d\n", status);
        goto cleanup;
    }
    status = actuator_start();
    if (status != 0)
    {
        fprintf(stderr, "FAIL actuator_start status=%d\n", status);
        goto cleanup;
    }
    actuator_started = 1;

    for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
    {
        SensorReading reading = make_reading(i);
        CHECK(process_insert(&reading) == 0);
    }
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(sensor_build_telemetry_batch(snapshot, 1U, &batch) == 0);
    for (size_t i = 0U; i < TOTAL_CLASSROOMS; ++i)
    {
        CHECK(batch.rooms[i].reserved == 0U);
        CHECK(batch.rooms[i].timestamp_ns != 0U);
    }
    CHECK(submit_telemetry(&batch) == 0);
    CHECK(room_output_is(&batch.rooms[0], 1U, 1U));
    CHECK(room_output_is(&batch.rooms[1], 0U, 0U));
    CHECK(room_output_is(&batch.rooms[invalid_index], 1U, 1U));
    puts("PASS joint baseline: Sensor Node telemetry drives valid actuator outputs");

    const ems_room_t previous = batch.rooms[invalid_index];
    SensorReading invalid = make_reading(invalid_index);
    invalid.indoor_temperature = NAN;
    CHECK(process_insert(&invalid) == 0);
    CHECK(!invalid.indoor_temperature_valid);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[invalid_index].timestamp_ns == previous.timestamp_ns);
    CHECK(snapshot[invalid_index].indoor_temperature ==
          make_reading(invalid_index).indoor_temperature);
    CHECK(sensor_build_telemetry_batch(snapshot, 2U, &batch) == 0);
    CHECK(batch.rooms[invalid_index].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(batch.rooms[invalid_index].timestamp_ns == previous.timestamp_ns);
    CHECK(batch.rooms[invalid_index].room_temp_mc == previous.room_temp_mc);
    CHECK(batch.rooms[invalid_index].occupied == previous.occupied);
    CHECK(submit_telemetry(&batch) == 0);
    CHECK(room_output_is(&batch.rooms[invalid_index], 0U, 0U));
    CHECK(room_output_is(&batch.rooms[0], 1U, 1U));
    CHECK(room_output_is(&batch.rooms[1], 0U, 0U));
    puts("PASS joint invalid-room case: current invalid bit overrides retained hot/occupied values");

    struct timespec timestamp_gap = {.tv_sec = 0, .tv_nsec = 1000000L};
    (void)nanosleep(&timestamp_gap, NULL);
    SensorReading recovered = make_reading(invalid_index);
    CHECK(process_insert(&recovered) == 0);
    CHECK(recovered.indoor_temperature_valid && recovered.outdoor_temperature_valid);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[invalid_index].timestamp_ns > previous.timestamp_ns);
    CHECK(sensor_build_telemetry_batch(snapshot, 3U, &batch) == 0);
    CHECK(batch.rooms[invalid_index].reserved == 0U);
    CHECK(batch.rooms[invalid_index].room_temp_mc == 32000);
    CHECK(batch.rooms[invalid_index].timestamp_ns == snapshot[invalid_index].timestamp_ns);
    CHECK(submit_telemetry(&batch) == 0);
    CHECK(room_output_is(&batch.rooms[invalid_index], 1U, 1U));
    CHECK(room_output_is(&batch.rooms[0], 1U, 1U));
    CHECK(room_output_is(&batch.rooms[1], 0U, 0U));
    puts("PASS joint recovery: valid telemetry clears invalid state and resumes outputs");
    result = EXIT_SUCCESS;

cleanup:
    if (actuator_started)
    {
        actuator_stop();
    }
    if (sensor_ready)
    {
        status = sensor_module_shutdown();
        if (status != 0)
        {
            fprintf(stderr, "FAIL sensor_module_shutdown status=%d\n", status);
            result = EXIT_FAILURE;
        }
    }
    if (result == EXIT_SUCCESS)
    {
        puts("RESULT joint Sensor Node/actuator handoff checks passed");
    }
    return result;
}
