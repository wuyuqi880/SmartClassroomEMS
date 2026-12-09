
#include <stdio.h>
#include <pthread.h>

#include "sensors.h"

int main(void)
{
    pthread_t building_threads[TOTAL_BUILDINGS];

    BuildingThreadArgs thread_args[TOTAL_BUILDINGS];

    sensor_module_init();

    printf("\nStarting building sensor threads...\n");

    /* Create one thread for each building */
    for (int i = 0; i < TOTAL_BUILDINGS; i++)
    {
        thread_args[i].building_id = i + 1;

        int result = pthread_create(
            &building_threads[i],
            NULL,
            building_sensor_thread,
            &thread_args[i]
        );

        if (result != 0)
        {
            printf(
                "Failed to create Building %d thread. Error: %d\n",
                i + 1,
                result
            );

            return 1;
        }
    }

    printf("\nAll building sensor threads created.\n");
    printf("Press Ctrl+C to stop the application.\n");

    /* Wait for the three building threads */
    for (int i = 0; i < TOTAL_BUILDINGS; i++)
    {
        pthread_join(building_threads[i], NULL);
    }

    return 0;
}
