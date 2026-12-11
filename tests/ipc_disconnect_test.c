#include "publisher.h"
#include <sys/dispatch.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

static int request(int coid,uint16_t type,uint32_t seq,const void *payload,
                   uint32_t len,ems_reply_t *reply) {
    uint8_t wire[EMS_MAX_WIRE];
    uint64_t timeout=3000000000ULL;
    size_t n=ems_encode(wire,type,CLIENT_ID,CLIENT_TOKEN,seq,payload,len);
    if(!n || TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,
                          NULL,&timeout,NULL)<0) return -1;
    return MsgSend(coid,wire,n,reply,sizeof *reply);
}
/* Child intentionally dies without unregistering or closing the connection. */
static void subscriber(int readyfd) {
    int client=name_open(BROKER_NAME,0),chid=ChannelCreate(0);
    if(client<0 || chid<0) _exit(2);
    int pc=ConnectAttach(0,0,chid,_NTO_SIDE_CHANNEL,0);
    if(pc<0) _exit(2);
    struct sigevent ev;
    ems_reply_t reply={0};
    memset(&ev,0,sizeof ev);
    SIGEV_PULSE_INIT(&ev,pc,SIGEV_PULSE_PRIO_INHERIT,PULSE_DATA_READY,42);
    if(MsgRegisterEvent(&ev,client)<0 ||
       request(client,MSG_REGISTER_EVENT,1000,&ev,sizeof ev,&reply)<0 ||
       reply.status!=EMS_OK) _exit(2);
    if(write(readyfd,&reply.counters.disconnect,sizeof(uint32_t))!=sizeof(uint32_t))
        _exit(2);
    close(readyfd);
    for(;;) pause();
}
int main(void) {
    int p[2],status=0,client=-1,rc=EXIT_FAILURE;
    pid_t pid;
    uint32_t before=0,seq=1001;
    ems_publisher_t pub={.coid=-1};
    ems_reply_t reply={0};
    ems_batch_t batch={0};
    struct timespec pause_time={.tv_sec=0,.tv_nsec=20000000};
    setvbuf(stdout,NULL,_IOLBF,0);
    if(pipe(p)<0) {perror("pipe");return EXIT_FAILURE;}
    pid=fork();
    if(pid<0) {perror("fork");close(p[0]);close(p[1]);return EXIT_FAILURE;}
    if(pid==0) {close(p[0]);subscriber(p[1]);_exit(2);}
    close(p[1]);
    struct pollfd fd={.fd=p[0],.events=POLLIN};
    if(poll(&fd,1,5000)<=0 || read(p[0],&before,sizeof before)!=sizeof before) {
        puts("FAIL child registration");close(p[0]);goto cleanup;
    }
    close(p[0]);
    puts("PASS child registered before forced termination");
    if(kill(pid,SIGKILL)<0 || waitpid(pid,&status,0)!=pid) {
        perror("terminate test child");goto cleanup;
    }
    pid=-1;
    if(!WIFSIGNALED(status) || WTERMSIG(status)!=SIGKILL) goto cleanup;
    client=name_open(BROKER_NAME,0);
    if(client<0) goto cleanup;
    for(unsigned i=0;i<100;i++) {
        if(request(client,MSG_FETCH_LATEST,seq++,NULL,0,&reply)<0) goto cleanup;
        if(reply.counters.disconnect>before) break;
        nanosleep(&pause_time,NULL);
    }
    if(reply.counters.disconnect<=before) goto cleanup;
    puts("PASS kernel disconnect after SIGKILL; check broker subscriptions_cleared=1");
    if(ems_publisher_open(&pub,1000)<0) goto cleanup;
    for(unsigned i=0;i<ROOM_COUNT;i++) batch.rooms[i].room_id=i+1;
    batch.rooms[0].seq_begin=batch.rooms[0].seq_end=1234;
    if(ems_publisher_send(&pub,&batch,&reply,NULL)<0 || reply.status!=EMS_OK ||
       request(client,MSG_FETCH_LATEST,seq++,NULL,0,&reply)<0 ||
       reply.status!=EMS_OK || reply.latest.rooms[0].seq_end!=1234) goto cleanup;
    puts("PASS broker accepts and returns telemetry after client death");
    puts("RESULT disconnect checks passed");
    rc=EXIT_SUCCESS;
cleanup:
    if(pid>0) {kill(pid,SIGKILL);waitpid(pid,NULL,0);}
    if(client>=0) name_close(client);
    ems_publisher_close(&pub);
    if(rc!=EXIT_SUCCESS) puts("RESULT disconnect test failed");
    return rc;
}
