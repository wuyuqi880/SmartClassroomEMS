#ifndef EMS_PROTOCOL_H
#define EMS_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>
#include <signal.h>
#include <sys/neutrino.h>
#include "config.h"
/* Proposed wire layout for local x86_64 QNX processes. */
enum { MSG_TELEMETRY_BATCH=0x6001, MSG_REGISTER_EVENT, MSG_FETCH_LATEST };
enum { PULSE_ANOMALY=_PULSE_CODE_MINAVAIL, PULSE_ALARM, PULSE_DATA_READY };
enum { EMS_OK=0, EMS_BAD_SIZE, EMS_BAD_SOURCE, EMS_BAD_POLICY,
       EMS_BAD_TOKEN, EMS_BAD_CRC, EMS_REPLAY, EMS_NO_DATA, EMS_NOT_READY };
typedef struct {
    uint16_t type, src_id;
    uint32_t token, seq, len, crc32;
} ems_header_t;
typedef struct {
    uint64_t timestamp_ns;
    uint32_t room_id, seq_begin, seq_end;
    int32_t room_temp_mc, outdoor_temp_mc;
    uint8_t occupied, lamp_on, ac_on, reserved;
} ems_room_t;
typedef struct { ems_room_t rooms[ROOM_COUNT]; } ems_batch_t;
typedef union { ems_batch_t batch; struct sigevent event; } ems_payload_t;
/* Payload begins immediately after the 20-byte header on the wire. */
#define EMS_MAX_PAYLOAD sizeof(ems_payload_t)
#define EMS_MAX_WIRE (sizeof(ems_header_t)+EMS_MAX_PAYLOAD)
typedef struct {
    uint32_t accepted, bad_size, bad_source, bad_policy, bad_token,
             bad_crc, replay, anomaly, alarm, disconnect;
} ems_counters_t;
typedef struct {
    uint32_t status, has_data;
    ems_counters_t counters;
    ems_batch_t latest;
} ems_reply_t;
_Static_assert(sizeof(ems_header_t)==20,"header size");
_Static_assert(sizeof(ems_room_t)==32,"room size");
uint32_t ems_crc32(const void *data, size_t size);
size_t ems_encode(uint8_t *wire, uint16_t type, uint16_t source,
                  uint32_t token, uint32_t seq, const void *payload, uint32_t len);
int ems_validate(const uint8_t *wire, size_t n, ems_header_t *h);
const char *ems_status_name(unsigned status);
#endif
