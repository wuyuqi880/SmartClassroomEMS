#define _POSIX_C_SOURCE 200809L

#include "sensors.h"
#include "telemetry.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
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
            return 1; \
        } \
    } while (0)

static int safe_to_shutdown = 1;

static SensorReading make_reading(int building_id, int room_id)
{
    SensorReading reading = {0};
    reading.building_id = building_id;
    reading.room_id = room_id;
    reading.occupancy = 4;
    reading.confirmed_occupancy = 4;
    reading.occupancy_valid = 1;
    reading.indoor_temperature = 22.0f;
    reading.outdoor_temperature = 18.0f;
    reading.indoor_temperature_valid = 1;
    reading.outdoor_temperature_valid = 1;
    return reading;
}

static int test_collection_and_batch(void)
{
    SensorReading readings[TOTAL_CLASSROOMS];
    ems_batch_t batch;
    sensor_collect_all(readings);

    for (int i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        const int expected_building = i / ROOMS_PER_BUILDING + 1;
        const int expected_room = i % ROOMS_PER_BUILDING + 1;
        CHECK(readings[i].building_id == expected_building);
        CHECK(readings[i].room_id == expected_room);
        CHECK(readings[i].occupancy >= 0);
        CHECK(readings[i].occupancy <= SENSOR_MAX_OCCUPANCY);
        CHECK(readings[i].indoor_temperature_valid);
        CHECK(readings[i].outdoor_temperature_valid);
        CHECK(sensor_process_reading(&readings[i], &(unsigned int){0U}) == 0);
        CHECK(sensor_data_buffer_insert(&readings[i]) == 0);
    }
    CHECK(sensor_data_buffer_get_latest_snapshot(readings) == 0);

    readings[0].indoor_temperature = 10.0f;
    readings[0].outdoor_temperature = -10.0f;
    readings[1].indoor_temperature = 40.0f;
    readings[1].outdoor_temperature = 50.0f;
    readings[2].indoor_temperature = 20.1236f;
    readings[2].outdoor_temperature = -1.2346f;
    for (int i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        CHECK(sensor_process_reading(&readings[i], &(unsigned int){0U}) == 0);
        CHECK(sensor_data_buffer_insert(&readings[i]) == 0);
    }
    CHECK(sensor_data_buffer_get_latest_snapshot(readings) == 0);
    CHECK(sensor_build_telemetry_batch(readings, 77U, &batch) == 0);
    for (int i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        CHECK(batch.rooms[i].room_id == (uint32_t)i + 1U);
        CHECK(batch.rooms[i].seq_begin == batch.rooms[i].seq_end);
        CHECK(batch.rooms[i].timestamp_ns != 0U);
        CHECK(batch.rooms[i].occupied <= 1U);
        CHECK(batch.rooms[i].lamp_on == 0U);
        CHECK(batch.rooms[i].ac_on == 0U);
        CHECK(batch.rooms[i].reserved == 0U);
    }
    CHECK(batch.rooms[0].room_temp_mc == 10000);
    CHECK(batch.rooms[0].outdoor_temp_mc == -10000);
    CHECK(batch.rooms[1].room_temp_mc == 40000);
    CHECK(batch.rooms[1].outdoor_temp_mc == 50000);
    CHECK(batch.rooms[2].room_temp_mc == 20124);
    CHECK(batch.rooms[2].outdoor_temp_mc == -1235);

    readings[1].room_id = readings[0].room_id;
    CHECK(sensor_build_telemetry_batch(readings, 78U, &batch) == EINVAL);
    readings[1].room_id = 2;

    const SensorReading retained_room2 = readings[1];
    SensorReading invalid_indoor = make_reading(1, 2);
    invalid_indoor.indoor_temperature = NAN;
    unsigned int invalid_flags = 0U;
    CHECK(sensor_process_reading(&invalid_indoor, &invalid_flags) == 0);
    CHECK(!invalid_indoor.indoor_temperature_valid);
    CHECK(sensor_data_buffer_insert(&invalid_indoor) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(readings) == 0);
    CHECK(!readings[1].indoor_temperature_valid);
    CHECK(readings[1].indoor_temperature == retained_room2.indoor_temperature);
    CHECK(readings[1].outdoor_temperature == retained_room2.outdoor_temperature);
    CHECK(readings[1].confirmed_occupancy == retained_room2.confirmed_occupancy);
    CHECK(readings[1].timestamp_ns == retained_room2.timestamp_ns);
    CHECK(sensor_build_telemetry_batch(readings, 78U, &batch) == 0);
    CHECK(batch.rooms[1].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(batch.rooms[1].timestamp_ns == retained_room2.timestamp_ns);
    CHECK(batch.rooms[1].room_temp_mc == retained_room2.indoor_temperature * 1000.0f);
    CHECK(batch.rooms[1].outdoor_temp_mc == retained_room2.outdoor_temperature * 1000.0f);

    /* Direct malformed-input checks supplement the normal sensor/history flow. */
    readings[1].indoor_temperature = NAN;
    readings[1].indoor_temperature_valid = 0;
    CHECK(sensor_build_telemetry_batch(readings, 78U, &batch) == 0);
    CHECK(batch.rooms[1].reserved == SENSOR_ROOM_RESERVED_INVALID);
    readings[1].indoor_temperature = 41.0f;
    readings[1].indoor_temperature_valid = 1;
    CHECK(sensor_build_telemetry_batch(readings, 78U, &batch) == 0);
    CHECK(batch.rooms[1].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(sensor_build_telemetry_batch(readings, 0U, &batch) == EINVAL);
    return 0;
}

enum
{
    TEMP_FAULT_KEEP = 0,
    TEMP_FAULT_NAN,
    TEMP_FAULT_POSITIVE_INFINITY,
    TEMP_FAULT_NEGATIVE_INFINITY,
    TEMP_FAULT_BELOW_RANGE,
    TEMP_FAULT_ABOVE_RANGE
};

typedef struct
{
    size_t room_index;
    int indoor_fault;
    int outdoor_fault;
} TemperatureFaultCase;

static float temperature_fault_value(int fault, int indoor_sensor)
{
    switch (fault)
    {
        case TEMP_FAULT_NAN: return NAN;
        case TEMP_FAULT_POSITIVE_INFINITY: return INFINITY;
        case TEMP_FAULT_NEGATIVE_INFINITY: return -INFINITY;
        case TEMP_FAULT_BELOW_RANGE: return -11.0f;
        case TEMP_FAULT_ABOVE_RANGE: return indoor_sensor ? 41.0f : 51.0f;
        default: return 0.0f;
    }
}

static int test_invalid_sensor_snapshot_retention(void)
{
    static const TemperatureFaultCase cases[] = {
        {0U, TEMP_FAULT_NAN, TEMP_FAULT_KEEP},
        {1U, TEMP_FAULT_KEEP, TEMP_FAULT_NAN},
        {2U, TEMP_FAULT_POSITIVE_INFINITY, TEMP_FAULT_KEEP},
        {3U, TEMP_FAULT_NEGATIVE_INFINITY, TEMP_FAULT_KEEP},
        {4U, TEMP_FAULT_KEEP, TEMP_FAULT_POSITIVE_INFINITY},
        {5U, TEMP_FAULT_KEEP, TEMP_FAULT_NEGATIVE_INFINITY},
        {6U, TEMP_FAULT_BELOW_RANGE, TEMP_FAULT_KEEP},
        {7U, TEMP_FAULT_ABOVE_RANGE, TEMP_FAULT_KEEP},
        {8U, TEMP_FAULT_KEEP, TEMP_FAULT_BELOW_RANGE},
        {9U, TEMP_FAULT_KEEP, TEMP_FAULT_ABOVE_RANGE},
        {10U, TEMP_FAULT_NAN, TEMP_FAULT_POSITIVE_INFINITY}
    };

    SensorReading baseline[TOTAL_CLASSROOMS];
    SensorReading snapshot[TOTAL_CLASSROOMS];
    ems_batch_t batch;
    CHECK(sensor_data_buffer_init() == 0);

    for (size_t i = 0; i < TOTAL_CLASSROOMS; ++i)
    {
        SensorReading reading = make_reading(
            (int)(i / ROOMS_PER_BUILDING) + 1,
            (int)(i % ROOMS_PER_BUILDING) + 1);
        reading.occupancy = (int)(i % 10U);
        reading.indoor_temperature = 20.0f + (float)i;
        reading.outdoor_temperature = 10.0f + (float)i;
        unsigned int flags = 0U;
        CHECK(sensor_process_reading(&reading, &flags) == 0);
        CHECK(reading.indoor_temperature_valid);
        CHECK(reading.outdoor_temperature_valid);
        CHECK(sensor_data_buffer_insert(&reading) == 0);
    }
    CHECK(sensor_data_buffer_get_latest_snapshot(baseline) == 0);

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c)
    {
        const TemperatureFaultCase *test_case = &cases[c];
        const SensorReading *previous = &baseline[test_case->room_index];
        const int building_id = (int)(test_case->room_index / ROOMS_PER_BUILDING) + 1;
        const int room_id = (int)(test_case->room_index % ROOMS_PER_BUILDING) + 1;
        SensorReading reading = make_reading(building_id, room_id);
        reading.occupancy = previous->occupancy;
        reading.confirmed_occupancy = previous->confirmed_occupancy;
        reading.indoor_temperature = previous->indoor_temperature;
        reading.outdoor_temperature = previous->outdoor_temperature;
        if (test_case->indoor_fault != TEMP_FAULT_KEEP)
        {
            reading.indoor_temperature =
                temperature_fault_value(test_case->indoor_fault, 1);
        }
        if (test_case->outdoor_fault != TEMP_FAULT_KEEP)
        {
            reading.outdoor_temperature =
                temperature_fault_value(test_case->outdoor_fault, 0);
        }

        unsigned int flags = 0U;
        CHECK(sensor_process_reading(&reading, &flags) == 0);
        const int expected_indoor_valid =
            test_case->indoor_fault == TEMP_FAULT_KEEP;
        const int expected_outdoor_valid =
            test_case->outdoor_fault == TEMP_FAULT_KEEP;
        if (reading.indoor_temperature_valid != expected_indoor_valid ||
            reading.outdoor_temperature_valid != expected_outdoor_valid)
        {
            fprintf(stderr,
                    "FAIL temperature fault case %zu (room %zu): indoor=%d/expected=%d "
                    "outdoor=%d/expected=%d raw=(%g,%g)\n",
                    c,
                    test_case->room_index,
                    reading.indoor_temperature_valid,
                    expected_indoor_valid,
                    reading.outdoor_temperature_valid,
                    expected_outdoor_valid,
                    (double)reading.indoor_temperature,
                    (double)reading.outdoor_temperature);
        }
        CHECK(reading.indoor_temperature_valid == expected_indoor_valid);
        CHECK(reading.outdoor_temperature_valid == expected_outdoor_valid);
        CHECK(sensor_data_buffer_insert(&reading) == 0);
        CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);

        const SensorReading *retained = &snapshot[test_case->room_index];
        CHECK(retained->timestamp_ns == previous->timestamp_ns);
        CHECK(retained->indoor_temperature == previous->indoor_temperature);
        CHECK(retained->outdoor_temperature == previous->outdoor_temperature);
        CHECK(retained->confirmed_occupancy == previous->confirmed_occupancy);
        CHECK(sensor_build_telemetry_batch(
                  snapshot, 78U + (uint32_t)c, &batch) == 0);
        const ems_room_t *room = &batch.rooms[test_case->room_index];
        CHECK(room->reserved == SENSOR_ROOM_RESERVED_INVALID);
        CHECK((room->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
        CHECK(room->timestamp_ns == previous->timestamp_ns);
        CHECK(room->room_temp_mc == (int32_t)(previous->indoor_temperature * 1000.0f));
        CHECK(room->outdoor_temp_mc == (int32_t)(previous->outdoor_temperature * 1000.0f));
        CHECK(room->occupied == (previous->confirmed_occupancy > 0 ? 1U : 0U));

        if (c == 0U)
        {
            for (size_t i = 1; i < TOTAL_CLASSROOMS; ++i)
            {
                CHECK(batch.rooms[i].reserved == 0U);
            }
        }
    }

    /* Invalid validity values are not accepted as true; good retained data stays stale. */
    SensorReading invalid_flags[TOTAL_CLASSROOMS];
    for (size_t i = 0; i < TOTAL_CLASSROOMS; ++i)
    {
        invalid_flags[i] = baseline[i];
    }
    invalid_flags[11].indoor_temperature_valid = 2;
    CHECK(sensor_build_telemetry_batch(invalid_flags, 90U, &batch) == 0);
    CHECK(batch.rooms[11].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(batch.rooms[11].timestamp_ns == baseline[11].timestamp_ns);

    /* A malformed record without usable retained values emits invalid placeholders. */
    invalid_flags[12] = baseline[12];
    invalid_flags[12].indoor_temperature = NAN;
    invalid_flags[12].indoor_temperature_valid = 0;
    CHECK(sensor_build_telemetry_batch(invalid_flags, 91U, &batch) == 0);
    CHECK(batch.rooms[12].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(batch.rooms[12].timestamp_ns == 0U);
    CHECK(batch.rooms[12].room_temp_mc == 0);
    CHECK(batch.rooms[12].outdoor_temp_mc == 0);
    CHECK(batch.rooms[12].occupied == 0U);

    SensorReading recovered = make_reading(1, 1);
    recovered.occupancy = baseline[0].occupancy;
    recovered.indoor_temperature = 25.0f;
    recovered.outdoor_temperature = 16.0f;
    unsigned int recovery_flags = 0U;
    CHECK(sensor_process_reading(&recovered, &recovery_flags) == 0);
    CHECK(sensor_data_buffer_insert(&recovered) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[0].timestamp_ns > baseline[0].timestamp_ns);
    CHECK(snapshot[0].indoor_temperature == 25.0f);
    CHECK(snapshot[0].outdoor_temperature == 16.0f);
    CHECK(sensor_build_telemetry_batch(snapshot, 92U, &batch) == 0);
    CHECK(batch.rooms[0].reserved == 0U);
    CHECK(batch.rooms[0].timestamp_ns == snapshot[0].timestamp_ns);
    CHECK(batch.rooms[0].room_temp_mc == 25000);
    CHECK(batch.rooms[0].outdoor_temp_mc == 16000);
    return 0;
}

static int test_invalid_room_without_previous_snapshot(void)
{
    SensorReading snapshot[TOTAL_CLASSROOMS];
    ems_batch_t batch;
    CHECK(sensor_data_buffer_init() == 0);

    for (size_t i = 0; i < TOTAL_CLASSROOMS - 1U; ++i)
    {
        SensorReading reading = make_reading(
            (int)(i / ROOMS_PER_BUILDING) + 1,
            (int)(i % ROOMS_PER_BUILDING) + 1);
        reading.indoor_temperature = 21.0f;
        reading.outdoor_temperature = 17.0f;
        unsigned int flags = 0U;
        CHECK(sensor_process_reading(&reading, &flags) == 0);
        CHECK(sensor_data_buffer_insert(&reading) == 0);
    }

    SensorReading first_invalid = make_reading(TOTAL_BUILDINGS, ROOMS_PER_BUILDING);
    first_invalid.indoor_temperature = NAN;
    first_invalid.outdoor_temperature = INFINITY;
    unsigned int invalid_flags = 0U;
    CHECK(sensor_process_reading(&first_invalid, &invalid_flags) == 0);
    CHECK(sensor_data_buffer_insert(&first_invalid) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[TOTAL_CLASSROOMS - 1U].timestamp_ns == 0U);
    CHECK(snapshot[TOTAL_CLASSROOMS - 1U].indoor_temperature == 0.0f);
    CHECK(snapshot[TOTAL_CLASSROOMS - 1U].outdoor_temperature == 0.0f);
    CHECK(sensor_build_telemetry_batch(snapshot, 93U, &batch) == 0);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].timestamp_ns == 0U);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].room_temp_mc == 0);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].outdoor_temp_mc == 0);
    for (size_t i = 0; i < TOTAL_CLASSROOMS - 1U; ++i)
    {
        CHECK(batch.rooms[i].reserved == 0U);
    }

    SensorReading recovered = make_reading(TOTAL_BUILDINGS, ROOMS_PER_BUILDING);
    recovered.indoor_temperature = 24.0f;
    recovered.outdoor_temperature = 16.0f;
    unsigned int recovery_flags = 0U;
    CHECK(sensor_process_reading(&recovered, &recovery_flags) == 0);
    CHECK(sensor_data_buffer_insert(&recovered) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[TOTAL_CLASSROOMS - 1U].timestamp_ns != 0U);
    CHECK(sensor_build_telemetry_batch(snapshot, 94U, &batch) == 0);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].reserved == 0U);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].room_temp_mc == 24000);
    CHECK(batch.rooms[TOTAL_CLASSROOMS - 1U].outdoor_temp_mc == 16000);
    return 0;
}

