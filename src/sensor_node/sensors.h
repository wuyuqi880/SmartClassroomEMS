
#ifndef SENSORS_H
#define SENSORS_H

#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>

#define TOTAL_BUILDINGS 3
#define ROOMS_PER_BUILDING 5
#define TOTAL_CLASSROOMS 15

#define SENSOR_INTERVAL_MS 100
#define SENSOR_RING_BUFFER_CAPACITY 64U
#define SENSOR_MAX_OCCUPANCY 30

#define SENSOR_ANOMALY_INVALID_INDOOR_FLAG (1U << 0)
#define SENSOR_ANOMALY_INVALID_OUTDOOR_FLAG (1U << 1)
#define SENSOR_ANOMALY_STUCK_INDOOR_FLAG (1U << 2)
#define SENSOR_ANOMALY_STUCK_OUTDOOR_FLAG (1U << 3)
#define SENSOR_ANOMALY_STUCK_OCCUPANCY_FLAG (1U << 4)
#define SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG (1U << 5)

#define SENSOR_SYNC_RUN_A_NONE 0
#define SENSOR_SYNC_RUN_B_MUTEX 1
#define SENSOR_SYNC_RUN_C_PRIO_INHERIT 2

#ifndef SENSOR_SYNC_MODE
#define SENSOR_SYNC_MODE SENSOR_SYNC_RUN_B_MUTEX
#endif

#if SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_A_NONE && \
    SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_B_MUTEX && \
    SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_C_PRIO_INHERIT
#error "Invalid SENSOR_SYNC_MODE"
#endif

typedef struct
{
    int building_id;
    int room_id;
    int occupancy;
    float indoor_temperature;
    float outdoor_temperature;
    int confirmed_occupancy;
    int occupancy_valid;
    /* Timestamp of the latest complete valid snapshot; zero means none exists. */
    uint64_t timestamp_ns;
    uint32_t room_seq_begin;
    uint32_t room_seq_end;
    float indoor_temperature_average;
    float outdoor_temperature_average;
    int indoor_temperature_valid;
    int outdoor_temperature_valid;
    int indoor_temperature_stuck;
    int outdoor_temperature_stuck;
    int occupancy_stuck;

} SensorReading;

/*
 * Retrieval index 0 is newest; functions return 0 or an errno value.
 */
int sensor_data_buffer_init(void);
int sensor_data_buffer_insert(const SensorReading *reading);
int sensor_data_buffer_get_recent(
    unsigned int recent_index,
    SensorReading *reading
);
int sensor_data_buffer_get_count(unsigned int *count);
/* Copy one latest reading per classroom in global room order (1 through 15). */
int sensor_data_buffer_get_latest_snapshot(
    SensorReading readings[TOTAL_CLASSROOMS]
);

/* Validate and update one reading's filter state and anomaly flags. */
int sensor_process_reading(SensorReading *reading, unsigned int *anomaly_flags);

typedef struct
{
    int building_id;
    atomic_bool *shutdown_requested;
    /* Written by the worker; read by the owner only after pthread_join(). */
    int status;

} BuildingThreadArgs;

/* Repeated successful initialization is a no-op. */
int sensor_module_init(void);

/* Call after all building sensor threads have joined. */
int sensor_module_shutdown(void);

/* Collect readings for all classrooms */
void sensor_collect_all(
    SensorReading readings[TOTAL_CLASSROOMS]
);

/* Collect readings for one building */
void sensor_collect_building(
    int building_id,
    SensorReading readings[ROOMS_PER_BUILDING],
    unsigned int *seed
);

/* Display readings */
void sensor_display_readings(
    SensorReading readings[TOTAL_CLASSROOMS]
);

/* Building sensor thread */
void *building_sensor_thread(void *arg);

#endif
