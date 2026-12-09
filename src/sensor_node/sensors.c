
#define _QNX_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <string.h>

#include <sys/siginfo.h>
#include <sys/neutrino.h>
#include <sys/netmgr.h>

#include "sensors.h"

static pthread_mutex_t print_mutex = PTHREAD_MUTEX_INITIALIZER;
#if SENSOR_SYNC_MODE != SENSOR_SYNC_RUN_A_NONE
static pthread_mutex_t sensor_data_mutex;
#endif
static int sensor_sync_ready;
static int sensor_sync_init_status = EAGAIN;
static int sensor_sync_cleanup_status;
static int sensor_module_init_status = EAGAIN;
static int sensor_module_initialized;

#define TEMPERATURE_HISTORY_SIZE 3
#define STUCK_SAMPLE_THRESHOLD 10U

typedef struct
{
    SensorReading entries[SENSOR_RING_BUFFER_CAPACITY];
    unsigned int write_position;
    unsigned int count;
} SensorDataBuffer;

typedef struct
{
    float indoor_samples[TEMPERATURE_HISTORY_SIZE];
    int indoor_sample_count;
    float outdoor_samples[TEMPERATURE_HISTORY_SIZE];
    int outdoor_sample_count;

    int indoor_has_last;
    float indoor_last;
    unsigned int indoor_unchanged_count;
    int indoor_stuck;

    int outdoor_has_last;
    float outdoor_last;
    unsigned int outdoor_unchanged_count;
    int outdoor_stuck;

    int occupancy_initialized;
    int confirmed_occupancy;
    int occupancy_candidate;
    unsigned int occupancy_candidate_count;
    int occupancy_has_last;
    int occupancy_last;
    unsigned int occupancy_unchanged_count;
    int occupancy_stuck;
} ClassroomFilterState;

static ClassroomFilterState classroom_filter_states[TOTAL_CLASSROOMS];
static SensorDataBuffer sensor_data_buffer;


/* Message pulse code for timer notifications */
#define SENSOR_TIMER_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)

static int initialize_sensor_data_sync(void)
{
    if (sensor_sync_cleanup_status != 0)
    {
        return sensor_sync_cleanup_status;
    }

    if (sensor_sync_ready)
    {
        return 0;
    }

#if SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_A_NONE
    sensor_sync_ready = 1;
    sensor_sync_init_status = 0;
    return 0;
#elif SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_B_MUTEX
    int status = pthread_mutex_init(&sensor_data_mutex, NULL);

    sensor_sync_init_status = status;

    if (status == 0)
    {
        sensor_sync_ready = 1;
    }

    return status;
#elif SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_C_PRIO_INHERIT
    pthread_mutexattr_t attributes;
    int status = pthread_mutexattr_init(&attributes);

    if (status != 0)
    {
        sensor_sync_init_status = status;
        return status;
    }

    status = pthread_mutexattr_setprotocol(
        &attributes,
        PTHREAD_PRIO_INHERIT
    );

    int mutex_initialized = 0;

    if (status == 0)
    {
        status = pthread_mutex_init(&sensor_data_mutex, &attributes);

        if (status == 0)
        {
            mutex_initialized = 1;
        }
    }

    int destroy_status = pthread_mutexattr_destroy(&attributes);

    if (destroy_status != 0)
    {
        fprintf(
            stderr,
            "Sensor mutex attribute cleanup failed: %d\n",
            destroy_status
        );

        if (status == 0 && mutex_initialized)
        {
            int cleanup_status = pthread_mutex_destroy(&sensor_data_mutex);

            if (cleanup_status != 0)
            {
                fprintf(
                    stderr,
                    "Sensor data mutex cleanup failed: %d\n",
                    cleanup_status
                );
                sensor_sync_cleanup_status = cleanup_status;
            }

            status = destroy_status;
        }
    }

    sensor_sync_init_status = status;

    if (status == 0)
    {
        sensor_sync_ready = 1;
    }

    return status;
#endif
}

static int destroy_sensor_data_sync(void)
{
    if (!sensor_sync_ready)
    {
        return 0;
    }

#if SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_A_NONE
    sensor_sync_ready = 0;
    sensor_sync_init_status = EAGAIN;
    return 0;
#else
    int status = pthread_mutex_destroy(&sensor_data_mutex);

    sensor_sync_ready = 0;

    if (status == 0)
    {
        sensor_sync_init_status = EAGAIN;
    }
    else
    {
        sensor_sync_cleanup_status = status;
    }

    return status;
#endif
}

