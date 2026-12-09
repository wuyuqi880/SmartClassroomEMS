#ifndef SENSORS_H
#define SENSORS_H

#define TOTAL_BUILDINGS 3
#define ROOMS_PER_BUILDING 5
#define TOTAL_CLASSROOMS 15

typedef struct
{
    int building_id;
    int room_id;
    int occupancy;
    float indoor_temperature;
    float outdoor_temperature;

} SensorReading;

void sensor_module_init(void);

void sensor_collect_all(
    SensorReading readings[TOTAL_CLASSROOMS]
);

void sensor_display_readings(
    SensorReading readings[TOTAL_CLASSROOMS]
);

#endif