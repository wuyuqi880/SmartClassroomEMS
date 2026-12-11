#include "protocol.h"
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdatomic.h>
#include <unistd.h>
#include <sched.h>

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
static atomic_int stopping, worker_failed;
static int quiet;
#define LOG(...) do { if (!quiet) printf(__VA_ARGS__); } while (0)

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
        LOG("[broker] event verification failed errno=%d\n",errno);
        return EMS_BAD_POLICY;
    }
    int slot=-1;
    for(int i=0;i<MAX_SUBSCRIBERS;i++) {
        if(subscribers[i].used && subscribers[i].scoid==scoid) {slot=i;break;}
        if(!subscribers[i].used && slot<0) slot=i;
    }
    if(slot<0) return EMS_NOT_READY;
    subscribers[slot]=(subscription_t){.used=1,.scoid=scoid,.rcvid=rcvid,.event=event};
    LOG("[broker] EVENT_REGISTERED scoid=%d\n",scoid);
    return EMS_OK;
}
/* Called with state_lock held: serialize registration, notification and disconnect. */
static void notify_subscribers(void) {
    for(int i=0;i<MAX_SUBSCRIBERS;i++) {
        subscription_t *s=&subscribers[i];
        if(!s->used) continue;
        if(MsgDeliverEvent(s->rcvid,&s->event)<0) {
            ++delivery_errors;
            LOG("[broker] EVENT_FAILED scoid=%d errno=%d errors=%u\n",
                   s->scoid,errno,delivery_errors);
            if(errno==ESRCH || errno==EBADF || errno==ENXIO || errno==EINVAL) s->used=0;
        } else {
            ++delivered;
            LOG("[broker] EVENT_DELIVERED scoid=%d total=%u\n",s->scoid,delivered);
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
        LOG("[broker] DISCONNECT scoid=%d subscriptions_cleared=%u total=%u\n",
               pulse->scoid,cleared,counters.disconnect);
        break;
    }
    case PULSE_ANOMALY:
        ++counters.anomaly;
        LOG("[broker] ANOMALY value=%d count=%u\n",pulse->value.sival_int,counters.anomaly);
        notify_subscribers();
        break;
    case PULSE_ALARM:
        ++counters.alarm;
        LOG("[broker] ALARM value=%d count=%u\n",pulse->value.sival_int,counters.alarm);
        notify_subscribers();
        break;
    default: break;
    }
    pthread_mutex_unlock(&state_lock);
}
static void *receive_loop(void *arg) {
    unsigned worker=*(unsigned *)arg;
    LOG("[broker] WORKER %u READY\n",worker);
    while(!atomic_load(&stopping)) {
        union { struct _pulse pulse; uint16_t type; uint8_t wire[EMS_MAX_WIRE]; } msg;
        struct _msg_info info;
        ems_header_t h={0};
        ems_reply_t reply={0};
        memset(&msg,0,sizeof msg);
        uint64_t timeout=500000000ULL;
        if(TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_RECEIVE,NULL,&timeout,NULL)<0) {
            perror("TimerTimeout"); break;
        }
        rcvid_t rcvid=MsgReceive(attach->chid,&msg,sizeof msg,&info);
        if(rcvid<0) {
            if(errno==EINTR || errno==ETIMEDOUT) continue;
            perror("MsgReceive"); break;
        }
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
        LOG("[broker] worker=%u type=%u source=%u seq=%u status=%s\n",
               worker,h.type,h.src_id,h.seq,ems_status_name(status));
        pthread_mutex_unlock(&state_lock);
        if(MsgReply(rcvid,EOK,&reply,sizeof reply)<0) perror("MsgReply");
    }
    if(!atomic_load(&stopping)) {
        atomic_store(&worker_failed,1);
        kill(getpid(),SIGTERM);
    }
    return NULL;
}
int main(int argc,char **argv) {
    if(argc>2 || (argc==2 && strcmp(argv[1],"--quiet"))) {
        fprintf(stderr,"Usage: %s [--quiet]\n",argv[0]); return EXIT_FAILURE;
    }
    quiet=argc==2;
    sigset_t signals;
    sigemptyset(&signals); sigaddset(&signals,SIGINT); sigaddset(&signals,SIGTERM);
    int sigerr=pthread_sigmask(SIG_BLOCK,&signals,NULL);
    if(sigerr) { fprintf(stderr,"pthread_sigmask: %s\n",strerror(sigerr)); return EXIT_FAILURE; }
    pthread_mutexattr_t attr;
    int e=pthread_mutexattr_init(&attr);
    if(e) { fprintf(stderr,"mutexattr_init: %s\n",strerror(e)); return EXIT_FAILURE; }
    e=pthread_mutexattr_setprotocol(&attr,PTHREAD_PRIO_INHERIT);
    if(!e) e=pthread_mutex_init(&state_lock,&attr);
    pthread_mutexattr_destroy(&attr);
    if(e) { fprintf(stderr,"priority inheritance mutex: %s\n",strerror(e)); return EXIT_FAILURE; }
    attach=name_attach(NULL,BROKER_NAME,0);
    if(!attach) { perror("name_attach"); pthread_mutex_destroy(&state_lock); return EXIT_FAILURE; }
    setvbuf(stdout,NULL,_IOLBF,0);
    pthread_t threads[WORKERS];
    unsigned ids[WORKERS];
    pthread_attr_t worker_attr;
    unsigned started=0;
    int attr_ok=0,signo=0;
    struct sched_param param={.sched_priority=10};
    e=pthread_attr_init(&worker_attr);
    if(!e) {
        attr_ok=1;
        e=pthread_attr_setinheritsched(&worker_attr,PTHREAD_EXPLICIT_SCHED);
    }
    if(!e) e=pthread_attr_setschedpolicy(&worker_attr,SCHED_FIFO);
    if(!e) e=pthread_attr_setschedparam(&worker_attr,&param);
    for(unsigned i=0;!e && i<WORKERS;i++) {
        ids[i]=i+1;
        e=pthread_create(&threads[i],&worker_attr,receive_loop,&ids[i]);
        if(!e) ++started;
    }
    if(attr_ok) pthread_attr_destroy(&worker_attr);
    if(e) fprintf(stderr,"worker setup: %s\n",strerror(e));
    else {
        printf("[broker] READY name=%s chid=%d workers=%d mutex=PTHREAD_PRIO_INHERIT\n",
               BROKER_NAME,attach->chid,WORKERS);
        e=sigwait(&signals,&signo);
        if(e) fprintf(stderr,"sigwait: %s\n",strerror(e));
    }
    atomic_store(&stopping,1);
    for(unsigned i=0;i<started;i++) {
        int join_error=pthread_join(threads[i],NULL);
        if(join_error) {
            fprintf(stderr,"worker join failed: %s; leaving resources for process exit\n",strerror(join_error));
            return EXIT_FAILURE;
        }
    }
    if(name_detach(attach,0)<0) { perror("name_detach"); e=EIO; }
    int destroy_error=pthread_mutex_destroy(&state_lock);
    if(destroy_error) {
        fprintf(stderr,"state mutex destroy: %s\n",strerror(destroy_error));
        e=destroy_error;
    }
    printf("[broker] STOPPED accepted=%u anomaly=%u alarm=%u disconnect=%u delivered=%u delivery_errors=%u\n",
           counters.accepted,counters.anomaly,counters.alarm,counters.disconnect,delivered,delivery_errors);
    return e || atomic_load(&worker_failed) ? EXIT_FAILURE : EXIT_SUCCESS;
}
