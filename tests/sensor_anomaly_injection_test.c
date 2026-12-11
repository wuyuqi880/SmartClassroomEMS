#define _POSIX_C_SOURCE 200809L

#include "publisher.h"
#include "sensors.h"
#include "telemetry.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/dispatch.h>

static int fetch_anomaly_count(int coid, uint32_t sequence, uint32_t *count)
{
    uint8_t wire[EMS_MAX_WIRE];
    ems_reply_t reply = {0};
    size_t size = ems_encode(
        wire, MSG_FETCH_LATEST, CLIENT_ID, CLIENT_TOKEN, sequence, NULL, 0U);
    uint64_t timeout_ns = UINT64_C(1000000000);
    if (size == 0U || TimerTimeout(
            CLOCK_MONOTONIC,
            _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
            NULL,
            &timeout_ns,
            NULL) == -1)
    {
        return -1;
    }
    if (MsgSend(coid, wire, size, &reply, sizeof(reply)) == -1)
    {
        return -1;
    }
    if (reply.status != EMS_OK && reply.status != EMS_NO_DATA)
    {
        errno = EPROTO;
        return -1;
    }
    *count = reply.counters.anomaly;
    return 0;
}

int main(void)
{
    int result = EXIT_FAILURE;
    int client = -1;
    ems_publisher_t publisher = {.coid = -1, .next_seq = 1U};
    SensorReading injected = {0};
    unsigned int flags = 0U;
    uint32_t baseline = 0U;
    /* sensor_broker_fetch_test consumes CLIENT_ID sequence 1 first. */
    uint32_t fetch_sequence = 2U;

    if (sensor_module_init() != 0)
    {
        fputs("FAIL sensor_module_init\n", stderr);
        return EXIT_FAILURE;
    }
    injected.building_id = 1;
    injected.room_id = 1;
    injected.occupancy = 2;
    injected.indoor_temperature = NAN;
    injected.outdoor_temperature = 22.0f;
    if (sensor_process_reading(&injected, &flags) != 0 ||
        (flags & SENSOR_ANOMALY_INVALID_INDOOR_FLAG) == 0U)
    {
        fputs("FAIL injected invalid reading was not detected\n", stderr);
        goto cleanup;
    }

    client = name_open(BROKER_NAME, 0);
    if (client < 0)
    {
        perror("name_open broker");
        goto cleanup;
    }
    if (fetch_anomaly_count(client, fetch_sequence++, &baseline) != 0)
    {
        perror("fetch baseline anomaly count");
        goto cleanup;
    }
    if (ems_publisher_open(&publisher, 1U) == -1)
    {
        perror("ems_publisher_open");
        goto cleanup;
    }

    const int value = (1 << 8) | (int)flags;
    if (ems_publisher_alert(publisher.coid, PULSE_ANOMALY, value) == -1)
    {
        perror("ems_publisher_alert");
        goto cleanup;
    }

    for (int attempt = 0; attempt < 20; ++attempt)
    {
        uint32_t current = 0U;
        if (fetch_anomaly_count(client, fetch_sequence++, &current) != 0)
        {
            perror("fetch anomaly count");
            goto cleanup;
        }
        if (current == baseline + 1U)
        {
            puts("PASS injected sensor anomaly detected, forwarded, and counted by broker");
            result = EXIT_SUCCESS;
            goto cleanup;
        }
        const struct timespec delay = {.tv_sec = 0, .tv_nsec = 50000000L};
        (void)nanosleep(&delay, NULL);
    }
    fputs("FAIL broker did not count injected anomaly within 1 second\n", stderr);

cleanup:
    ems_publisher_close(&publisher);
    if (client >= 0)
    {
        (void)name_close(client);
    }
    if (sensor_module_shutdown() != 0)
    {
        fputs("FAIL sensor_module_shutdown\n", stderr);
        result = EXIT_FAILURE;
    }
    return result;
}
