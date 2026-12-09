#include "protocol.h"
#include <sys/dispatch.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
/* Run after the original eight-case test against a freshly started broker. */
static int send_request(int coid,uint16_t type,uint16_t source,uint32_t token,
        uint32_t seq,const void *payload,uint32_t len,ems_reply_t *reply) {
    uint8_t wire[EMS_MAX_WIRE];
    size_t n=ems_encode(wire,type,source,token,seq,payload,len);
    uint64_t timeout=3000000000ULL;
    if(!n) return -1;
    if(TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,NULL,&timeout,NULL)<0)
        return -1;
    return MsgSend(coid,wire,n,reply,sizeof *reply);
}
int main(void) {
    int chid=-1,pulse_coid=-1,coid=-1,sensor=-1,registered=0,errors=0;
    struct sigevent event;
    ems_reply_t reply={0};
    ems_batch_t batch={0};
    struct _pulse pulse;
    uint64_t timeout=3000000000ULL;
    struct timespec ts;
    setvbuf(stdout,NULL,_IOLBF,0);
    chid=ChannelCreate(0);
    if(chid<0) {perror("ChannelCreate");goto fail;}
    pulse_coid=ConnectAttach(0,0,chid,_NTO_SIDE_CHANNEL,0);
    coid=name_open(BROKER_NAME,0);
    if(pulse_coid<0 || coid<0) {perror("connect");goto fail;}
    memset(&event,0,sizeof event);
    SIGEV_PULSE_INIT(&event,pulse_coid,SIGEV_PULSE_PRIO_INHERIT,PULSE_DATA_READY,42);
    if(MsgRegisterEvent(&event,coid)<0) {perror("MsgRegisterEvent");goto fail;}
    registered=1;
    if(send_request(coid,MSG_REGISTER_EVENT,CLIENT_ID,CLIENT_TOKEN,2,&event,sizeof event,&reply)<0 ||
       reply.status!=EMS_OK) {fprintf(stderr,"register failed status=%u errno=%d\n",reply.status,errno);goto fail;}
    puts("PASS secure event registration");
    sensor=name_open(BROKER_NAME,0);
    if(sensor<0 || clock_gettime(CLOCK_MONOTONIC,&ts)<0) {perror("sensor");goto fail;}
    for(unsigned i=0;i<ROOM_COUNT;i++) {
        batch.rooms[i]=(ems_room_t){.timestamp_ns=(uint64_t)ts.tv_sec*1000000000ULL+ts.tv_nsec,
            .room_id=i+1,.seq_begin=2,.seq_end=2,.room_temp_mc=27500,
            .outdoor_temp_mc=32000,.occupied=1,.lamp_on=1,.ac_on=1};
    }
    if(send_request(sensor,MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,2,&batch,sizeof batch,&reply)<0 ||
       reply.status!=EMS_OK) {fprintf(stderr,"publish failed status=%u\n",reply.status);goto fail;}
    puts("PASS telemetry publication");
    if(TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_RECEIVE,NULL,&timeout,NULL)<0 ||
       MsgReceivePulse(chid,&pulse,sizeof pulse,NULL)<0) {perror("MsgReceivePulse");goto fail;}
    if(pulse.code!=PULSE_DATA_READY || pulse.value.sival_int!=42) {puts("FAIL unexpected pulse");goto fail;}
    printf("PASS async pulse code=%d value=%d\n",pulse.code,pulse.value.sival_int);
    if(send_request(coid,MSG_FETCH_LATEST,CLIENT_ID,CLIENT_TOKEN,3,NULL,0,&reply)<0 ||
       reply.status!=EMS_OK || !reply.has_data || reply.latest.rooms[0].room_temp_mc!=27500) {
        puts("FAIL latest data after notification");goto fail;
    }
    puts("PASS latest telemetry after pulse");
    puts("RESULT 4/4 passed");
    goto cleanup;
fail:
    errors=1;
    puts("RESULT advanced test failed");
cleanup:
    if(registered && MsgUnregisterEvent(&event)<0) {perror("MsgUnregisterEvent");errors=1;}
    if(sensor>=0) name_close(sensor);
    if(coid>=0) name_close(coid);
    if(pulse_coid>=0) ConnectDetach(pulse_coid);
    if(chid>=0) ChannelDestroy(chid);
    return errors?EXIT_FAILURE:EXIT_SUCCESS;
}
