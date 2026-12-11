#ifndef EMS_SENSOR_ACTUATOR_ADAPTER_H
#define EMS_SENSOR_ACTUATOR_ADAPTER_H

#include <stdint.h>

#include "sensors.h"
#include "protocol.h"

/* Convert one filtered sensor snapshot, run the actuator, and add relay outputs. */
int sensor_actuator_process_snapshot(
    const SensorReading readings[TOTAL_CLASSROOMS],
    uint32_t sequence,
    uint64_t release_ns,
    ems_batch_t *batch
);

#endif