static int sensor_data_lock(void)
{
    if (sensor_sync_cleanup_status != 0)
    {
        return sensor_sync_cleanup_status;
    }

    if (!sensor_sync_ready)
    {
        return sensor_sync_init_status;
    }

#if SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_A_NONE
    return 0;
#else
    return pthread_mutex_lock(&sensor_data_mutex);
#endif
}

static int sensor_data_unlock(void)
{
    if (sensor_sync_cleanup_status != 0)
    {
        return sensor_sync_cleanup_status;
    }

    if (!sensor_sync_ready)
    {
        return sensor_sync_init_status;
    }

#if SENSOR_SYNC_MODE == SENSOR_SYNC_RUN_A_NONE
    return 0;
#else
    return pthread_mutex_unlock(&sensor_data_mutex);
#endif
}

int sensor_data_buffer_init(void)
{
    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    memset(&sensor_data_buffer, 0, sizeof(sensor_data_buffer));

    return sensor_data_unlock();
}

int sensor_data_buffer_insert(const SensorReading *reading)
{
    if (reading == NULL)
    {
        return EINVAL;
    }

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    sensor_data_buffer.entries[sensor_data_buffer.write_position] = *reading;
    sensor_data_buffer.write_position =
        (sensor_data_buffer.write_position + 1U) %
        SENSOR_RING_BUFFER_CAPACITY;

    if (sensor_data_buffer.count < SENSOR_RING_BUFFER_CAPACITY)
    {
        sensor_data_buffer.count++;
    }

    return sensor_data_unlock();
}

int sensor_data_buffer_get_recent(
    unsigned int recent_index,
    SensorReading *reading)
{
    if (reading == NULL)
    {
        return EINVAL;
    }

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    if (sensor_data_buffer.count == 0U)
    {
        status = ENOENT;
    }
    else if (recent_index >= sensor_data_buffer.count)
    {
        status = ERANGE;
    }
    else
    {
        unsigned int newest_position =
            (sensor_data_buffer.write_position +
             SENSOR_RING_BUFFER_CAPACITY - 1U) %
            SENSOR_RING_BUFFER_CAPACITY;
        unsigned int position =
            (newest_position + SENSOR_RING_BUFFER_CAPACITY - recent_index) %
            SENSOR_RING_BUFFER_CAPACITY;

        *reading = sensor_data_buffer.entries[position];
        status = 0;
    }

    int unlock_status = sensor_data_unlock();

    return unlock_status != 0 ? unlock_status : status;
}

int sensor_data_buffer_get_count(unsigned int *count)
{
    if (count == NULL)
    {
        return EINVAL;
    }

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    *count = sensor_data_buffer.count;

    return sensor_data_unlock();
}

static void add_temperature_sample(
    float value,
    float samples[TEMPERATURE_HISTORY_SIZE],
    int *sample_count)
{
    if (*sample_count < TEMPERATURE_HISTORY_SIZE)
    {
        samples[*sample_count] = value;
        (*sample_count)++;
    }
    else
    {
        samples[0] = samples[1];
        samples[1] = samples[2];
        samples[2] = value;
    }
}

static float temperature_average(
    const float samples[TEMPERATURE_HISTORY_SIZE],
    int sample_count)
{
    float total = 0.0f;

    for (int i = 0; i < sample_count; i++)
    {
        total += samples[i];
    }

    return sample_count > 0 ? total / (float)sample_count : 0.0f;
}

static int update_float_stuck_state(
    float reading,
    int *has_last,
    float *last,
    unsigned int *unchanged_count,
    int *stuck)
{
    if (!*has_last || reading != *last)
    {
        *has_last = 1;
        *last = reading;
        *unchanged_count = 1U;
        *stuck = 0;
    }
    else if (*unchanged_count < STUCK_SAMPLE_THRESHOLD)
    {
        (*unchanged_count)++;
        *stuck = (*unchanged_count >= STUCK_SAMPLE_THRESHOLD);
    }

    return *stuck;
}

