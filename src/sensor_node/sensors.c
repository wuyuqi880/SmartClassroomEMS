
#define _QNX_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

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
static int anomaly_channel_id = -1;
static int anomaly_connection_id = -1;
static pthread_t anomaly_monitor_thread;
static int anomaly_monitor_started;
static int anomaly_monitor_status;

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
    uint64_t interval_sample_count;
    uint64_t minimum_interval_ns;
    uint64_t maximum_interval_ns;
    long double average_interval_ns;
    uint64_t maximum_absolute_jitter_ns;
    uint64_t previous_release_ns;
    int has_previous_release;
} SensorTimingStats;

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
    int indoor_invalid_active;

    int outdoor_has_last;
    float outdoor_last;
    unsigned int outdoor_unchanged_count;
    int outdoor_stuck;
    int outdoor_invalid_active;

    int occupancy_initialized;
    int occupancy_invalid_active;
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
static SensorReading latest_readings[TOTAL_CLASSROOMS];
static unsigned char latest_reading_valid[TOTAL_CLASSROOMS];
static atomic_uint room_sequence_begin[TOTAL_CLASSROOMS];
static atomic_uint room_sequence_end[TOTAL_CLASSROOMS];


/* Message pulse code for timer notifications */
#define SENSOR_TIMER_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)
#define SENSOR_ANOMALY_INVALID_INDOOR_PULSE_CODE (_PULSE_CODE_MINAVAIL + 2)
#define SENSOR_ANOMALY_INVALID_OUTDOOR_PULSE_CODE (_PULSE_CODE_MINAVAIL + 3)
#define SENSOR_ANOMALY_STUCK_INDOOR_PULSE_CODE (_PULSE_CODE_MINAVAIL + 4)
#define SENSOR_ANOMALY_STUCK_OUTDOOR_PULSE_CODE (_PULSE_CODE_MINAVAIL + 5)
#define SENSOR_ANOMALY_STUCK_OCCUPANCY_PULSE_CODE (_PULSE_CODE_MINAVAIL + 6)
#define SENSOR_ANOMALY_INVALID_OCCUPANCY_PULSE_CODE (_PULSE_CODE_MINAVAIL + 7)
#define SENSOR_ANOMALY_STOP_PULSE_CODE (_PULSE_CODE_MINAVAIL + 8)

/* Encode building in bits 8-15 and room in bits 0-7 of the pulse value. */
#define SENSOR_ANOMALY_PAYLOAD_ROOM_SHIFT 8U
#define SENSOR_ANOMALY_PAYLOAD_FIELD_MASK 0xFFU

typedef struct
{
    unsigned int flag;
    int pulse_code;
    const char *description;
} SensorAnomalyPulse;

static const SensorAnomalyPulse sensor_anomaly_pulses[] = {
    {
        SENSOR_ANOMALY_INVALID_INDOOR_FLAG,
        SENSOR_ANOMALY_INVALID_INDOOR_PULSE_CODE,
        "Invalid indoor temperature"
    },
    {
        SENSOR_ANOMALY_INVALID_OUTDOOR_FLAG,
        SENSOR_ANOMALY_INVALID_OUTDOOR_PULSE_CODE,
        "Invalid outdoor temperature"
    },
    {
        SENSOR_ANOMALY_STUCK_INDOOR_FLAG,
        SENSOR_ANOMALY_STUCK_INDOOR_PULSE_CODE,
        "Stuck indoor temperature sensor"
    },
    {
        SENSOR_ANOMALY_STUCK_OUTDOOR_FLAG,
        SENSOR_ANOMALY_STUCK_OUTDOOR_PULSE_CODE,
        "Stuck outdoor temperature sensor"
    },
    {
        SENSOR_ANOMALY_STUCK_OCCUPANCY_FLAG,
        SENSOR_ANOMALY_STUCK_OCCUPANCY_PULSE_CODE,
        "Stuck occupancy sensor"
    },
    {
        SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG,
        SENSOR_ANOMALY_INVALID_OCCUPANCY_PULSE_CODE,
        "Invalid occupancy reading"
    }
};

static void report_sensor_error(const char *operation, int error_status)
{
    int lock_status = pthread_mutex_lock(&print_mutex);

    if (lock_status != 0)
    {
        fprintf(
            stderr,
            "%s failed: %d (print mutex lock failed: %d)\n",
            operation,
            error_status,
            lock_status
        );
        return;
    }

    fprintf(stderr, "%s failed: %d\n", operation, error_status);

    int unlock_status = pthread_mutex_unlock(&print_mutex);

    if (unlock_status != 0)
    {
        fprintf(stderr, "Print mutex unlock failed while reporting an error: %d\n",
                unlock_status);
    }
}

