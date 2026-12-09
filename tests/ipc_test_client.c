#include "protocol.h"
#include <sys/dispatch.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
static int test(int coid,const char *label,uint16_t type,uint16_t src,
                uint32_t token,uint32_t seq,const void *data,uint32_t len,
                int corrupt,unsigned expected) {
    uint8_t wire[EMS_MAX_WIRE];
    ems_reply_t reply={0};
    size_t n=ems_encode(wire,type,src,token,seq,data,len);
    if(!n) return 1;
    if(corrupt) wire[n-1]^=1;
    if(MsgSend(coid,wire,n,&reply,sizeof reply)<0) { perror("MsgSend"); return 1; }
    int pass=reply.status==expected;
    if(type==MSG_FETCH_LATEST && expected==EMS_OK)
        pass=pass && reply.has_data && reply.latest.rooms[0].room_id==1;
    printf("%s %-15s actual=%s expected=%s\n",pass?"PASS":"FAIL",
           label,ems_status_name(reply.status),ems_status_name(expected));
    return !pass;
}
int main(void) {
    int coid=name_open(BROKER_NAME,0);
    if(coid<0) { perror("name_open: start broker first"); return EXIT_FAILURE; }
    ems_batch_t batch={0};
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)<0) { perror("clock_gettime"); name_close(coid); return 1; }
    for(unsigned i=0;i<ROOM_COUNT;i++) {
        batch.rooms[i]=(ems_room_t){.timestamp_ns=(uint64_t)ts.tv_sec*1000000000ULL+ts.tv_nsec,
            .room_id=i+1,.seq_begin=1,.seq_end=1,.room_temp_mc=26000,
            .outdoor_temp_mc=32000,.occupied=1,.lamp_on=1,.ac_on=1};
    }
    unsigned errors=0;
    errors+=test(coid,"valid batch",MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,1,&batch,sizeof batch,0,EMS_OK);
    errors+=test(coid,"wrong token",MSG_TELEMETRY_BATCH,SENSOR_ID,0,2,&batch,sizeof batch,0,EMS_BAD_TOKEN);
    errors+=test(coid,"wrong CRC",MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,2,&batch,sizeof batch,1,EMS_BAD_CRC);
    errors+=test(coid,"replay",MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,1,&batch,sizeof batch,0,EMS_REPLAY);
    errors+=test(coid,"bad policy",MSG_TELEMETRY_BATCH,CLIENT_ID,CLIENT_TOKEN,1,&batch,sizeof batch,0,EMS_BAD_POLICY);
    errors+=test(coid,"bad size",MSG_TELEMETRY_BATCH,SENSOR_ID,SENSOR_TOKEN,2,&batch,1,0,EMS_BAD_SIZE);
    errors+=test(coid,"unknown source",MSG_FETCH_LATEST,99,0,1,NULL,0,0,EMS_BAD_SOURCE);
    errors+=test(coid,"fetch latest",MSG_FETCH_LATEST,CLIENT_ID,CLIENT_TOKEN,1,NULL,0,0,EMS_OK);
    printf("RESULT %u/8 passed\n",8-errors);
    name_close(coid);
    return errors?EXIT_FAILURE:EXIT_SUCCESS;
}
