#include "actuator_adapter.h"

#include "actuator.h"
#include "telemetry.h"

#include <errno.h>

int sensor_actuator_process_snapshot(
    const SensorReading readings[TOTAL_CLASSROOMS],
    uint32_t sequence,
    uint64_t release_ns,
    ems_batch_t *batch)
{
    if (readings == NULL || batch == NULL || release_ns == 0U) return EINVAL;

    int status = sensor_build_telemetry_batch(readings, sequence, batch);
    if (status != 0) return status;

    status = actuator_submit_batch(batch, release_ns);
    if (status != 0) return status;
    status = actuator_wait(release_ns);
    if (status != 0) return status;

    for (uint32_t i = 0; i < ROOM_COUNT; i++) {
        actuator_relay(batch->rooms[i].room_id,
                       &batch->rooms[i].lamp_on,
                       &batch->rooms[i].ac_on);
    }
    return 0;
}
