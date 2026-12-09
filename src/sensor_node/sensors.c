
#define _QNX_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <errno.h>

#include <sys/siginfo.h>
#include <sys/neutrino.h>
#include <sys/netmgr.h>

#include "sensors.h"

static pthread_mutex_t print_mutex = PTHREAD_MUTEX_INITIALIZER;


/* Message pulse code for timer notifications */
#define SENSOR_TIMER_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)

/* Generate a pseudo-random number without sharing rand() state */
static unsigned int sensor_random(unsigned int *seed)
{
    *seed = (*seed * 1103515245U) + 12345U;
    return (*seed / 65536U) % 32768U;
}

void sensor_module_init(void)
{
    printf("Sensor module initialized.\n");
    printf("Buildings: %d\n", TOTAL_BUILDINGS);
    printf("Classrooms: %d\n", TOTAL_CLASSROOMS);
    printf("Sensor interval: %d ms\n", SENSOR_INTERVAL_MS);
}

/* Collect readings for one building */
void sensor_collect_building(
    int building_id,
    SensorReading readings[ROOMS_PER_BUILDING],
    unsigned int *seed)
{
    for (int room = 0; room < ROOMS_PER_BUILDING; room++)
    {
        readings[room].building_id = building_id;
        readings[room].room_id = room + 1;

        readings[room].occupancy =
            sensor_random(seed) % 31;

        readings[room].indoor_temperature =
            18.0f + (sensor_random(seed) % 121) / 10.0f;

        readings[room].outdoor_temperature =
            15.0f + (sensor_random(seed) % 231) / 10.0f;
    }
}

/* Collect readings for all 15 classrooms */
void sensor_collect_all(
    SensorReading readings[TOTAL_CLASSROOMS])
{
    unsigned int seed = (unsigned int)time(NULL);

    int index = 0;

    for (int building = 1;
         building <= TOTAL_BUILDINGS;
         building++)
    {
        SensorReading building_readings[ROOMS_PER_BUILDING];

        sensor_collect_building(
            building,
            building_readings,
            &seed
        );

        for (int room = 0; room < ROOMS_PER_BUILDING; room++)
        {
            readings[index++] = building_readings[room];
        }
    }
}

/* Display all readings */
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

/* One independent sensor thread per building */
void *building_sensor_thread(void *arg)
{
    BuildingThreadArgs *thread_args =
        (BuildingThreadArgs *)arg;

    int building_id = thread_args->building_id;

    printf("[Building %d] Sensor thread started.\n", building_id);

    /* Create a private message channel for this thread */
    int chid = ChannelCreate(0);

    if (chid == -1)
    {
        perror("ChannelCreate failed");
        return NULL;
    }

    /* Attach to the channel so the timer can send pulses */
    int coid = ConnectAttach(
        ND_LOCAL_NODE,
        0,
        chid,
        _NTO_SIDE_CHANNEL,
        0
    );

    if (coid == -1)
    {
        perror("ConnectAttach failed");
        ChannelDestroy(chid);
        return NULL;
    }

    /* Configure the timer notification */
    struct sigevent event;

    SIGEV_PULSE_INIT(
        &event,
        coid,
        SIGEV_PULSE_PRIO_INHERIT,
        SENSOR_TIMER_PULSE_CODE,
        building_id
    );

    timer_t timer_id;

    if (timer_create(CLOCK_MONOTONIC, &event, &timer_id) == -1)
    {
        perror("timer_create failed");
        ConnectDetach(coid);
        ChannelDestroy(chid);
        return NULL;
    }

    /* Configure periodic execution: 100 milliseconds */
    struct itimerspec timer_spec = {0};

    timer_spec.it_value.tv_sec = 0;
    timer_spec.it_value.tv_nsec = SENSOR_INTERVAL_MS * 1000000L;

    timer_spec.it_interval.tv_sec = 0;
    timer_spec.it_interval.tv_nsec = SENSOR_INTERVAL_MS * 1000000L;

    if (timer_settime(timer_id, 0, &timer_spec, NULL) == -1)
    {
        perror("timer_settime failed");
        timer_delete(timer_id);
        ConnectDetach(coid);
        ChannelDestroy(chid);
        return NULL;
    }

    unsigned int seed =
        (unsigned int)time(NULL) + (unsigned int)building_id * 1000U;

    SensorReading readings[ROOMS_PER_BUILDING];

    printf("[Building %d] Timer started: %d ms interval.\n",
           building_id, SENSOR_INTERVAL_MS);

    /* Wait for timer pulses and collect readings */
    while (1)
    {
        struct _pulse pulse;

        int received = MsgReceivePulse(
            chid,
            &pulse,
            sizeof(pulse),
            NULL
        );

        if (received == -1)
        {
            if (errno == EINTR)
                continue;

            perror("MsgReceivePulse failed");
            break;
        }

        if (pulse.code == SENSOR_TIMER_PULSE_CODE)
        {
            sensor_collect_building(
                building_id,
                readings,
                &seed
            );

            pthread_mutex_lock(&print_mutex);

            printf(
                "\n[Building %d] Sensor readings collected.\n",
                building_id
            );

            for (int room = 0; room < ROOMS_PER_BUILDING; room++)
            {
                printf(
                    "[Building %d] Room %d | Occupancy: %d | "
                    "Indoor: %.1f C | Outdoor: %.1f C\n",

                    building_id,
                    readings[room].room_id,
                    readings[room].occupancy,
                    readings[room].indoor_temperature,
                    readings[room].outdoor_temperature
                );
            }

            pthread_mutex_unlock(&print_mutex);
        }

    }

    /* Clean up resources if the receive loop exits */
    timer_delete(timer_id);
    ConnectDetach(coid);
    ChannelDestroy(chid);

    return NULL;
}