static int test_filtering_and_recovery(void)
{
    unsigned int flags = 0U;
    SensorReading reading = make_reading(1, 1);
    CHECK(sensor_process_reading(NULL, &flags) == EINVAL);
    CHECK(sensor_process_reading(&reading, NULL) == EINVAL);

    reading.building_id = 0;
    CHECK(sensor_process_reading(&reading, &flags) == EINVAL);
    reading.building_id = 1;
    reading.room_id = ROOMS_PER_BUILDING + 1;
    CHECK(sensor_process_reading(&reading, &flags) == EINVAL);
    reading.room_id = 1;

    reading.occupancy = 4;
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK(reading.confirmed_occupancy == 4);

    reading.occupancy = 8;
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK(reading.confirmed_occupancy == 4);

    reading.occupancy = SENSOR_MAX_OCCUPANCY + 1;
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK(!reading.occupancy_valid);
    CHECK(reading.confirmed_occupancy == 4);
    CHECK((flags & SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG) != 0U);
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK((flags & SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG) == 0U);

    reading.occupancy = 8;
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK(reading.occupancy_valid);
    CHECK(reading.confirmed_occupancy == 4);
    CHECK(sensor_process_reading(&reading, &flags) == 0);
    CHECK(reading.confirmed_occupancy == 8);
    CHECK(reading.indoor_temperature_average == 22.0f);

    SensorReading temperature = make_reading(1, 4);
    temperature.indoor_temperature = 20.0f;
    temperature.outdoor_temperature = 16.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    temperature.indoor_temperature = 22.0f;
    temperature.outdoor_temperature = 18.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    temperature.indoor_temperature = 24.0f;
    temperature.outdoor_temperature = 20.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(temperature.indoor_temperature_average == 22.0f);
    CHECK(temperature.outdoor_temperature_average == 18.0f);

    temperature.indoor_temperature = NAN;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(!temperature.indoor_temperature_valid);
    CHECK((flags & SENSOR_ANOMALY_INVALID_INDOOR_FLAG) != 0U);
    CHECK(temperature.indoor_temperature_average == 22.0f);
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK((flags & SENSOR_ANOMALY_INVALID_INDOOR_FLAG) == 0U);

    temperature.indoor_temperature = INFINITY;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(!temperature.indoor_temperature_valid);
    temperature.indoor_temperature = 20.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(temperature.indoor_temperature_valid);
    CHECK(temperature.indoor_temperature_average == 22.0f);

    temperature.outdoor_temperature = -11.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(!temperature.outdoor_temperature_valid);
    CHECK((flags & SENSOR_ANOMALY_INVALID_OUTDOOR_FLAG) != 0U);
    temperature.outdoor_temperature = 18.0f;
    CHECK(sensor_process_reading(&temperature, &flags) == 0);
    CHECK(temperature.outdoor_temperature_valid);

    SensorReading stuck = make_reading(1, 2);
    int stuck_alerts = 0;
    for (int i = 0; i < 10; i++)
    {
        CHECK(sensor_process_reading(&stuck, &flags) == 0);
        if ((flags & SENSOR_ANOMALY_STUCK_INDOOR_FLAG) != 0U)
        {
            stuck_alerts++;
        }
    }
    CHECK(stuck.indoor_temperature_stuck);
    CHECK(stuck_alerts == 1);
    stuck.indoor_temperature = 23.0f;
    CHECK(sensor_process_reading(&stuck, &flags) == 0);
    CHECK(!stuck.indoor_temperature_stuck);

    SensorReading occupied = make_reading(1, 3);
    occupied.occupancy = 0;
    for (int i = 0; i < 10; i++)
    {
        CHECK(sensor_process_reading(&occupied, &flags) == 0);
    }
    CHECK(occupied.occupancy_stuck);
    CHECK((flags & SENSOR_ANOMALY_STUCK_OCCUPANCY_FLAG) != 0U);
    return 0;
}