static void record_building_worker_error(
    BuildingThreadArgs *thread_args,
    int error_status)
{
    if (thread_args != NULL && error_status != 0 && thread_args->status == 0)
    {
        thread_args->status = error_status;
        if (thread_args->shutdown_requested != NULL)
        {
            atomic_store_explicit(
                thread_args->shutdown_requested,
                true,
                memory_order_relaxed
            );
        }
    }
}

static void print_sensor_anomaly(
    const char *description,
    int building_id,
    int room_id)
{
    int lock_status = pthread_mutex_lock(&print_mutex);

    if (lock_status != 0)
    {
        fprintf(
            stderr,
            "Print mutex lock failed: %d; [Anomaly] %s | Building %d | Room %d\n",
            lock_status,
            description,
            building_id,
            room_id
        );
        return;
    }

    printf(
        "[Anomaly] %s | Building %d | Room %d\n",
        description,
        building_id,
        room_id
    );

    int unlock_status = pthread_mutex_unlock(&print_mutex);

    if (unlock_status != 0)
    {
        fprintf(stderr, "Print mutex unlock failed after anomaly output: %d\n",
                unlock_status);
    }
}

static void print_building_lifecycle(int building_id, const char *message)
{
    int lock_status = pthread_mutex_lock(&print_mutex);

    if (lock_status != 0)
    {
        fprintf(
            stderr,
            "[Building %d] Print mutex lock failed: %d; %s\n",
            building_id,
            lock_status,
            message
        );
        return;
    }

    printf("[Building %d] %s\n", building_id, message);

    int unlock_status = pthread_mutex_unlock(&print_mutex);

    if (unlock_status != 0)
    {
        fprintf(
            stderr,
            "[Building %d] Print mutex unlock failed: %d\n",
            building_id,
            unlock_status
        );
    }
}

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
    memset(latest_readings, 0, sizeof(latest_readings));
    memset(latest_reading_valid, 0, sizeof(latest_reading_valid));
    for (size_t i = 0; i < TOTAL_CLASSROOMS; ++i)
    {
        atomic_store_explicit(&room_sequence_begin[i], 0U, memory_order_relaxed);
        atomic_store_explicit(&room_sequence_end[i], 0U, memory_order_relaxed);
    }

    return sensor_data_unlock();
}

int sensor_data_buffer_insert(const SensorReading *reading)
{
    if (reading == NULL)
    {
        return EINVAL;
    }

    if (reading->building_id < 1 || reading->building_id > TOTAL_BUILDINGS ||
        reading->room_id < 1 || reading->room_id > ROOMS_PER_BUILDING)
    {
        return EINVAL;
    }

    if (reading->occupancy_valid &&
        (reading->occupancy < 0 || reading->occupancy > SENSOR_MAX_OCCUPANCY))
    {
        return EINVAL;
    }

    const size_t classroom_index =
        (size_t)(reading->building_id - 1) * ROOMS_PER_BUILDING +
        (size_t)(reading->room_id - 1);

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    SensorReading stored = *reading;
    const int complete_reading = reading->occupancy_valid == 1 &&
        reading->indoor_temperature_valid == 1 &&
        reading->outdoor_temperature_valid == 1 &&
        reading->indoor_temperature_stuck == 0 &&
        reading->outdoor_temperature_stuck == 0 &&
        reading->occupancy_stuck == 0 &&
        reading->occupancy >= 0 && reading->occupancy <= SENSOR_MAX_OCCUPANCY &&
        reading->confirmed_occupancy >= 0 &&
        reading->confirmed_occupancy <= SENSOR_MAX_OCCUPANCY &&
        /* Ordered range comparisons reject NaN and both infinities. */
        reading->indoor_temperature >= 10.0f && reading->indoor_temperature <= 40.0f &&
        reading->outdoor_temperature >= -10.0f && reading->outdoor_temperature <= 50.0f;
    if (complete_reading)
    {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
        {
            status = errno;
            (void)sensor_data_unlock();
            return status;
        }
        if (now.tv_sec < 0 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000L ||
            (uint64_t)now.tv_sec >
                (UINT64_MAX - (uint64_t)now.tv_nsec) / UINT64_C(1000000000))
        {
            (void)sensor_data_unlock();
            return EOVERFLOW;
        }
        stored.timestamp_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000) +
            (uint64_t)now.tv_nsec;
    }

    uint32_t prior = atomic_load_explicit(
        &room_sequence_begin[classroom_index], memory_order_relaxed);
    if ((prior & 1U) != 0U)
    {
        ++prior;
    }
    const uint32_t writing = prior + 1U;
    const uint32_t complete = prior + 2U;
    atomic_store_explicit(
        &room_sequence_begin[classroom_index], writing, memory_order_release);

    stored.room_seq_begin = writing;
    stored.room_seq_end = prior;
    if (complete_reading)
    {
        stored.room_seq_begin = complete;
        stored.room_seq_end = complete;
        latest_readings[classroom_index] = stored;
    }
    else
    {
        SensorReading stale = latest_readings[classroom_index];
        stale.building_id = reading->building_id;
        stale.room_id = reading->room_id;
        stale.occupancy_valid = reading->occupancy_valid;
        stale.indoor_temperature_valid = reading->indoor_temperature_valid;
        stale.outdoor_temperature_valid = reading->outdoor_temperature_valid;
        stale.indoor_temperature_stuck = reading->indoor_temperature_stuck;
        stale.outdoor_temperature_stuck = reading->outdoor_temperature_stuck;
        stale.occupancy_stuck = reading->occupancy_stuck;
        stale.room_seq_begin = complete;
        stale.room_seq_end = complete;
        latest_readings[classroom_index] = stale;
    }
    stored.room_seq_begin = complete;
    stored.room_seq_end = complete;
    sensor_data_buffer.entries[sensor_data_buffer.write_position] = stored;
    latest_reading_valid[classroom_index] = 1U;
    atomic_store_explicit(
        &room_sequence_end[classroom_index], complete, memory_order_release);
    atomic_store_explicit(
        &room_sequence_begin[classroom_index], complete, memory_order_release);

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

