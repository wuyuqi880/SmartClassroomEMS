#ifndef EMS_PUBLISHER_H
#define EMS_PUBLISHER_H
#include "protocol.h"
/* One owner per publisher; caller supplies a broker-lifetime increasing sequence. */
typedef struct { int coid; uint32_t next_seq; } ems_publisher_t;
int ems_publisher_open(ems_publisher_t *pub, uint32_t first_seq);
void ems_publisher_close(ems_publisher_t *pub);
/* Returns 0 for a transport reply, -1 for a transport error. Inspect reply.status.
 * RTT is monotonic elapsed MsgSend time, not end-to-end actuator response. */
int ems_publisher_send(ems_publisher_t *pub, const ems_batch_t *batch,
                       ems_reply_t *reply, uint64_t *rtt_ns);
int ems_publisher_alert(int coid, int code, int value);
#endif