#if SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_A_NONE
typedef struct
{
    int building_id;
    int room_id;
    int status;
} WriterArgs;

typedef struct
{
    int status;
} SnapshotReaderArgs;

static void *history_writer(void *arg)
{
    WriterArgs *writer = arg;
    for (int i = 0; i < 1000; i++)
    {
        SensorReading reading = make_reading(
            writer->building_id,
            writer->room_id
        );
        reading.occupancy = i % (SENSOR_MAX_OCCUPANCY + 1);
        reading.confirmed_occupancy = reading.occupancy;
        reading.indoor_temperature = 1000.0f + (float)i;
        reading.indoor_temperature_average = reading.indoor_temperature;
        reading.outdoor_temperature = 2000.0f + (float)i;
        reading.outdoor_temperature_average = reading.outdoor_temperature;
        writer->status = sensor_data_buffer_insert(&reading);
        if (writer->status != 0)
        {
            return NULL;
        }
    }
    return NULL;
}

static void *snapshot_reader(void *arg)
{
    SnapshotReaderArgs *reader = arg;
    SensorReading snapshot[TOTAL_CLASSROOMS];

    for (int iteration = 0; iteration < 1000; iteration++)
    {
        reader->status = sensor_data_buffer_get_latest_snapshot(snapshot);
        if (reader->status != 0)
        {
            return NULL;
        }

        for (int i = 0; i < TOTAL_CLASSROOMS; i++)
        {
            if (snapshot[i].building_id != i / ROOMS_PER_BUILDING + 1 ||
                snapshot[i].room_id != i % ROOMS_PER_BUILDING + 1)
            {
                reader->status = EPROTO;
                return NULL;
            }

#if SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_A_NONE
            if (snapshot[i].room_seq_begin != snapshot[i].room_seq_end)
            {
                reader->status = EPROTO;
                return NULL;
            }
#endif

            if (snapshot[i].indoor_temperature >= 1000.0f &&
                (snapshot[i].indoor_temperature_average !=
                     snapshot[i].indoor_temperature ||
                 snapshot[i].outdoor_temperature_average !=
                     snapshot[i].outdoor_temperature ||
                 snapshot[i].outdoor_temperature -
                     snapshot[i].indoor_temperature != 1000.0f))
            {
                reader->status = EPROTO;
                return NULL;
            }
        }
    }
    return NULL;
}
#endif

