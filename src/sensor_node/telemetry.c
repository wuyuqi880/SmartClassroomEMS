#define _POSIX_C_SOURCE 200809L

#include "telemetry.h"

#include <errno.h>
#include <stdint.h>

_Static_assert(TOTAL_CLASSROOMS == ROOM_COUNT,
               "Sensor room count must match the shared protocol");

/* Ordered bounds reject NaN and positive or negative infinity. */
static int temperature_in_range(float temperature_c, float minimum, float maximum)
{
    return temperature_c >= minimum && temperature_c <= maximum;
}

static int temperature_to_milli_celsius(float temperature_c, int32_t *out)
{
    if (out == NULL || !temperature_in_range(temperature_c, -10.0f, 50.0f))
    {
        return ERANGE;
    }

    const float scaled = temperature_c * 1000.0f;
    const float rounded = scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f;
    *out = (int32_t)rounded;
    return 0;
}

static int indoor_temperature_to_milli_celsius(
    float temperature_c,
    int32_t *out)
{
    if (out == NULL || !temperature_in_range(temperature_c, 10.0f, 40.0f))
    {
        return ERANGE;
    }

    const float scaled = temperature_c * 1000.0f;
    const float rounded = scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f;
    *out = (int32_t)rounded;
    return 0;
}

int sensor_build_telemetry_batch(
    const SensorReading readings[TOTAL_CLASSROOMS],
    uint32_t sequence,
    ems_batch_t *batch)
{
    if (readings == NULL || batch == NULL || sequence == 0U)
    {
        return EINVAL;
    }

    ems_batch_t candidate = {0};
    for (size_t i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        const int expected_building = (int)(i / ROOMS_PER_BUILDING) + 1;
        const int expected_room = (int)(i % ROOMS_PER_BUILDING) + 1;
        const SensorReading *reading = &readings[i];

        if (reading->building_id != expected_building ||
            reading->room_id != expected_room)
        {
            return EINVAL;
        }

        const int indoor_temperature_valid =
            reading->indoor_temperature_valid == 1 &&
            reading->indoor_temperature_stuck == 0 &&
            temperature_in_range(reading->indoor_temperature, 10.0f, 40.0f);
        const int outdoor_temperature_valid =
            reading->outdoor_temperature_valid == 1 &&
            reading->outdoor_temperature_stuck == 0 &&
            temperature_in_range(reading->outdoor_temperature, -10.0f, 50.0f);
        const int occupancy_valid = reading->occupancy_valid == 1 &&
            reading->occupancy_stuck == 0 &&
            reading->occupancy >= 0 &&
            reading->occupancy <= SENSOR_MAX_OCCUPANCY &&
            reading->confirmed_occupancy >= 0 &&
            reading->confirmed_occupancy <= SENSOR_MAX_OCCUPANCY;
        const int room_valid = occupancy_valid &&
            indoor_temperature_valid && outdoor_temperature_valid &&
            reading->timestamp_ns != 0U;
        const int retained_snapshot_available = reading->timestamp_ns != 0U &&
            reading->occupancy >= 0 &&
            reading->occupancy <= SENSOR_MAX_OCCUPANCY &&
            reading->confirmed_occupancy >= 0 &&
            reading->confirmed_occupancy <= SENSOR_MAX_OCCUPANCY &&
            temperature_in_range(reading->indoor_temperature, 10.0f, 40.0f) &&
            temperature_in_range(reading->outdoor_temperature, -10.0f, 50.0f);

        ems_room_t *room = &candidate.rooms[i];
        room->room_id = (uint32_t)i + 1U;
        room->seq_begin = reading->room_seq_begin;
        room->seq_end = reading->room_seq_end;
        if (room_valid || retained_snapshot_available)
        {
            int status = indoor_temperature_to_milli_celsius(
                reading->indoor_temperature, &room->room_temp_mc);
            if (status != 0) return status;
            status = temperature_to_milli_celsius(
                reading->outdoor_temperature, &room->outdoor_temp_mc);
            if (status != 0) return status;
            room->timestamp_ns = reading->timestamp_ns;
            room->occupied = reading->confirmed_occupancy > 0 ? 1U : 0U;
        }
        else
        {
            /* No trustworthy retained snapshot is available for this room. */
            room->timestamp_ns = 0U;
            room->room_temp_mc = 0;
            room->outdoor_temp_mc = 0;
            room->occupied = 0U;
        }

        room->reserved = room_valid ? 0U : SENSOR_ROOM_RESERVED_INVALID;
        /* Actuator decisions belong to Member 2; sensor batches report off. */
        room->lamp_on = 0U;
        room->ac_on = 0U;
        room->reserved &= SENSOR_ROOM_RESERVED_MASK;
    }

    *batch = candidate;
    return 0;
}

unsigned int sensor_reading_anomaly_flags(const SensorReading *reading)
{
    if (reading == NULL)
    {
        return 0U;
    }

    unsigned int flags = 0U;
    if (!reading->indoor_temperature_valid)
    {
        flags |= SENSOR_ANOMALY_INVALID_INDOOR_FLAG;
    }
    if (!reading->outdoor_temperature_valid)
    {
        flags |= SENSOR_ANOMALY_INVALID_OUTDOOR_FLAG;
    }
    if (reading->indoor_temperature_stuck)
    {
        flags |= SENSOR_ANOMALY_STUCK_INDOOR_FLAG;
    }
    if (reading->outdoor_temperature_stuck)
    {
        flags |= SENSOR_ANOMALY_STUCK_OUTDOOR_FLAG;
    }
    if (reading->occupancy_stuck)
    {
        flags |= SENSOR_ANOMALY_STUCK_OCCUPANCY_FLAG;
    }
    if (!reading->occupancy_valid)
    {
        flags |= SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG;
    }
    return flags;
}