static int update_int_stuck_state(
    int reading,
    int *has_last,
    int *last,
    unsigned int *unchanged_count,
    int *stuck)
{
    if (!*has_last || reading != *last)
    {
        *has_last = 1;
        *last = reading;
        *unchanged_count = 1U;
        *stuck = 0;
    }
    else if (*unchanged_count < STUCK_SAMPLE_THRESHOLD)
    {
        (*unchanged_count)++;
        *stuck = (*unchanged_count >= STUCK_SAMPLE_THRESHOLD);
    }

    return *stuck;
}

static int update_occupancy_debounce(
    int reading,
    ClassroomFilterState *state)
{
    if (!state->occupancy_initialized)
    {
        state->occupancy_initialized = 1;
        state->confirmed_occupancy = reading;
        state->occupancy_candidate = reading;
        state->occupancy_candidate_count = 0U;
    }
    else if (reading == state->confirmed_occupancy)
    {
        state->occupancy_candidate = reading;
        state->occupancy_candidate_count = 0U;
    }
    else
    {
        if (reading != state->occupancy_candidate)
        {
            state->occupancy_candidate = reading;
            state->occupancy_candidate_count = 1U;
        }
        else
        {
            state->occupancy_candidate_count++;
        }

        if (state->occupancy_candidate_count >= 2U)
        {
            state->confirmed_occupancy = reading;
            state->occupancy_candidate_count = 0U;
        }
    }

    return state->confirmed_occupancy;
}

static int apply_classroom_filters(SensorReading *reading)
{
    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    int state_index =
        (reading->building_id - 1) * ROOMS_PER_BUILDING +
        (reading->room_id - 1);
    ClassroomFilterState *state = &classroom_filter_states[state_index];

    reading->indoor_temperature_valid =
        reading->indoor_temperature >= 10.0f &&
        reading->indoor_temperature <= 40.0f;
    reading->outdoor_temperature_valid =
        reading->outdoor_temperature >= -10.0f &&
        reading->outdoor_temperature <= 50.0f;

    if (reading->indoor_temperature_valid)
    {
        add_temperature_sample(
            reading->indoor_temperature,
            state->indoor_samples,
            &state->indoor_sample_count
        );
    }

    if (reading->outdoor_temperature_valid)
    {
        add_temperature_sample(
            reading->outdoor_temperature,
            state->outdoor_samples,
            &state->outdoor_sample_count
        );
    }

    reading->indoor_temperature_average = temperature_average(
        state->indoor_samples,
        state->indoor_sample_count
    );
    reading->outdoor_temperature_average = temperature_average(
        state->outdoor_samples,
        state->outdoor_sample_count
    );

    if (reading->indoor_temperature_valid)
    {
        reading->indoor_temperature_stuck = update_float_stuck_state(
            reading->indoor_temperature,
            &state->indoor_has_last,
            &state->indoor_last,
            &state->indoor_unchanged_count,
            &state->indoor_stuck
        );
    }
    else
    {
        reading->indoor_temperature_stuck = state->indoor_stuck;
    }

    if (reading->outdoor_temperature_valid)
    {
        reading->outdoor_temperature_stuck = update_float_stuck_state(
            reading->outdoor_temperature,
            &state->outdoor_has_last,
            &state->outdoor_last,
            &state->outdoor_unchanged_count,
            &state->outdoor_stuck
        );
    }
    else
    {
        reading->outdoor_temperature_stuck = state->outdoor_stuck;
    }
    reading->confirmed_occupancy = update_occupancy_debounce(
        reading->occupancy,
        state
    );
    reading->occupancy_stuck = update_int_stuck_state(
        reading->occupancy,
        &state->occupancy_has_last,
        &state->occupancy_last,
        &state->occupancy_unchanged_count,
        &state->occupancy_stuck
    );

    return sensor_data_unlock();
}

/* Generate a pseudo-random number without sharing rand() state */
static unsigned int sensor_random(unsigned int *seed)
{
    *seed = (*seed * 1103515245U) + 12345U;
    return (*seed / 65536U) % 32768U;
}

