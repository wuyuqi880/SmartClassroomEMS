#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "sensors.h"

void sensor_module_init(void)
{
    srand((unsigned int) time(NULL));

    printf("Sensor module initialized.\n");
    printf("Buildings: %d\n", TOTAL_BUILDINGS);
    printf("Classrooms: %d\n", TOTAL_CLASSROOMS);
}

void sensor_collect_all(
    SensorReading readings[TOTAL_CLASSROOMS])
{
    int index = 0;

    for (int building = 1;
         building <= TOTAL_BUILDINGS;
         building++)
    {
        for (int room = 1;
             room <= ROOMS_PER_BUILDING;
             room++)
        {
            readings[index].building_id = building;
            readings[index].room_id = room;

            /* Simulate classroom occupancy: 0-30 people */
            readings[index].occupancy = rand() % 31;

            /* Simulate indoor temperature: 18-30 Celsius */
            readings[index].indoor_temperature =
                18.0f + (rand() % 121) / 10.0f;

            /* Simulate outdoor temperature: 15-38 Celsius */
            readings[index].outdoor_temperature =
                15.0f + (rand() % 231) / 10.0f;

            index++;
        }
    }
}

void sensor_display_readings(
    SensorReading readings[TOTAL_CLASSROOMS])
{
    printf("\n===== CLASSROOM SENSOR READINGS =====\n");

    for (int i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        printf(
            "Building %d | Room %d | Occupancy: %d | "
            "Indoor: %.1f C | Outdoor: %.1f C\n",

            readings[i].building_id,
            readings[i].room_id,
            readings[i].occupancy,
            readings[i].indoor_temperature,
            readings[i].outdoor_temperature
        );
    }

    printf("=====================================\n");
}