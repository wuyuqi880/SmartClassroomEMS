#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>

#include "sensors.h"

static volatile sig_atomic_t shutdown_requested;

static void handle_shutdown_signal(int signal_number)
{
    (void)signal_number;
    shutdown_requested = 1;
}

static int install_shutdown_handlers(void)
{
    struct sigaction action = {0};
    action.sa_handler = handle_shutdown_signal;

    if (sigemptyset(&action.sa_mask) == -1)
    {
        return errno;
    }

    if (sigaction(SIGINT, &action, NULL) == -1)
    {
        return errno;
    }

    if (sigaction(SIGTERM, &action, NULL) == -1)
    {
        return errno;
    }

    return 0;
}

int main(void)
{
    pthread_t building_threads[TOTAL_BUILDINGS];
    BuildingThreadArgs thread_args[TOTAL_BUILDINGS];
    int created_threads = 0;
    int exit_status = 0;
    int all_created_threads_joined = 1;

    int status = install_shutdown_handlers();

    if (status != 0)
    {
        fprintf(stderr, "Failed to install shutdown handlers: %d\n", status);
        return 1;
    }

    status = sensor_module_init();

    if (status != 0)
    {
        fprintf(stderr, "Sensor module initialization failed: %d\n", status);
        int cleanup_status = sensor_module_shutdown();

        if (cleanup_status != 0)
        {
            fprintf(stderr, "Sensor module cleanup failed: %d\n", cleanup_status);
        }

        return 1;
    }

    printf("\nStarting building sensor threads...\n");
    printf("Press Ctrl+C to stop the application.\n");

    /* Create one thread for each building */
    for (int i = 0; i < TOTAL_BUILDINGS; i++)
    {
        if (shutdown_requested)
        {
            break;
        }

        thread_args[i].building_id = i + 1;
        thread_args[i].shutdown_requested = &shutdown_requested;
        thread_args[i].status = 0;

        status = pthread_create(
            &building_threads[i],
            NULL,
            building_sensor_thread,
            &thread_args[i]
        );

        if (status != 0)
        {
            fprintf(
                stderr,
                "Failed to create Building %d thread. Error: %d\n",
                i + 1,
                status
            );

            shutdown_requested = 1;
            exit_status = 1;
            break;
        }

        created_threads++;
    }

    for (int i = 0; i < created_threads; i++)
    {
        status = pthread_join(building_threads[i], NULL);

        if (status != 0)
        {
            fprintf(
                stderr,
                "Failed to join Building %d thread: %d\n",
                i + 1,
                status
            );
            all_created_threads_joined = 0;
            exit_status = 1;
            continue;
        }

        if (thread_args[i].status != 0)
        {
            fprintf(
                stderr,
                "Building %d sensor worker failed: %d\n",
                i + 1,
                thread_args[i].status
            );
            exit_status = 1;
        }
    }

    if (all_created_threads_joined)
    {
        status = sensor_module_shutdown();

        if (status != 0)
        {
            fprintf(stderr, "Sensor module shutdown failed: %d\n", status);
            exit_status = 1;
        }
    }
    else
    {
        fprintf(
            stderr,
            "Sensor resources left intact because a building thread may still be active.\n"
        );
    }

    return exit_status;
}
