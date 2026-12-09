#include "sensors.h"

int main(void)
{
    SensorReading readings[TOTAL_CLASSROOMS];

    sensor_module_init();

    sensor_collect_all(readings);

    sensor_display_readings(readings);

    return 0;
}