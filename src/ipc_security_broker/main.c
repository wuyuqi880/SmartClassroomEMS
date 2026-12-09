#include "protocol.h"
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#define WORKERS 2
#define MAX_SUBSCRIBERS 16
typedef struct {
    int used, scoid;
    rcvid_t rcvid;
    struct sigevent event;
} subscription_t;
static subscription_t subscribers[MAX_SUBSCRIBERS];
static pthread_mutex_t state_lock;
static ems_counters_t counters;
static ems_batch_t latest;
static int has_data;
static uint32_t last_seq[4];
static unsigned delivered, delivery_errors;
static name_attach_t *attach;

static void count_reject(int status) {
    switch(status) {
    case EMS_BAD_SIZE: ++counters.bad_size; break;
    case EMS_BAD_SOURCE: ++counters.bad_source; break;
    case EMS_BAD_POLICY: ++counters.bad_policy; break;
    case EMS_BAD_TOKEN: ++counters.bad_token; break;
    case EMS_BAD_CRC: ++counters.bad_crc; break;
    case EMS_REPLAY: ++counters.replay; break;
    }
}
static int register_event(rcvid_t rcvid, int scoid, const uint8_t *payload) {
    struct sigevent event;
    memcpy(&event,payload,sizeof event);
    if(MsgVerifyEvent(rcvid,&event)<0) {
        printf("[broker] event verification failed errno=%d\n",errno);
        return EMS_BAD_POLICY;
    }
    int slot=-1;
    for(int i=0;i<MAX_SUBSCRIBERS;i++) {
        if(subscribers[i].used && subscribers[i].scoid==scoid) {slot=i;break;}
        if(!subscribers[i].used && slot<0) slot=i;
    }
    if(slot<0) return EMS_NOT_READY;
    subscribers[slot]=(subscription_t){.used=1,.scoid=scoid,.rcvid=rcvid,.event=event};
    printf("[broker] EVENT_REGISTERED scoid=%d\n",scoid);
    return EMS_OK;
}
/* Called with state_lock held: serialize registration, notification and disconnect. */
static void notify_subscribers(void) {
    for(int i=0;i<MAX_SUBSCRIBERS;i++) {
        subscription_t *s=&subscribers[i];
        if(!s->used) continue;
        if(MsgDeliverEvent(s->rcvid,&s->event)<0) {
            ++delivery_errors;
            printf("[broker] EVENT_FAILED scoid=%d errno=%d errors=%u\n",
                   s->scoid,errno,delivery_errors);
            if(errno==ESRCH || errno==EBADF || errno==ENXIO || errno==EINVAL) s->used=0;
        } else {
            ++delivered;
            printf("[broker] EVENT_DELIVERED scoid=%d total=%u\n",s->scoid,delivered);
        }
    }
}
static void handle_pulse(const struct _pulse *pulse) {
    pthread_mutex_lock(&state_lock);
    switch(pulse->code) {
    case _PULSE_CODE_DISCONNECT: {
        unsigned cleared=0;
        for(int i=0;i<MAX_SUBSCRIBERS;i++) {
            if(subscribers[i].used && subscribers[i].scoid==pulse->scoid) {
                subscribers[i].used=0; ++cleared;
            }
        }
        ++counters.disconnect;
        if(ConnectDetach(pulse->scoid)<0) perror("ConnectDetach");
        printf("[broker] DISCONNECT scoid=%d subscriptions_cleared=%u total=%u\n",
               pulse->scoid,cleared,counters.disconnect);
        break;
    }
    case PULSE_ANOMALY: ++counters.anomaly; printf("[broker] ANOMALY pulse\n"); break;
    case PULSE_ALARM: ++counters.alarm; printf("[broker] ALARM pulse\n"); break;
    default: break;
    }
    pthread_mutex_unlock(&state_lock);
}
static void *receive_loop(void *arg) {
    unsigned worker=*(unsigned *)arg;
    printf("[broker] WORKER %u READY\n",worker);
    for(;;) {
        union { struct _pulse pulse; uint16_t type; uint8_t wire[EMS_MAX_WIRE]; } msg;
        struct _msg_info info;
        ems_header_t h={0};
        ems_reply_t reply={0};
        memset(&msg,0,sizeof msg);
        rcvid_t rcvid=MsgReceive(attach->chid,&msg,sizeof msg,&info);
        if(rcvid<0) { if(errno==EINTR) continue; perror("MsgReceive"); return NULL; }
        if(rcvid==0) { handle_pulse(&msg.pulse); continue; }
        if(info.srcmsglen>=2 && msg.type==_IO_CONNECT) {
            if(MsgReply(rcvid,EOK,NULL,0)<0) perror("connect reply");
            continue;
        }
        if(info.srcmsglen>=2 && msg.type<=_IO_MAX) {
            if(MsgError(rcvid,ENOSYS)<0) perror("MsgError");
            continue;
        }
        int status;
        if(info.srcmsglen<0 || (uint64_t)info.srcmsglen>sizeof msg.wire || info.msglen!=info.srcmsglen)
            status=EMS_BAD_SIZE;
        else status=ems_validate(msg.wire,(size_t)info.msglen,&h);
        pthread_mutex_lock(&state_lock);
        if(status==EMS_OK && h.seq<=last_seq[h.src_id]) status=EMS_REPLAY;
        if(status==EMS_OK && h.type==MSG_REGISTER_EVENT)
            status=register_event(rcvid,info.scoid,msg.wire+sizeof h);
        if(status==EMS_OK) {
            last_seq[h.src_id]=h.seq;
            ++counters.accepted;
            if(h.type==MSG_TELEMETRY_BATCH) {
                memcpy(&latest,msg.wire+sizeof h,sizeof latest);
                has_data=1;
                notify_subscribers();
            } else if(h.type==MSG_FETCH_LATEST && !has_data) status=EMS_NO_DATA;
        } else count_reject(status);
        reply.status=status;
        reply.has_data=has_data;
        reply.counters=counters;
        if(status==EMS_OK && h.type==MSG_FETCH_LATEST) reply.latest=latest;
        printf("[broker] worker=%u type=%u source=%u seq=%u status=%s\n",
               worker,h.type,h.src_id,h.seq,ems_status_name(status));
        pthread_mutex_unlock(&state_lock);
        if(MsgReply(rcvid,EOK,&reply,sizeof reply)<0) perror("MsgReply");
    }
}
int main(void) {
    pthread_mutexattr_t attr;
    int e=pthread_mutexattr_init(&attr);
    if(e) { fprintf(stderr,"mutexattr_init: %s\n",strerror(e)); return EXIT_FAILURE; }
    e=pthread_mutexattr_setprotocol(&attr,PTHREAD_PRIO_INHERIT);
    if(!e) e=pthread_mutex_init(&state_lock,&attr);
    pthread_mutexattr_destroy(&attr);
    if(e) { fprintf(stderr,"priority inheritance mutex: %s\n",strerror(e)); return EXIT_FAILURE; }
    attach=name_attach(NULL,BROKER_NAME,0);
    if(!attach) { perror("name_attach"); return EXIT_FAILURE; }
    setvbuf(stdout,NULL,_IOLBF,0);
    pthread_t threads[WORKERS];
    unsigned ids[WORKERS];
    for(unsigned i=0;i<WORKERS;i++) {
        ids[i]=i+1;
        e=pthread_create(&threads[i],NULL,receive_loop,&ids[i]);
        if(e) { fprintf(stderr,"pthread_create: %s\n",strerror(e)); return EXIT_FAILURE; }
    }
    printf("[broker] READY name=%s chid=%d workers=%d mutex=PTHREAD_PRIO_INHERIT\n",
           BROKER_NAME,attach->chid,WORKERS);
    for(int i=0;i<WORKERS;i++) pthread_join(threads[i],NULL);
    name_detach(attach,0);
    pthread_mutex_destroy(&state_lock);
    return EXIT_FAILURE;
}
