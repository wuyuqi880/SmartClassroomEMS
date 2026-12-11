#define _POSIX_C_SOURCE 200809L

#include "protocol.h"
#include "telemetry.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dispatch.h>

int main(int argc, char **argv)
{
    uint32_t sequence = 1U;
    if (argc != 1) {
        if (argc != 3 || strcmp(argv[1], "--first-seq") != 0 ||
            argv[2][0] == '\0' || argv[2][0] == '-') {
            fprintf(stderr, "Usage: %s [--first-seq N]\n", argv[0]);
            return EXIT_FAILURE;
        }
        char *end = NULL;
        errno = 0;
        unsigned long long value = strtoull(argv[2], &end, 10);
        if (errno || end == argv[2] || *end || !value || value > UINT32_MAX) {
            fputs("Invalid first sequence\n", stderr);
            return EXIT_FAILURE;
        }
        sequence = (uint32_t)value;
    }
    int coid = name_open(BROKER_NAME, 0);
    if (coid < 0)
    {
        perror("name_open: start the broker first");
        return EXIT_FAILURE;
    }

    uint8_t wire[EMS_MAX_WIRE];
    ems_reply_t reply = {0};
    size_t wire_size = ems_encode(
        wire,
        MSG_FETCH_LATEST,
        CLIENT_ID,
        CLIENT_TOKEN,
        sequence,
        NULL,
        0U
    );
    if (wire_size == 0U)
    {
        fputs("FAIL building fetch request\n", stderr);
        name_close(coid);
        return EXIT_FAILURE;
    }

    uint64_t timeout_ns = UINT64_C(3000000000);
    if (TimerTimeout(
            CLOCK_MONOTONIC,
            _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
            NULL,
            &timeout_ns,
            NULL
        ) == -1)
    {
        perror("TimerTimeout");
        name_close(coid);
        return EXIT_FAILURE;
    }

    if (MsgSend(coid, wire, wire_size, &reply, sizeof(reply)) == -1)
    {
        perror("MsgSend fetch latest");
        name_close(coid);
        return EXIT_FAILURE;
    }
    name_close(coid);

    if (reply.status != EMS_OK || !reply.has_data)
    {
        if (reply.status == EMS_REPLAY)
            fputs("Use a fresh isolated broker or --first-seq above its last accepted CLIENT_ID sequence. Do not run with another source-3 client.\n", stderr);
        fprintf(stderr,
                "FAIL fetch status=%s (%u), has_data=%u\n",
                ems_status_name(reply.status),
                reply.status,
                reply.has_data);
        return EXIT_FAILURE;
    }

    for (uint32_t i = 0; i < ROOM_COUNT; i++)
    {
        const ems_room_t *room = &reply.latest.rooms[i];
        const int room_invalid =
            (room->reserved & SENSOR_ROOM_RESERVED_INVALID) != 0U;
        if (room->room_id != i + 1U ||
            (!room_invalid && room->timestamp_ns == 0U) ||
            room->occupied > 1U ||
            (room->reserved & (uint8_t)~SENSOR_ROOM_RESERVED_MASK) != 0U)
        {
            fprintf(stderr, "FAIL invalid room record at batch index %u\n", i);
            return EXIT_FAILURE;
        }
    }

    puts("PASS fetched complete 15-room sensor batch with valid reserved bits");
    return EXIT_SUCCESS;
}