static int test_history_and_snapshot(void)
{
    SensorReading reading = make_reading(1, 1);
    unsigned int count = 0U;
    unsigned int after_invalid = 0U;
    CHECK(sensor_data_buffer_init() == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(NULL) == EINVAL);
    CHECK(sensor_data_buffer_get_latest_snapshot((SensorReading[TOTAL_CLASSROOMS]){{0}}) == EAGAIN);
    CHECK(sensor_data_buffer_insert(NULL) == EINVAL);
    reading.building_id = 0;
    CHECK(sensor_data_buffer_insert(&reading) == EINVAL);
    CHECK(sensor_data_buffer_get_count(&after_invalid) == 0);
    CHECK(after_invalid == 0U);

    for (int i = 0; i < 70; i++)
    {
        reading.building_id = i / ROOMS_PER_BUILDING % TOTAL_BUILDINGS + 1;
        reading.room_id = i % ROOMS_PER_BUILDING + 1;
        reading.occupancy = i % (SENSOR_MAX_OCCUPANCY + 1);
        CHECK(sensor_data_buffer_insert(&reading) == 0);
    }
    CHECK(sensor_data_buffer_get_count(&count) == 0);
    CHECK(count == SENSOR_RING_BUFFER_CAPACITY);
    CHECK(sensor_data_buffer_get_recent(0U, &reading) == 0);
    CHECK(reading.occupancy == 69 % (SENSOR_MAX_OCCUPANCY + 1));
    CHECK(sensor_data_buffer_get_recent(SENSOR_RING_BUFFER_CAPACITY - 1U, &reading) == 0);
    CHECK(reading.occupancy == 6);
    CHECK(sensor_data_buffer_get_recent(SENSOR_RING_BUFFER_CAPACITY, &reading) == ERANGE);

    SensorReading snapshot[TOTAL_CLASSROOMS];
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    for (int i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        CHECK(snapshot[i].building_id == i / ROOMS_PER_BUILDING + 1);
        CHECK(snapshot[i].room_id == i % ROOMS_PER_BUILDING + 1);
    }
    CHECK(snapshot[0].room_seq_begin == snapshot[0].room_seq_end);
    CHECK(snapshot[1].room_seq_begin == snapshot[1].room_seq_end);
    CHECK(snapshot[0].room_seq_end != snapshot[10].room_seq_end);
    snapshot[0].room_seq_begin = 41U;
    snapshot[0].room_seq_end = 42U;
    ems_batch_t sequence_batch;
    CHECK(sensor_build_telemetry_batch(snapshot, 9U, &sequence_batch) == 0);
    CHECK(sequence_batch.rooms[0].seq_begin == 41U);
    CHECK(sequence_batch.rooms[0].seq_end == 42U);
    CHECK(sequence_batch.rooms[0].seq_end != 9U);

    SensorReading invalid_occupancy = make_reading(1, 1);
    invalid_occupancy.occupancy = SENSOR_MAX_OCCUPANCY + 1;
    invalid_occupancy.occupancy_valid = 0;
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    const uint64_t retained_timestamp = snapshot[0].timestamp_ns;
    const float retained_temp = snapshot[0].indoor_temperature;
    const int retained_occupancy = snapshot[0].confirmed_occupancy;
    CHECK(sensor_data_buffer_insert(&invalid_occupancy) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(!snapshot[0].occupancy_valid);
    CHECK(snapshot[0].timestamp_ns == retained_timestamp);
    CHECK(snapshot[0].indoor_temperature == retained_temp);
    CHECK(snapshot[0].confirmed_occupancy == retained_occupancy);
    ems_batch_t invalid_batch;
    CHECK(sensor_build_telemetry_batch(snapshot, 10U, &invalid_batch) == 0);
    CHECK(invalid_batch.rooms[0].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK((invalid_batch.rooms[0].reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) == 0U);
    CHECK(invalid_batch.rooms[0].timestamp_ns == retained_timestamp);

    SensorReading invalid_temp = make_reading(1, 1);
    invalid_temp.indoor_temperature = 45.0f;
    invalid_temp.indoor_temperature_valid = 0;
    CHECK(sensor_data_buffer_insert(&invalid_temp) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[0].timestamp_ns == retained_timestamp);
    CHECK(snapshot[0].indoor_temperature == retained_temp);
    CHECK(sensor_build_telemetry_batch(snapshot, 11U, &invalid_batch) == 0);
    CHECK(invalid_batch.rooms[0].reserved == SENSOR_ROOM_RESERVED_INVALID);

    SensorReading invalid_outdoor = make_reading(1, 1);
    invalid_outdoor.outdoor_temperature = -20.0f;
    invalid_outdoor.outdoor_temperature_valid = 0;
    CHECK(sensor_data_buffer_insert(&invalid_outdoor) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[0].timestamp_ns == retained_timestamp);
    CHECK(sensor_build_telemetry_batch(snapshot, 12U, &invalid_batch) == 0);
    CHECK(invalid_batch.rooms[0].reserved == SENSOR_ROOM_RESERVED_INVALID);

    CHECK(sensor_data_buffer_init() == 0);
    for (int i = 0; i < TOTAL_CLASSROOMS; ++i)
    {
        if (i == 1) continue;
        SensorReading seeded = make_reading(
            i / ROOMS_PER_BUILDING + 1,
            i % ROOMS_PER_BUILDING + 1);
        CHECK(sensor_data_buffer_insert(&seeded) == 0);
    }
    SensorReading initial_invalid = make_reading(1, 2);
    initial_invalid.occupancy_valid = 0;
    CHECK(sensor_data_buffer_insert(&initial_invalid) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[1].timestamp_ns == 0U);
    CHECK(sensor_build_telemetry_batch(snapshot, 13U, &invalid_batch) == 0);
    CHECK(invalid_batch.rooms[1].reserved == SENSOR_ROOM_RESERVED_INVALID);
    CHECK(invalid_batch.rooms[1].timestamp_ns == 0U);

    SensorReading recovered = make_reading(1, 1);
    recovered.indoor_temperature = 25.0f;
    const struct timespec timestamp_gap = {.tv_sec = 0, .tv_nsec = 1000000L};
    (void)nanosleep(&timestamp_gap, NULL);
    CHECK(sensor_data_buffer_insert(&recovered) == 0);
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
    CHECK(snapshot[0].occupancy_valid && snapshot[0].indoor_temperature_valid &&
          snapshot[0].outdoor_temperature_valid);
    CHECK(snapshot[0].timestamp_ns > retained_timestamp);
    CHECK(sensor_build_telemetry_batch(snapshot, 14U, &invalid_batch) == 0);
    CHECK(invalid_batch.rooms[0].reserved == 0U);

#if SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_A_NONE
    puts("SKIP concurrent history writers in unsafe Run A mode");
#else
    pthread_t threads[3];
    WriterArgs writers[3] = {
        {.building_id = 1, .room_id = 1, .status = 0},
        {.building_id = 2, .room_id = 3, .status = 0},
        {.building_id = 3, .room_id = 5, .status = 0}
    };
    SnapshotReaderArgs snapshot_reader_args = {.status = 0};
    pthread_t snapshot_thread;
    int snapshot_started = 0;
    int snapshot_create_status = pthread_create(
        &snapshot_thread,
        NULL,
        snapshot_reader,
        &snapshot_reader_args
    );
    if (snapshot_create_status != 0)
    {
        fprintf(stderr, "FAIL snapshot pthread_create: %d\n", snapshot_create_status);
        return 1;
    }
    snapshot_started = 1;
    int started = 0;
    for (int i = 0; i < 3; i++)
    {
        int create_status = pthread_create(
            &threads[i],
            NULL,
            history_writer,
            &writers[i]
        );
        if (create_status != 0)
        {
            fprintf(stderr, "FAIL pthread_create: %d\n", create_status);
            for (int j = 0; j < started; j++)
            {
                int join_status = pthread_join(threads[j], NULL);
                if (join_status != 0)
                {
                    fprintf(stderr, "FAIL pthread_join writer %d: %d\n", j, join_status);
                    safe_to_shutdown = 0;
                }
            }
            if (snapshot_started)
            {
                int join_status = pthread_join(snapshot_thread, NULL);
                if (join_status != 0)
                {
                    fprintf(stderr, "FAIL pthread_join snapshot reader: %d\n", join_status);
                    safe_to_shutdown = 0;
                }
            }
            return 1;
        }
        started++;
    }
    int join_failures = 0;
    for (int i = 0; i < started; i++)
    {
        int join_status = pthread_join(threads[i], NULL);
        if (join_status != 0)
        {
            fprintf(stderr, "FAIL pthread_join writer %d: %d\n", i, join_status);
            join_failures++;
            safe_to_shutdown = 0;
        }
        else if (writers[i].status != 0)
        {
            fprintf(stderr, "FAIL writer %d status: %d\n", i, writers[i].status);
            join_failures++;
        }
    }
    int snapshot_join_status = pthread_join(snapshot_thread, NULL);
    if (snapshot_join_status != 0)
    {
        fprintf(stderr, "FAIL pthread_join snapshot reader: %d\n", snapshot_join_status);
        join_failures++;
        safe_to_shutdown = 0;
    }
    else if (snapshot_reader_args.status != 0)
    {
        fprintf(stderr, "FAIL snapshot reader status: %d\n", snapshot_reader_args.status);
        join_failures++;
    }
    if (join_failures != 0)
    {
        return 1; /* Caller must not destroy module synchronization resources. */
    }
    CHECK(sensor_data_buffer_get_latest_snapshot(snapshot) == 0);
#endif
    return 0;
}

int main(void)
{
    if (sensor_module_init() != 0)
    {
        fputs("FAIL sensor_module_init\n", stderr);
        return EXIT_FAILURE;
    }

    if (test_collection_and_batch() != 0)
    {
        (void)sensor_module_shutdown();
        return EXIT_FAILURE;
    }

    if (sensor_module_shutdown() != 0 || sensor_module_init() != 0)
    {
        fputs("FAIL resetting sensor module between tests\n", stderr);
        return EXIT_FAILURE;
    }

    if (test_invalid_sensor_snapshot_retention() != 0)
    {
        (void)sensor_module_shutdown();
        return EXIT_FAILURE;
    }

    if (sensor_module_shutdown() != 0 || sensor_module_init() != 0)
    {
        fputs("FAIL resetting sensor module before no-snapshot test\n", stderr);
        return EXIT_FAILURE;
    }

    if (test_invalid_room_without_previous_snapshot() != 0)
    {
        (void)sensor_module_shutdown();
        return EXIT_FAILURE;
    }

    if (sensor_module_shutdown() != 0 || sensor_module_init() != 0)
    {
        fputs("FAIL resetting sensor module before filtering test\n", stderr);
        return EXIT_FAILURE;
    }

    if (test_filtering_and_recovery() != 0)
    {
        (void)sensor_module_shutdown();
        return EXIT_FAILURE;
    }

    if (sensor_module_shutdown() != 0 || sensor_module_init() != 0)
    {
        fputs("FAIL resetting sensor module before history tests\n", stderr);
        return EXIT_FAILURE;
    }

    if (test_history_and_snapshot() != 0)
    {
        if (safe_to_shutdown)
            (void)sensor_module_shutdown();
        else
            fputs("Sensor resources retained until process exit: a worker may remain active.\n", stderr);
        return EXIT_FAILURE;
    }

    if (sensor_module_shutdown() != 0)
    {
        fputs("FAIL sensor_module_shutdown\n", stderr);
        return EXIT_FAILURE;
    }
    if (sensor_module_init() != 0 || sensor_module_shutdown() != 0)
    {
        fputs("FAIL repeated sensor module lifecycle\n", stderr);
        return EXIT_FAILURE;
    }

    puts("RESULT sensor node unit checks passed");
    return EXIT_SUCCESS;
}
