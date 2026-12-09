#include "publisher.h"
#include <sys/dispatch.h>
#include <time.h>
#include <errno.h>

static uint64_t ns(const struct timespec *t) {
    return (uint64_t)t->tv_sec * UINT64_C(1000000000) + (uint64_t)t->tv_nsec;
}
int ems_publisher_open(ems_publisher_t *pub, uint32_t first_seq) {
    if (!pub || !first_seq) { errno=EINVAL; return -1; }
    pub->coid=-1;
    pub->next_seq=first_seq;
    pub->coid=name_open(BROKER_NAME,0);
    return pub->coid<0 ? -1 : 0;
}
void ems_publisher_close(ems_publisher_t *pub) {
    if (pub && pub->coid>=0) { name_close(pub->coid); pub->coid=-1; }
}
int ems_publisher_send(ems_publisher_t *pub, const ems_batch_t *batch,
                       ems_reply_t *reply, uint64_t *rtt_ns) {
    uint8_t wire[EMS_MAX_WIRE];
    struct timespec start, finish;
    uint64_t timeout=UINT64_C(3000000000);
    if (rtt_ns) *rtt_ns=0;
    if (!pub || pub->coid<0 || !batch || !reply || !pub->next_seq) {
        errno=EINVAL; return -1;
    }
    size_t n=ems_encode(wire,MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,
                        pub->next_seq,batch,sizeof *batch);
    if (!n) { errno=EINVAL; return -1; }
    /* Consume the sequence even if delivery is uncertain after a timeout. */
    ++pub->next_seq;
    if (clock_gettime(CLOCK_MONOTONIC,&start)<0 ||
        TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,
                     NULL,&timeout,NULL)<0) return -1;
    int rc=MsgSend(pub->coid,wire,n,reply,sizeof *reply);
    int saved=errno;
    if (clock_gettime(CLOCK_MONOTONIC,&finish)==0 && rtt_ns)
        *rtt_ns=ns(&finish)-ns(&start);
    errno=saved;
    return rc<0 ? -1 : 0;
}
int ems_publisher_alert(int coid, int code, int value) {
    if (code!=PULSE_ANOMALY && code!=PULSE_ALARM) { errno=EINVAL; return -1; }
    return MsgSendPulse(coid,-1,code,value);
}
