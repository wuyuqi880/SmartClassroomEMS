
#ifndef SENSORS_H
#define SENSORS_H

#define TOTAL_BUILDINGS 3
#define ROOMS_PER_BUILDING 5
#define TOTAL_CLASSROOMS 15

#define SENSOR_INTERVAL_MS 100
#define SENSOR_RING_BUFFER_CAPACITY 64U

typedef struct
{
    int building_id;
    int room_id;
    int occupancy;
    float indoor_temperature;
    float outdoor_temperature;
    int confirmed_occupancy;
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

typedef struct
{
    int building_id;

} BuildingThreadArgs;

/* Sensor initialization */
void sensor_module_init(void);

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