int sensor_data_buffer_get_latest_snapshot(
    SensorReading readings[TOTAL_CLASSROOMS])
{
    if (readings == NULL)
    {
        return EINVAL;
    }

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    for (size_t i = 0; i < TOTAL_CLASSROOMS; i++)
    {
        if (!latest_reading_valid[i])
        {
            status = EAGAIN;
            break;
        }
    }

    if (status == 0)
    {
        uint32_t begin_sequences[TOTAL_CLASSROOMS];
        for (size_t i = 0; i < TOTAL_CLASSROOMS; ++i)
        {
            begin_sequences[i] = atomic_load_explicit(
                &room_sequence_begin[i], memory_order_acquire);
        }
        memcpy(readings, latest_readings, sizeof(latest_readings));
        for (size_t i = 0; i < TOTAL_CLASSROOMS; ++i)
        {
            readings[i].room_seq_begin = begin_sequences[i];
            readings[i].room_seq_end = atomic_load_explicit(
                &room_sequence_end[i], memory_order_acquire);
        }
    }

    int unlock_status = sensor_data_unlock();
    return unlock_status != 0 ? unlock_status : status;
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

int sensor_process_reading(
    SensorReading *reading,
    unsigned int *anomaly_flags)
{
    if (reading == NULL || anomaly_flags == NULL)
    {
        return EINVAL;
    }

    *anomaly_flags = 0U;

    if (reading->building_id < 1 || reading->building_id > TOTAL_BUILDINGS ||
        reading->room_id < 1 || reading->room_id > ROOMS_PER_BUILDING)
    {
        return EINVAL;
    }

    int status = sensor_data_lock();

    if (status != 0)
    {
        return status;
    }

    const size_t state_index =
        (size_t)(reading->building_id - 1) * ROOMS_PER_BUILDING +
        (size_t)(reading->room_id - 1);
    ClassroomFilterState *state = &classroom_filter_states[state_index];

    reading->indoor_temperature_valid =
        reading->indoor_temperature >= 10.0f &&
        reading->indoor_temperature <= 40.0f;
    reading->outdoor_temperature_valid =
        reading->outdoor_temperature >= -10.0f &&
        reading->outdoor_temperature <= 50.0f;

    int was_indoor_stuck = state->indoor_stuck;

    if (reading->indoor_temperature_valid)
    {
        state->indoor_invalid_active = 0;
    }
    else
    {
        if (!state->indoor_invalid_active)
        {
            *anomaly_flags |= SENSOR_ANOMALY_INVALID_INDOOR_FLAG;
        }

        state->indoor_invalid_active = 1;
        if (!state->indoor_stuck)
        {
            state->indoor_has_last = 0;
            state->indoor_unchanged_count = 0U;
        }
    }

    if (reading->indoor_temperature_valid)
    {
        add_temperature_sample(
            reading->indoor_temperature,
            state->indoor_samples,
            &state->indoor_sample_count
        );
    }

    int was_outdoor_stuck = state->outdoor_stuck;

    if (reading->outdoor_temperature_valid)
    {
        state->outdoor_invalid_active = 0;
    }
    else
    {
        if (!state->outdoor_invalid_active)
        {
            *anomaly_flags |= SENSOR_ANOMALY_INVALID_OUTDOOR_FLAG;
        }

        state->outdoor_invalid_active = 1;
        if (!state->outdoor_stuck)
        {
            state->outdoor_has_last = 0;
            state->outdoor_unchanged_count = 0U;
        }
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

        if (!was_indoor_stuck && state->indoor_stuck)
        {
            *anomaly_flags |= SENSOR_ANOMALY_STUCK_INDOOR_FLAG;
        }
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

        if (!was_outdoor_stuck && state->outdoor_stuck)
        {
            *anomaly_flags |= SENSOR_ANOMALY_STUCK_OUTDOOR_FLAG;
        }
    }
    else
    {
        reading->outdoor_temperature_stuck = state->outdoor_stuck;
    }
    if (reading->occupancy < 0 || reading->occupancy > SENSOR_MAX_OCCUPANCY)
    {
        reading->occupancy_valid = 0;
        if (!state->occupancy_invalid_active)
        {
            *anomaly_flags |= SENSOR_ANOMALY_INVALID_OCCUPANCY_FLAG;
        }
        state->occupancy_invalid_active = 1;
        state->occupancy_candidate_count = 0U;
        if (!state->occupancy_stuck)
        {
            state->occupancy_has_last = 0;
            state->occupancy_unchanged_count = 0U;
        }
        reading->confirmed_occupancy = state->occupancy_initialized
            ? state->confirmed_occupancy
            : 0;
        reading->occupancy_stuck = state->occupancy_stuck;
    }
    else
    {
        reading->occupancy_valid = 1;
        state->occupancy_invalid_active = 0;
        reading->confirmed_occupancy = update_occupancy_debounce(
            reading->occupancy,
            state
        );
        int was_occupancy_stuck = state->occupancy_stuck;
        reading->occupancy_stuck = update_int_stuck_state(
            reading->occupancy,
            &state->occupancy_has_last,
            &state->occupancy_last,
            &state->occupancy_unchanged_count,
            &state->occupancy_stuck
        );

        if (!was_occupancy_stuck && reading->occupancy_stuck)
        {
            *anomaly_flags |= SENSOR_ANOMALY_STUCK_OCCUPANCY_FLAG;
        }
    }

    return sensor_data_unlock();
}

/* Generate a pseudo-random number without sharing rand() state */
static unsigned int sensor_random(unsigned int *seed)
{
    *seed = (*seed * 1103515245U) + 12345U;
    return (*seed / 65536U) % 32768U;
}

static int encode_anomaly_payload(
    int building_id,
    int room_id,
    int *payload)
{
    if (payload == NULL ||
        building_id < 1 || building_id > TOTAL_BUILDINGS ||
        room_id < 1 || room_id > ROOMS_PER_BUILDING)
    {
        return EINVAL;
    }

    uint32_t encoded =
        ((uint32_t)building_id << SENSOR_ANOMALY_PAYLOAD_ROOM_SHIFT) |
        (uint32_t)room_id;

    *payload = (int)encoded;
    return 0;
}

static int decode_anomaly_payload(
    int payload,
    int *building_id,
    int *room_id)
{
    if (payload < 0 || building_id == NULL || room_id == NULL)
    {
        return EINVAL;
    }

    uint32_t encoded = (uint32_t)payload;
    unsigned int decoded_building =
        (encoded >> SENSOR_ANOMALY_PAYLOAD_ROOM_SHIFT) &
        SENSOR_ANOMALY_PAYLOAD_FIELD_MASK;
    unsigned int decoded_room =
        encoded & SENSOR_ANOMALY_PAYLOAD_FIELD_MASK;

    if (decoded_building < 1U || decoded_building > TOTAL_BUILDINGS ||
        decoded_room < 1U || decoded_room > ROOMS_PER_BUILDING)
    {
        return EINVAL;
    }

    *building_id = (int)decoded_building;
    *room_id = (int)decoded_room;
    return 0;
}

static void send_anomaly_pulses(
    const SensorReading *reading,
    unsigned int anomaly_flags)
{
    if (anomaly_flags == 0U)
    {
        return;
    }

    int payload;
    int status = encode_anomaly_payload(
        reading->building_id,
        reading->room_id,
        &payload
    );

    if (status != 0)
    {
        report_sensor_error("Anomaly pulse payload encoding", status);
        return;
    }

    if (anomaly_connection_id == -1)
    {
        report_sensor_error("Anomaly pulse connection is unavailable", EBADF);
        return;
    }

    const size_t anomaly_count =
        sizeof(sensor_anomaly_pulses) / sizeof(sensor_anomaly_pulses[0]);

    for (size_t i = 0; i < anomaly_count; i++)
    {
        if ((anomaly_flags & sensor_anomaly_pulses[i].flag) == 0U)
        {
            continue;
        }

        if (MsgSendPulse(
                anomaly_connection_id,
                0,
                sensor_anomaly_pulses[i].pulse_code,
                payload
            ) == -1)
        {
            int error_status = errno;
            char operation[128];

            snprintf(
                operation,
                sizeof(operation),
                "MsgSendPulse (%s, building %d, room %d)",
                sensor_anomaly_pulses[i].description,
                reading->building_id,
                reading->room_id
            );
            report_sensor_error(operation, error_status);
        }
    }
}

static void *anomaly_monitor_main(void *arg)
{
    (void)arg;

    while (1)
    {
        struct _pulse pulse;
        int received = MsgReceivePulse(
            anomaly_channel_id,
            &pulse,
            sizeof(pulse),
            NULL
        );

        if (received == -1)
        {
            int error_status = errno;

            if (error_status == EINTR)
            {
                continue;
            }

            anomaly_monitor_status = error_status;
            report_sensor_error(
                "Anomaly monitor MsgReceivePulse",
                error_status
            );
            break;
        }

        if (pulse.code == SENSOR_ANOMALY_STOP_PULSE_CODE)
        {
            break;
        }

        const SensorAnomalyPulse *anomaly = NULL;

        const size_t anomaly_count =
            sizeof(sensor_anomaly_pulses) / sizeof(sensor_anomaly_pulses[0]);

        for (size_t i = 0; i < anomaly_count; i++)
        {
            if (pulse.code == sensor_anomaly_pulses[i].pulse_code)
            {
                anomaly = &sensor_anomaly_pulses[i];
                break;
            }
        }

        if (anomaly == NULL)
        {
            report_sensor_error("Unknown anomaly pulse code", pulse.code);
            continue;
        }

        int building_id;
        int room_id;
        int status = decode_anomaly_payload(
            pulse.value.sival_int,
            &building_id,
            &room_id
        );

        if (status != 0)
        {
            report_sensor_error("Invalid anomaly pulse payload", status);
            continue;
        }

        print_sensor_anomaly(anomaly->description, building_id, room_id);
    }

    return NULL;
}

static int cleanup_anomaly_resources(void)
{
    int first_error = 0;

    if (anomaly_connection_id != -1)
    {
        if (ConnectDetach(anomaly_connection_id) == -1)
        {
            int error_status = errno;
            report_sensor_error("ConnectDetach anomaly monitor", error_status);
            first_error = error_status;
        }
        else
        {
            anomaly_connection_id = -1;
        }
    }

    if (anomaly_channel_id != -1)
    {
        if (ChannelDestroy(anomaly_channel_id) == -1)
        {
            int error_status = errno;
            report_sensor_error("ChannelDestroy anomaly monitor", error_status);

            if (first_error == 0)
            {
                first_error = error_status;
            }
        }
        else
        {
            anomaly_channel_id = -1;

            /* Destroying the channel also closes any connection left attached. */
            anomaly_connection_id = -1;
        }
    }

    return first_error;
}

static int start_anomaly_monitor(void)
{
    if (anomaly_monitor_started)
    {
        return 0;
    }

    if (anomaly_channel_id != -1 || anomaly_connection_id != -1)
    {
        return EBUSY;
    }

    anomaly_channel_id = ChannelCreate(0);

    if (anomaly_channel_id == -1)
    {
        int error_status = errno;
        report_sensor_error("ChannelCreate anomaly monitor", error_status);
        return error_status;
    }

    anomaly_connection_id = ConnectAttach(
        ND_LOCAL_NODE,
        0,
        anomaly_channel_id,
        _NTO_SIDE_CHANNEL,
        0
    );

    if (anomaly_connection_id == -1)
    {
        int error_status = errno;
        report_sensor_error("ConnectAttach anomaly monitor", error_status);
        return error_status;
    }

    anomaly_monitor_status = 0;

    int status = pthread_create(
        &anomaly_monitor_thread,
        NULL,
        anomaly_monitor_main,
        NULL
    );

    if (status != 0)
    {
        report_sensor_error("pthread_create anomaly monitor", status);
        return status;
    }

    anomaly_monitor_started = 1;
    return 0;
}

static int stop_anomaly_monitor(void)
{
    int first_error = 0;

    if (anomaly_monitor_started)
    {
        int send_status = anomaly_connection_id == -1
            ? -1
            : MsgSendPulse(
                anomaly_connection_id,
                0,
                SENSOR_ANOMALY_STOP_PULSE_CODE,
                0
            );

        if (send_status == -1)
        {
            int error_status =
                anomaly_connection_id == -1 ? EBADF : errno;
            report_sensor_error("MsgSendPulse anomaly monitor stop", error_status);
            first_error = error_status;

            if (anomaly_connection_id != -1)
            {
                if (ConnectDetach(anomaly_connection_id) == -1)
                {
                    error_status = errno;
                    report_sensor_error(
                        "ConnectDetach anomaly monitor during shutdown",
                        error_status
                    );
                }
                else
                {
                    anomaly_connection_id = -1;
                }
            }

            if (anomaly_channel_id != -1)
            {
                if (ChannelDestroy(anomaly_channel_id) == -1)
                {
                    error_status = errno;
                    report_sensor_error(
                        "ChannelDestroy anomaly monitor during shutdown",
                        error_status
                    );
                    return first_error;
                }

                anomaly_channel_id = -1;
                anomaly_connection_id = -1;
            }
        }

        int join_status = pthread_join(anomaly_monitor_thread, NULL);

        if (join_status != 0)
        {
            report_sensor_error("pthread_join anomaly monitor", join_status);
            return first_error != 0 ? first_error : join_status;
        }

        anomaly_monitor_started = 0;

        if (anomaly_monitor_status != 0 && first_error == 0)
        {
            first_error = anomaly_monitor_status;
        }
    }

    int cleanup_status = cleanup_anomaly_resources();

    if (cleanup_status != 0 && first_error == 0)
    {
        first_error = cleanup_status;
    }

    return first_error;
}

int sensor_module_init(void)
{
    if (sensor_module_initialized)
    {
        return 0;
    }

    if (anomaly_monitor_started)
    {
        return EBUSY;
    }

    int status = initialize_sensor_data_sync();

    if (status != 0)
    {
        sensor_module_init_status = status;
        report_sensor_error("Sensor data synchronization init", status);
        return status;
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

        return status;
    }

    status = start_anomaly_monitor();

    if (status != 0)
    {
        sensor_module_init_status = status;

        int notification_cleanup_status = stop_anomaly_monitor();

        if (notification_cleanup_status != 0)
        {
            report_sensor_error(
                "Anomaly notification cleanup",
                notification_cleanup_status
            );
        }

        if (anomaly_monitor_started)
        {
            /* Keep the shared mutex alive while the monitor may still use it. */
            return status;
        }

        int synchronization_cleanup_status = destroy_sensor_data_sync();

        if (synchronization_cleanup_status != 0)
        {
            report_sensor_error(
                "Sensor data mutex cleanup",
                synchronization_cleanup_status
            );
        }

        return status;
    }

    sensor_module_init_status = 0;
    sensor_module_initialized = 1;

    printf("Sensor module initialized.\n");
    printf("Buildings: %d\n", TOTAL_BUILDINGS);
    printf("Classrooms: %d\n", TOTAL_CLASSROOMS);
    printf("Sensor interval: %d ms\n", SENSOR_INTERVAL_MS);

    return 0;
}

int sensor_module_shutdown(void)
{
    int status = stop_anomaly_monitor();

    if (anomaly_monitor_started)
    {
        /* A failed join means the monitor may still access shared state. */
        return status != 0 ? status : EBUSY;
    }

    int sync_status = destroy_sensor_data_sync();

    if (sync_status != 0)
    {
        report_sensor_error("Sensor data mutex shutdown", sync_status);
        if (status == 0)
        {
            status = sync_status;
        }
    }

    if (status == 0)
    {
        sensor_module_initialized = 0;
        sensor_module_init_status = EAGAIN;
    }

    return status;
}

/* Collect readings for one building */
void sensor_collect_building(
    int building_id,
    SensorReading readings[ROOMS_PER_BUILDING],
    unsigned int *seed)
{
    if (building_id < 1 || building_id > TOTAL_BUILDINGS ||
        readings == NULL || seed == NULL)
    {
        return;
    }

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
        readings[room].occupancy_valid = 1;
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
    if (readings == NULL)
    {
        return;
    }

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
    if (readings == NULL)
    {
        return;
    }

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

static int timespec_to_nanoseconds(
    const struct timespec *timestamp,
    uint64_t *nanoseconds)
{
    if (timestamp == NULL || nanoseconds == NULL ||
        timestamp->tv_sec < 0 ||
        timestamp->tv_nsec < 0 ||
        timestamp->tv_nsec >= 1000000000L)
    {
        return EINVAL;
    }

    uint64_t seconds = (uint64_t)timestamp->tv_sec;
    uint64_t subsecond_ns = (uint64_t)timestamp->tv_nsec;

    if (seconds >
        (UINT64_MAX - subsecond_ns) / UINT64_C(1000000000))
    {
        return EOVERFLOW;
    }

    *nanoseconds =
        seconds * UINT64_C(1000000000) + subsecond_ns;
    return 0;
}

static int update_sensor_timing_stats(
    SensorTimingStats *stats,
    uint64_t release_timestamp_ns)
{
    if (stats == NULL)
    {
        return EINVAL;
    }

    if (!stats->has_previous_release)
    {
        stats->previous_release_ns = release_timestamp_ns;
        stats->has_previous_release = 1;
        return 0;
    }

    if (release_timestamp_ns < stats->previous_release_ns)
    {
        stats->has_previous_release = 0;
        return EINVAL;
    }

    uint64_t interval_ns =
        release_timestamp_ns - stats->previous_release_ns;
    stats->previous_release_ns = release_timestamp_ns;

    if (stats->interval_sample_count == UINT64_MAX)
    {
        return EOVERFLOW;
    }

    uint64_t next_sample_count = stats->interval_sample_count + 1U;
    uint64_t expected_interval_ns =
        (uint64_t)SENSOR_INTERVAL_MS * UINT64_C(1000000);
    uint64_t absolute_jitter_ns =
        interval_ns >= expected_interval_ns
            ? interval_ns - expected_interval_ns
            : expected_interval_ns - interval_ns;

    if (stats->interval_sample_count == 0U ||
        interval_ns < stats->minimum_interval_ns)
    {
        stats->minimum_interval_ns = interval_ns;
    }

    if (stats->interval_sample_count == 0U ||
        interval_ns > stats->maximum_interval_ns)
    {
        stats->maximum_interval_ns = interval_ns;
    }

    stats->average_interval_ns +=
        ((long double)interval_ns - stats->average_interval_ns) /
        (long double)next_sample_count;
    stats->interval_sample_count = next_sample_count;

    if (absolute_jitter_ns > stats->maximum_absolute_jitter_ns)
    {
        stats->maximum_absolute_jitter_ns = absolute_jitter_ns;
    }

    return 0;
}

static void record_timer_release(SensorTimingStats *stats)
{
    struct timespec observed_at;

    if (clock_gettime(CLOCK_MONOTONIC, &observed_at) == -1)
    {
        int error_status = errno;
        stats->has_previous_release = 0;
        report_sensor_error("clock_gettime timer release", error_status);
        return;
    }

    uint64_t release_timestamp_ns;
    int status = timespec_to_nanoseconds(
        &observed_at,
        &release_timestamp_ns
    );

    if (status != 0)
    {
        stats->has_previous_release = 0;
        report_sensor_error("Invalid timer release timestamp", status);
        return;
    }

    status = update_sensor_timing_stats(stats, release_timestamp_ns);

    if (status != 0)
    {
        report_sensor_error("Timer interval statistics update", status);
    }
}

static void print_sensor_timing_summary(
    int building_id,
    const SensorTimingStats *stats)
{
    int lock_status = pthread_mutex_lock(&print_mutex);

    if (lock_status != 0)
    {
        fprintf(
            stderr,
            "[Building %d] Timing summary print mutex lock failed: %d\n",
            building_id,
            lock_status
        );
        return;
    }

    if (stats->interval_sample_count == 0U)
    {
        printf(
            "[Timing] Building %d | Samples: 0 | "
            "Min interval: n/a | Max interval: n/a | "
            "Average interval: n/a | Max absolute jitter: n/a\n",
            building_id
        );
    }
    else
    {
        printf(
            "[Timing] Building %d | Samples: %" PRIu64
            " | Min interval: %.3Lf ms | Max interval: %.3Lf ms"
            " | Average interval: %.3Lf ms"
            " | Max absolute jitter: %.3Lf ms\n",
            building_id,
            stats->interval_sample_count,
            (long double)stats->minimum_interval_ns / 1000000.0L,
            (long double)stats->maximum_interval_ns / 1000000.0L,
            stats->average_interval_ns / 1000000.0L,
            (long double)stats->maximum_absolute_jitter_ns / 1000000.0L
        );
    }

    int unlock_status = pthread_mutex_unlock(&print_mutex);

    if (unlock_status != 0)
    {
        fprintf(
            stderr,
            "[Building %d] Timing summary print mutex unlock failed: %d\n",
            building_id,
            unlock_status
        );
    }
}

/* One independent sensor thread per building */
void *building_sensor_thread(void *arg)
{
    if (arg == NULL)
    {
        report_sensor_error("Building sensor thread argument", EINVAL);
        return NULL;
    }

    BuildingThreadArgs *thread_args =
        (BuildingThreadArgs *)arg;
    thread_args->status = 0;

    int building_id = thread_args->building_id;
    atomic_bool *shutdown_requested =
        thread_args->shutdown_requested;
    SensorTimingStats timing_stats = {0};

    if (building_id < 1 || building_id > TOTAL_BUILDINGS)
    {
        report_sensor_error("Building sensor building ID", EINVAL);
        record_building_worker_error(thread_args, EINVAL);
        return NULL;
    }

    if (shutdown_requested == NULL)
    {
        report_sensor_error("Building sensor shutdown flag", EINVAL);
        record_building_worker_error(thread_args, EINVAL);
        print_sensor_timing_summary(building_id, &timing_stats);
        return NULL;
    }

    if (sensor_module_init_status != 0)
    {
        char operation[96];
        snprintf(
            operation,
            sizeof(operation),
            "Building %d sensor module initialization",
            building_id
        );
        report_sensor_error(operation, sensor_module_init_status);
        record_building_worker_error(thread_args, sensor_module_init_status);
        print_sensor_timing_summary(building_id, &timing_stats);
        return NULL;
    }

    print_building_lifecycle(building_id, "Sensor thread started.");

    /* Create a private message channel for this thread */
    int chid = ChannelCreate(0);

    if (chid == -1)
    {
        int error_status = errno;
        report_sensor_error("ChannelCreate building sensor", error_status);
        record_building_worker_error(thread_args, error_status);
        print_sensor_timing_summary(building_id, &timing_stats);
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
        int error_status = errno;
        report_sensor_error("ConnectAttach building sensor", error_status);
        record_building_worker_error(thread_args, error_status);

        if (ChannelDestroy(chid) == -1)
        {
            report_sensor_error(
                "ChannelDestroy after building ConnectAttach failure",
                errno
            );
        }

        print_sensor_timing_summary(building_id, &timing_stats);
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
        int error_status = errno;
        report_sensor_error("timer_create building sensor", error_status);
        record_building_worker_error(thread_args, error_status);

        if (ConnectDetach(coid) == -1)
        {
            report_sensor_error("ConnectDetach after timer_create failure", errno);
        }

        if (ChannelDestroy(chid) == -1)
        {
            report_sensor_error("ChannelDestroy after timer_create failure", errno);
        }

        print_sensor_timing_summary(building_id, &timing_stats);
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
        int error_status = errno;
        report_sensor_error("timer_settime building sensor", error_status);
        record_building_worker_error(thread_args, error_status);

        if (timer_delete(timer_id) == -1)
        {
            report_sensor_error("timer_delete after timer_settime failure", errno);
        }

        if (ConnectDetach(coid) == -1)
        {
            report_sensor_error("ConnectDetach after timer_settime failure", errno);
        }

        if (ChannelDestroy(chid) == -1)
        {
            report_sensor_error("ChannelDestroy after timer_settime failure", errno);
        }

        print_sensor_timing_summary(building_id, &timing_stats);
        return NULL;
    }

    unsigned int seed =
        (unsigned int)time(NULL) + (unsigned int)building_id * 1000U;
    int print_mutex_unlock_failed = 0;

    SensorReading readings[ROOMS_PER_BUILDING];

    char timer_message[64];
    snprintf(
        timer_message,
        sizeof(timer_message),
        "Timer started: %d ms interval.",
        SENSOR_INTERVAL_MS
    );
    print_building_lifecycle(building_id, timer_message);

    /* Wait for timer pulses and collect readings */
    while (!atomic_load_explicit(shutdown_requested, memory_order_relaxed))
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
            {
                if (atomic_load_explicit(shutdown_requested, memory_order_relaxed))
                {
                    break;
                }

                continue;
            }

            int error_status = errno;
            report_sensor_error("MsgReceivePulse building sensor", error_status);
            record_building_worker_error(thread_args, error_status);
            break;
        }

        if (pulse.code == SENSOR_TIMER_PULSE_CODE)
        {
            record_timer_release(&timing_stats);
        }

        if (atomic_load_explicit(shutdown_requested, memory_order_relaxed))
        {
            break;
        }

        if (pulse.code == SENSOR_TIMER_PULSE_CODE)
        {
            unsigned int anomaly_flags[ROOMS_PER_BUILDING] = {0U};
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
                sensor_process_reading(&readings[room], &anomaly_flags[room]);

                record_building_worker_error(thread_args, filter_status[room]);

                if (filter_status[room] == 0)
                {
                    send_anomaly_pulses(&readings[room], anomaly_flags[room]);
                    buffer_status[room] =
                        sensor_data_buffer_insert(&readings[room]);
                    record_building_worker_error(thread_args, buffer_status[room]);
                }
                else
                {
                    buffer_status[room] = 0;
                }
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
                record_building_worker_error(thread_args, print_lock_status);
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
                    "(confirmed: %d, valid: %s, stuck: %s) | "
                    "Indoor: %.1f C (avg: %.1f C, valid: %s, stuck: %s) | "
                    "Outdoor: %.1f C (avg: %.1f C, valid: %s, stuck: %s)\n",

                    building_id,
                    readings[room].room_id,
                    readings[room].occupancy,
                    readings[room].confirmed_occupancy,
                    readings[room].occupancy_valid ? "yes" : "no",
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
                record_building_worker_error(thread_args, print_unlock_status);
                print_mutex_unlock_failed = 1;
                break;
            }
        }

    }

    /* Clean up resources if the receive loop exits */
    if (timer_delete(timer_id) == -1)
    {
        int error_status = errno;
        report_sensor_error("timer_delete building sensor", error_status);
        record_building_worker_error(thread_args, error_status);
    }

    if (ConnectDetach(coid) == -1)
    {
        int error_status = errno;
        report_sensor_error("ConnectDetach building sensor", error_status);
        record_building_worker_error(thread_args, error_status);
    }

    if (ChannelDestroy(chid) == -1)
    {
        int error_status = errno;
        report_sensor_error("ChannelDestroy building sensor", error_status);
        record_building_worker_error(thread_args, error_status);
    }

    if (!print_mutex_unlock_failed)
    {
        print_sensor_timing_summary(building_id, &timing_stats);
    }

    return NULL;
}
