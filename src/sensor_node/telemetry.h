#ifndef SENSOR_TELEMETRY_H
#define SENSOR_TELEMETRY_H

#include <stdint.h>

#include "protocol.h"
#include "sensors.h"

#define SENSOR_ROOM_RESERVED_INVALID UINT8_C(0x01)
#define SENSOR_ROOM_RESERVED_MASK UINT8_C(0x01)

/* Build a canonical 15-room protocol batch from global room order. */
int sensor_build_telemetry_batch(
    const SensorReading readings[TOTAL_CLASSROOMS],
    uint32_t sequence,
    ems_batch_t *batch
);

/* Map currently active sensor faults to the sensor module's anomaly bits. */
unsigned int sensor_reading_anomaly_flags(const SensorReading *reading);

#endif
