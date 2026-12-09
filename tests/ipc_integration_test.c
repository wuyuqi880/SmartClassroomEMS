#include "publisher.h"
#include <sys/dispatch.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <inttypes.h>
#define SAMPLES 100
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s (errno=%d)\n",__LINE__,#x,errno); goto cleanup; } } while(0)
static int request(int coid,uint16_t type,uint32_t seq,const void *payload,
                   uint32_t len,ems_reply_t *reply) {
    uint8_t wire[EMS_MAX_WIRE];
    uint64_t timeout=UINT64_C(3000000000);
    size_t n=ems_encode(wire,type,CLIENT_ID,CLIENT_TOKEN,seq,payload,len);
    if (!n || TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,
                            NULL,&timeout,NULL)<0) return -1;
    return MsgSend(coid,wire,n,reply,sizeof *reply);
}
static int receive_event(int chid) {
    struct _pulse p;
    uint64_t timeout=UINT64_C(3000000000);
    if (TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_RECEIVE,NULL,&timeout,NULL)<0 ||
        MsgReceivePulse(chid,&p,sizeof p,NULL)<0) return -1;
    return p.code==PULSE_DATA_READY && p.value.sival_int==42 ? 0 : -1;
}
int main(void) {
    int chid=-1,pc=-1,client=-1,registered=0,rc=EXIT_FAILURE;
    ems_publisher_t pub={.coid=-1};
    ems_reply_t reply={0};
    ems_batch_t batch={0};
    struct sigevent ev;
    uint64_t rtt[SAMPLES],sum=0,max=0;
    uint32_t seq=100,old_disconnect,old_anomaly,old_alarm;
    struct timespec pause={.tv_sec=0,.tv_nsec=20000000};
    setvbuf(stdout,NULL,_IOLBF,0);
    CHECK(ems_publisher_open(&pub,100)==0);
    client=name_open(BROKER_NAME,0); CHECK(client>=0);
    chid=ChannelCreate(0); CHECK(chid>=0);
    pc=ConnectAttach(0,0,chid,_NTO_SIDE_CHANNEL,0); CHECK(pc>=0);
    memset(&ev,0,sizeof ev);
    SIGEV_PULSE_INIT(&ev,pc,SIGEV_PULSE_PRIO_INHERIT,PULSE_DATA_READY,42);
    CHECK(MsgRegisterEvent(&ev,client)==0); registered=1;
    CHECK(request(client,MSG_REGISTER_EVENT,seq++,&ev,sizeof ev,&reply)>=0 &&
          reply.status==EMS_OK);
    old_anomaly=reply.counters.anomaly; old_alarm=reply.counters.alarm;
    CHECK(ems_publisher_alert(pub.coid,PULSE_ANOMALY,101)==0);
    CHECK(receive_event(chid)==0);
    CHECK(ems_publisher_alert(pub.coid,PULSE_ALARM,1)==0);
    CHECK(receive_event(chid)==0);
    CHECK(request(client,MSG_FETCH_LATEST,seq++,NULL,0,&reply)>=0);
    CHECK(reply.counters.anomaly==old_anomaly+1 && reply.counters.alarm==old_alarm+1);
    puts("PASS anomaly and alarm notification with counters");
    old_disconnect=reply.counters.disconnect;
    CHECK(MsgUnregisterEvent(&ev)==0); registered=0;
    CHECK(name_close(client)==0); client=-1;
    client=name_open(BROKER_NAME,0); CHECK(client>=0);
    for (unsigned i=0;i<100;i++) {
        CHECK(request(client,MSG_FETCH_LATEST,seq++,NULL,0,&reply)>=0);
        if (reply.counters.disconnect>old_disconnect) break;
        nanosleep(&pause,NULL);
    }
    CHECK(reply.counters.disconnect>old_disconnect);
    puts("PASS disconnect observed; verify subscriptions_cleared in broker log");
    for (unsigned i=0;i<ROOM_COUNT;i++) {
        batch.rooms[i].room_id=i+1;
        batch.rooms[i].room_temp_mc=27500;
        batch.rooms[i].outdoor_temp_mc=32000;
        batch.rooms[i].occupied=1;
    }
    for (unsigned i=0;i<SAMPLES;i++) {
        struct timespec now;
        CHECK(clock_gettime(CLOCK_MONOTONIC,&now)==0);
        for (unsigned j=0;j<ROOM_COUNT;j++) {
            batch.rooms[j].timestamp_ns=(uint64_t)now.tv_sec*1000000000ULL+now.tv_nsec;
            batch.rooms[j].seq_begin=batch.rooms[j].seq_end=i+1;
        }
        CHECK(ems_publisher_send(&pub,&batch,&reply,&rtt[i])==0 && reply.status==EMS_OK);
        sum+=rtt[i]; if (rtt[i]>max) max=rtt[i];
    }
    CHECK(request(client,MSG_FETCH_LATEST,seq++,NULL,0,&reply)>=0 &&
          reply.status==EMS_OK && reply.latest.rooms[14].seq_end==SAMPLES);
    puts("PASS publisher continuity and latest batch");
    printf("RTT samples=%d mean_ms=%.6f max_ms=%.6f\n",SAMPLES,
           (double)sum/SAMPLES/1e6,(double)max/1e6);
    puts("sample,rtt_ns");
    for (unsigned i=0;i<SAMPLES;i++) printf("%u,%" PRIu64 "\n",i+1,rtt[i]);
    puts("RESULT integration checks passed");
    rc=EXIT_SUCCESS;
cleanup:
    if (registered) MsgUnregisterEvent(&ev);
    if (client>=0) name_close(client);
    if (pc>=0) ConnectDetach(pc);
    if (chid>=0) ChannelDestroy(chid);
    ems_publisher_close(&pub);
    return rc;
}
