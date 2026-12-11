#define _POSIX_C_SOURCE 200809L

#include "actuator.h"
#include "telemetry.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) \
    do \
    { \
        if (!(condition)) \
        { \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            result = EXIT_FAILURE; \
            goto cleanup; \
        } \
    } while (0)

static uint64_t last_release_ns;

static uint64_t next_release_ns(void)
{
    uint64_t release_ns = now_ns();
    if (release_ns <= last_release_ns)
    {
        release_ns = last_release_ns + 1U;
    }
    last_release_ns = release_ns;
    return release_ns;
}

static void make_valid_batch(ems_batch_t *batch)
{
    for (uint32_t i = 0U; i < ROOM_COUNT; ++i)
    {
        ems_room_t *room = &batch->rooms[i];
        room->timestamp_ns = now_ns();
        room->room_id = i + 1U;
        room->seq_begin = i + 10U;
        room->seq_end = room->seq_begin;
        room->room_temp_mc = 30000;
        room->outdoor_temp_mc = 15000;
        room->occupied = 1U;
        room->reserved = 0U;
    }
}

static int submit_and_wait(const ems_batch_t *batch)
{
    const uint64_t release_ns = next_release_ns();
    int status = actuator_submit_batch(batch, release_ns);
    return status != 0 ? status : actuator_wait(release_ns);
}

static int relay_is(uint32_t room_id, uint8_t expected_lamp, uint8_t expected_ac)
{
    uint8_t lamp = 0xffU;
    uint8_t ac = 0xffU;
    actuator_relay(room_id, &lamp, &ac);
    if (lamp != expected_lamp || ac != expected_ac)
    {
        fprintf(stderr,
                "FAIL room %u relay=(%u,%u), expected=(%u,%u)\n",
                room_id, lamp, ac, expected_lamp, expected_ac);
        return 0;
    }
    return 1;
}

static int copied_reserved_bits_match(const ems_batch_t *batch)
{
    int matches = 1;
    state_lock();
    for (size_t i = 0U; i < ROOM_COUNT; ++i)
    {
        if (room_state[i].reserved != batch->rooms[i].reserved)
        {
            fprintf(stderr,
                    "FAIL reserved copy room %u got=0x%02x expected=0x%02x\n",
                    (unsigned int)i + 1U,
                    room_state[i].reserved,
                    batch->rooms[i].reserved);
            matches = 0;
        }
    }
    state_unlock();
    return matches;
}

int main(void)
{
    ems_batch_t batch = {0};
    int result = EXIT_FAILURE;
    int started = 0;
    int status = actuator_init(LOCK_PI_MUTEX);
    if (status != 0)
    {
        fprintf(stderr, "FAIL actuator_init status=%d\n", status);
        return EXIT_FAILURE;
    }
    status = actuator_start();
    if (status != 0)
    {
        fprintf(stderr, "FAIL actuator_start status=%d\n", status);
        goto cleanup;
    }
    started = 1;

    make_valid_batch(&batch);
    const size_t invalid_index = 3U;
    batch.rooms[invalid_index].reserved = SENSOR_ROOM_RESERVED_INVALID;
    batch.rooms[invalid_index].occupied = 1U;
    batch.rooms[invalid_index].room_temp_mc = 35000;
    batch.rooms[1].occupied = 0U;
    batch.rooms[2].room_temp_mc = 20000;

    CHECK(submit_and_wait(&batch) == 0);
    CHECK(copied_reserved_bits_match(&batch));
    CHECK(relay_is((uint32_t)invalid_index + 1U, 0U, 0U));
    puts("PASS Test A: invalid room forces lamp and AC off despite retained occupied/hot values");

    CHECK(relay_is(1U, 1U, 1U));
    CHECK(relay_is(2U, 0U, 0U));
    CHECK(relay_is(3U, 1U, 0U));
    CHECK(relay_is(5U, 1U, 1U));
    puts("PASS Test B: valid rooms remain independently controlled");

    batch.rooms[invalid_index].reserved = UINT8_C(0x02);
    CHECK(submit_and_wait(&batch) == 0);
    CHECK(copied_reserved_bits_match(&batch));
    CHECK(relay_is((uint32_t)invalid_index + 1U, 0U, 0U));
    puts("PASS Test D: undefined reserved bit is preserved and fails closed");

    batch.rooms[invalid_index].reserved = 0U;
    batch.rooms[invalid_index].room_temp_mc = 29000;
    CHECK(submit_and_wait(&batch) == 0);
    CHECK(copied_reserved_bits_match(&batch));
    CHECK(relay_is((uint32_t)invalid_index + 1U, 1U, 1U));
    puts("PASS Test C: valid recovery clears invalid state and resumes normal control");
    /* Retained timestamp alone can become too old, even with a clear flag. */
    make_valid_batch(&batch);
    uint64_t now = now_ns();
    batch.rooms[invalid_index].timestamp_ns =
        now > UINT64_C(4000000000) ? now-UINT64_C(4000000000) : 0;
    CHECK(submit_and_wait(&batch) == 0);
    CHECK(relay_is((uint32_t)invalid_index + 1U, 0U, 0U));
    CHECK(relay_is(1U, 1U, 1U));
    puts("PASS elapsed-age stale record forces OFF");
    batch.rooms[invalid_index].timestamp_ns = now_ns()+UINT64_C(1000000000);
    CHECK(submit_and_wait(&batch) == 0);
    CHECK(relay_is((uint32_t)invalid_index + 1U, 0U, 0U));
    puts("PASS future timestamp forces OFF");
    result = EXIT_SUCCESS;

cleanup:
    if (started)
    {
        actuator_stop();
    }
    if (result == EXIT_SUCCESS)
    {
        puts("RESULT actuator invalid-room validity checks passed");
    }
    return result;
}
