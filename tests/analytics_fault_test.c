#define _QNX_SOURCE
#include "protocol.h"
#include <sys/dispatch.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static int trial(int coid, uint32_t seq, uint32_t token, int corrupt, int expected) {
    uint8_t wire[EMS_MAX_WIRE];
    ems_reply_t reply={0};
    size_t n=ems_encode(wire,MSG_FETCH_LATEST,CLIENT_ID,token,seq,NULL,0);
    if(!n)return 1;
    if(corrupt)wire[offsetof(ems_header_t,crc32)]^=1U;
    uint64_t timeout=3000000000ULL;
    if(TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,NULL,&timeout,NULL)<0 ||
       MsgSend(coid,wire,n,&reply,sizeof reply)<0){perror("fault request");return 1;}
    int ok=expected<0?(reply.status==EMS_OK||reply.status==EMS_NO_DATA):reply.status==(unsigned)expected;
    printf("%s seq=%u status=%u\n",ok?"PASS":"FAIL",seq,reply.status);
    return !ok;
}
int main(void) {
    /* Isolated fresh broker only: this client owns CLIENT_ID while testing. */
    int coid=name_open(BROKER_NAME,0);
    if(coid<0){perror("name_open");return 1;}
    int errors=trial(coid,1,CLIENT_TOKEN^1U,0,EMS_BAD_TOKEN);
    errors+=trial(coid,1,CLIENT_TOKEN,1,EMS_BAD_CRC);
    errors+=trial(coid,1,CLIENT_TOKEN,0,-1);
    errors+=trial(coid,1,CLIENT_TOKEN,0,EMS_REPLAY);
    errors+=trial(coid,2,CLIENT_TOKEN,0,-1);
    if(name_close(coid)<0){perror("name_close");++errors;}
    printf("RESULT security fault harness: %s\n",errors?"FAIL":"PASS");
    return errors?EXIT_FAILURE:EXIT_SUCCESS;
}