void sensor_module_init(void)
{
    if (sensor_module_initialized)
    {
        return;
    }

    int status = initialize_sensor_data_sync();

    if (status != 0)
    {
        sensor_module_init_status = status;
        fprintf(stderr, "Sensor data synchronization init failed: %d\n", status);
        return;
    }

    memset(classroom_filter_states, 0, sizeof(classroom_filter_states));

    status = sensor_data_buffer_init();

    if (status != 0)
    {
        fprintf(
            stderr,
            "Sensor data buffer initialization failed: %d\n",
            status
        );
        sensor_module_init_status = status;

        int cleanup_status = destroy_sensor_data_sync();

        if (cleanup_status != 0)
        {
            fprintf(
                stderr,
                "Sensor data mutex cleanup failed: %d\n",
                cleanup_status
            );
        }

        return;
    }

    sensor_module_init_status = 0;
    sensor_module_initialized = 1;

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

        readings[room].confirmed_occupancy = readings[room].occupancy;
        readings[room].indoor_temperature_average = 0.0f;
        readings[room].outdoor_temperature_average = 0.0f;
        readings[room].indoor_temperature_valid =
            readings[room].indoor_temperature >= 10.0f &&
            readings[room].indoor_temperature <= 40.0f;
        readings[room].outdoor_temperature_valid =
            readings[room].outdoor_temperature >= -10.0f &&
            readings[room].outdoor_temperature <= 50.0f;
        readings[room].indoor_temperature_stuck = 0;
        readings[room].outdoor_temperature_stuck = 0;
        readings[room].occupancy_stuck = 0;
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

    if (sensor_module_init_status != 0)
    {
        fprintf(
            stderr,
            "[Building %d] Sensor module initialization failed: %d\n",
            building_id,
            sensor_module_init_status
        );
        return NULL;
    }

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
            int filter_status[ROOMS_PER_BUILDING];
            int buffer_status[ROOMS_PER_BUILDING];

            sensor_collect_building(
                building_id,
                readings,
                &seed
            );

            for (int room = 0; room < ROOMS_PER_BUILDING; room++)
            {
                filter_status[room] =
                    apply_classroom_filters(&readings[room]);
                buffer_status[room] = filter_status[room] == 0
                    ? sensor_data_buffer_insert(&readings[room])
                    : 0;
            }

            int print_lock_status = pthread_mutex_lock(&print_mutex);

            if (print_lock_status != 0)
            {
                fprintf(
                    stderr,
                    "[Building %d] Print mutex lock failed: %d\n",
                    building_id,
                    print_lock_status
                );
                continue;
            }

            printf(
                "\n[Building %d] Sensor readings collected.\n",
                building_id
            );

            for (int room = 0; room < ROOMS_PER_BUILDING; room++)
            {
                if (filter_status[room] != 0)
                {
                    fprintf(
                        stderr,
                        "[Building %d] Room %d: sensor filter update failed: %d\n",
                        building_id,
                        readings[room].room_id,
                        filter_status[room]
                    );
                }

                if (buffer_status[room] != 0)
                {
                    fprintf(
                        stderr,
                        "[Building %d] Room %d: sensor buffer insert failed: %d\n",
                        building_id,
                        readings[room].room_id,
                        buffer_status[room]
                    );
                }

                printf(
                    "[Building %d] Room %d | Occupancy: %d "
                    "(confirmed: %d, stuck: %s) | "
                    "Indoor: %.1f C (avg: %.1f C, valid: %s, stuck: %s) | "
                    "Outdoor: %.1f C (avg: %.1f C, valid: %s, stuck: %s)\n",

                    building_id,
                    readings[room].room_id,
                    readings[room].occupancy,
                    readings[room].confirmed_occupancy,
                    readings[room].occupancy_stuck ? "yes" : "no",
                    readings[room].indoor_temperature,
                    readings[room].indoor_temperature_average,
                    readings[room].indoor_temperature_valid ? "yes" : "no",
                    readings[room].indoor_temperature_stuck ? "yes" : "no",
                    readings[room].outdoor_temperature,
                    readings[room].outdoor_temperature_average,
                    readings[room].outdoor_temperature_valid ? "yes" : "no",
                    readings[room].outdoor_temperature_stuck ? "yes" : "no"
                );
            }

            int print_unlock_status = pthread_mutex_unlock(&print_mutex);

            if (print_unlock_status != 0)
            {
                fprintf(
                    stderr,
                    "[Building %d] Print mutex unlock failed: %d\n",
                    building_id,
                    print_unlock_status
                );
                break;
            }
        }

    }

    /* Clean up resources if the receive loop exits */
    timer_delete(timer_id);
    ConnectDetach(coid);
    ChannelDestroy(chid);

    return NULL;
}