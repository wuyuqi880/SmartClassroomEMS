#define _QNX_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "analytics.h"
#include "simulation_time.h"
#include "fault_injector.h"
#include <sys/dispatch.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>

typedef struct {
    pthread_mutex_t lock;
    atomic_bool stop;
    atomic_bool failed;
    ems_reply_t latest;
    int have;
    char json[4096];
    int json_ready;
    const char *host;
    unsigned port;
    double lamp_w;
    int relay_ready;
    unsigned load_cycles;
} app_t;
static volatile sig_atomic_t interrupted;
static void on_signal(int sig) { (void)sig; interrupted=1; }

static int request(int coid, uint16_t type, uint32_t *next,
                   const void *payload, uint32_t len, ems_reply_t *reply) {
    if (!*next) { errno=EOVERFLOW; return -1; }
    uint8_t wire[EMS_MAX_WIRE];
    uint32_t seq=(*next)++;
    size_t n=ems_encode(wire,type,CLIENT_ID,CLIENT_TOKEN,seq,payload,len);
    if (!n) { errno=EINVAL; return -1; }
    uint64_t timeout=3000000000ULL;
    if (TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_SEND|_NTO_TIMEOUT_REPLY,
                     NULL,&timeout,NULL)<0) return -1;
    memset(reply,0,sizeof *reply);
    return MsgSend(coid,wire,n,reply,sizeof *reply);
}

static void mark_no_data(app_t *a) {
    if (!pthread_mutex_lock(&a->lock)) {
        a->have=0; a->json_ready=0;
        pthread_mutex_unlock(&a->lock);
    }
}
static int fetch(app_t *a,int coid,uint32_t *next) {
    ems_reply_t reply;
    if(request(coid,MSG_FETCH_LATEST,next,NULL,0,&reply)<0) {
        perror("fetch"); return -1;
    }
    if(reply.status!=EMS_OK || !reply.has_data) {
        if(reply.status==EMS_NO_DATA || (reply.status==EMS_OK && !reply.has_data)) {
            mark_no_data(a); return 0;
        }
        fprintf(stderr,"fetch status=%u (sequence may need operator correction)\n",reply.status);
        if(reply.status==EMS_REPLAY) {
            fputs("Replay rejected: stop client and use a fresh broker or a correct --first-seq.\n",stderr);
            atomic_store(&a->failed,true);
            atomic_store(&a->stop,true);
            errno=EPROTO;
        }
        return -1;
    }
    int rc=pthread_mutex_lock(&a->lock);
    if(rc){errno=rc;return -1;}
    a->latest=reply; a->have=1;
    rc=pthread_mutex_unlock(&a->lock);
    if(rc){errno=rc;return -1;}
    return 0;
}
static void *aggregate_worker(void *arg) {
    app_t *a=arg;
    uint64_t last=0, epoch=0, deadline=monotonic_ns();
    double actual_kwh=0,fixed_kwh=0,covered_sim_seconds=0;
    double prev_actual=0,prev_fixed=0;
    int prev_complete=0;
    while(!atomic_load(&a->stop) && deadline) {
        ems_reply_t snapshot;
        int have=0;
        if(pthread_mutex_lock(&a->lock)) break;
        have=a->have;
        if(have) snapshot=a->latest;
        if(pthread_mutex_unlock(&a->lock)) break;
        uint64_t now=monotonic_ns();
        if(!now) break;
        if(have) {
            for(unsigned i=0;i<ROOM_COUNT;++i) {
                ems_room_t *r=&snapshot.latest.rooms[i];
                if(!r->timestamp_ns || r->timestamp_ns>now ||
                   now-r->timestamp_ns>EMS_ROOM_MAX_AGE_NS) r->reserved|=1U;
            }
            analytics_sample_t s;
            if(!epoch) epoch=now;
            double sim_seconds=ems_sim_seconds(epoch,now);
            if(!analytics_compute(&snapshot.latest,a->lamp_w,1,&s)) {
                int complete=(s.valid==ROOM_COUNT && a->relay_ready);
                if(complete && prev_complete && last && now>=last && now-last<=2000000000ULL) {
                    double dt=sim_seconds-ems_sim_seconds(epoch,last);
                    actual_kwh+=prev_actual*dt/3600000.0;
                    fixed_kwh+=prev_fixed*ems_fixed_active_seconds(ems_sim_seconds(epoch,last),sim_seconds)/3600000.0;
                    covered_sim_seconds+=dt;
                }
                prev_complete=complete;
                prev_actual=s.actual_w; prev_fixed=s.fixed_w; last=now;
                char temp[64], actual[64], fixed[64], saving[64], json[4096];
                if(s.valid) snprintf(temp,sizeof temp,"%.3f",s.mean_c); else strcpy(temp,"null");
                if(a->relay_ready && covered_sim_seconds>0) {
                    snprintf(actual,sizeof actual,"%.8f",actual_kwh);
                    snprintf(fixed,sizeof fixed,"%.8f",fixed_kwh);
                } else { strcpy(actual,"null"); strcpy(fixed,"null"); }
                if(a->relay_ready && fixed_kwh>0)
                    snprintf(saving,sizeof saving,"%.3f",100.0*(fixed_kwh-actual_kwh)/fixed_kwh);
                else strcpy(saving,"null");
                int n=snprintf(json,sizeof json,
                   "{\"timestamp_ns\":%" PRIu64 ",\"total_rooms\":%u,"
                   "\"valid_rooms\":%u,\"invalid_rooms\":%u,\"inconsistent_records\":%u,"
                   "\"occupied_rooms\":%u,\"average_temperature_c\":%s,"
                   "\"active_ac\":%u,\"active_lamps\":%u,\"anomaly_count\":%u,\"alarm_count\":%u,"
                   "\"relay_states_confirmed\":%s,\"complete_energy_interval\":%s,"
                   "\"simulated_minute\":%.3f,\"energy_coverage_sim_seconds\":%.3f,\"lamp_w_assumption\":%.3f,\"energy_kwh\":%s,\"fixed_energy_kwh\":%s,"
                   "\"energy_saving_percent\":%s}",
                   now,ROOM_COUNT,s.valid,s.invalid,s.inconsistent,s.occupied,temp,s.ac,s.lamps,
                   snapshot.counters.anomaly,snapshot.counters.alarm,
                   a->relay_ready?"true":"false",complete?"true":"false",
                   sim_seconds/60.0,covered_sim_seconds,a->lamp_w,actual,fixed,saving);
                if(n>0 && (size_t)n<sizeof json) {
                    if(pthread_mutex_lock(&a->lock)) break;
                    if(a->have) { memcpy(a->json,json,(size_t)n+1); a->json_ready=1; }
                    if(pthread_mutex_unlock(&a->lock)) break;
                    printf("[analytics] %s\n",json);
                }
            }
        } else { prev_complete=0; last=0; }
        deadline+=1000000000ULL;
        if(deadline<now) deadline=now+1000000000ULL;
        sleep_period_until(deadline);
    }
    return NULL;
}
static void *udp_worker(void *arg) {
    app_t *a=arg;
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0){perror("socket");atomic_store(&a->failed,true);atomic_store(&a->stop,true);return NULL;}
    int flags=fcntl(fd,F_GETFL,0);
    if(flags<0 || fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0) {
        perror("fcntl socket");close(fd);atomic_store(&a->failed,true);atomic_store(&a->stop,true);return NULL;
    }
    struct sockaddr_in dest={0};
    dest.sin_family=AF_INET;dest.sin_port=htons((uint16_t)a->port);
    if(inet_pton(AF_INET,a->host,&dest.sin_addr)!=1) {
        fprintf(stderr,"invalid host IPv4\n");close(fd);atomic_store(&a->failed,true);atomic_store(&a->stop,true);return NULL;
    }
    uint64_t deadline=monotonic_ns();
    while(!atomic_load(&a->stop) && deadline) {
        char json[4096];int ready=0;
        if(pthread_mutex_lock(&a->lock)) break;
        ready=a->json_ready;
        if(ready) memcpy(json,a->json,sizeof json);
        if(pthread_mutex_unlock(&a->lock)) break;
        if(ready) {
            size_t len=strlen(json);
            ssize_t n=sendto(fd,json,len,0,(struct sockaddr*)&dest,sizeof dest);
            if(n!=(ssize_t)len) perror("sendto");
            else printf("[udp] sent %zd bytes to %s:%u\n",n,a->host,a->port);
        }
        deadline+=5000000000ULL;
        /* Sleep in short increments for responsive shutdown. */
        while(!atomic_load(&a->stop)) {
            uint64_t now=monotonic_ns();
            if(!now || now>=deadline) break;
            sleep_period_until(deadline-now>100000000ULL?now+100000000ULL:deadline);
        }
        uint64_t now=monotonic_ns();
        if(now>deadline+5000000000ULL) deadline=now;
    }
    close(fd);return NULL;
}
static void *app_cpu_load(void *arg) {
    app_t *a=arg;
    cpu_load_args_t load={.stop=&a->stop,.cycles=a->load_cycles};
    return cpu_load_worker(&load);
}
static int start_worker(pthread_t *t,void *(*fn)(void*),void *arg,int priority,const char *name) {
    pthread_attr_t attr; struct sched_param sp={.sched_priority=priority};
    int rc=pthread_attr_init(&attr); if(rc) return rc;
    if(!(rc=pthread_attr_setinheritsched(&attr,PTHREAD_EXPLICIT_SCHED)) &&
       !(rc=pthread_attr_setschedpolicy(&attr,SCHED_FIFO)) &&
       !(rc=pthread_attr_setschedparam(&attr,&sp)))
        rc=pthread_create(t,&attr,fn,arg);
    pthread_attr_destroy(&attr);
    if(rc) { fprintf(stderr,"%s FIFO create failed: %d\n",name,rc); return rc; }
    int policy=0;
    rc=pthread_getschedparam(*t,&policy,&sp);
    if(!rc && policy==SCHED_FIFO && sp.sched_priority==priority)
        printf("[%s] actual policy=%d priority=%d (FIFO=%d)\n",name,policy,sp.sched_priority,SCHED_FIFO);
    else {
        fprintf(stderr,"%s scheduling verification failed: %d\n",name,rc);
        app_t *app=arg;
        atomic_store(&app->failed,true);
        atomic_store(&app->stop,true);
    }
    return 0;
}
static int parse_u32(const char *s,uint32_t *v) {
    char *end; errno=0;
    if(!s || !*s || *s=='-') return -1;
    unsigned long long n=strtoull(s,&end,10);
    if(errno || *end || n==0 || n>UINT32_MAX) return -1;
    *v=(uint32_t)n;return 0;
}
int main(int argc,char **argv) {
    app_t a={.host="10.0.2.2",.port=5005,.lamp_w=40.0,.load_cycles=300};
    uint32_t next=1;int load=0;
    atomic_init(&a.stop,false);
    atomic_init(&a.failed,false);
    for(int i=1;i<argc;++i) {
        if(!strcmp(argv[i],"--host") && i+1<argc) a.host=argv[++i];
        else if(!strcmp(argv[i],"--port") && i+1<argc) {
            uint32_t p;if(parse_u32(argv[++i],&p)||p>65535) return 2;a.port=p;
        } else if(!strcmp(argv[i],"--first-seq") && i+1<argc) {
            if(parse_u32(argv[++i],&next)) return 2;
        } else if(!strcmp(argv[i],"--lamp-w") && i+1<argc) {
            char *end; a.lamp_w=strtod(argv[++i],&end);
            if(*end || !isfinite(a.lamp_w) || a.lamp_w<0 || a.lamp_w>100000) return 2;
        } else if(!strcmp(argv[i],"--relay-ready")) a.relay_ready=1;
        else if(!strcmp(argv[i],"--cpu-load")) load=1;
        else if(!strcmp(argv[i],"--load-cycles") && i+1<argc) {
            uint32_t cycles;
            if(parse_u32(argv[++i],&cycles) || cycles>1500) return 2;
            a.load_cycles=cycles;load=1;
        }
        else if(!strcmp(argv[i],"--contention-test")) return contention_selftest()?1:0;
        else {fprintf(stderr,"usage: %s [--host IPv4] [--port N] [--first-seq N] [--lamp-w W] [--relay-ready] [--cpu-load] [--load-cycles N] [--contention-test]\n",argv[0]);return 2;}
    }
    setvbuf(stdout,NULL,_IOLBF,0);
    struct sigaction sa={0};sa.sa_handler=on_signal;sigemptyset(&sa.sa_mask);
    if(sigaction(SIGINT,&sa,NULL)||sigaction(SIGTERM,&sa,NULL)) {perror("sigaction");return 1;}
    struct sched_param event_sched={.sched_priority=20};
    int event_policy=0;
    int event_rc=pthread_setschedparam(pthread_self(),SCHED_FIFO,&event_sched);
    if(!event_rc) event_rc=pthread_getschedparam(pthread_self(),&event_policy,&event_sched);
    if(event_rc || event_policy!=SCHED_FIFO || event_sched.sched_priority!=20) {
        fputs("Analytics IPC event loop requires SCHED_FIFO priority 20\n",stderr);
        return 1;
    }
    puts("[ipc] actual FIFO priority 20");
    pthread_mutexattr_t ma;
    int rc=pthread_mutexattr_init(&ma);if(rc)return 1;
    rc=pthread_mutexattr_setprotocol(&ma,PTHREAD_PRIO_INHERIT);
    if(!rc) rc=pthread_mutex_init(&a.lock,&ma);
    pthread_mutexattr_destroy(&ma);if(rc){fprintf(stderr,"mutex init: %d\n",rc);return 1;}
    pthread_t agg,udp,cpu;int ag=0,ud=0,cp=0,result=0;
    if(start_worker(&agg,aggregate_worker,&a,20,"aggregator")) {result=1;goto cleanup;} ag=1;
    if(start_worker(&udp,udp_worker,&a,10,"udp")) {result=1;goto cleanup;} ud=1;
    if(load) {
        if(start_worker(&cpu,app_cpu_load,&a,30,"fault-load")) {result=1;goto cleanup;} cp=1;
    }
    int chid=ChannelCreate(0);
    if(chid<0){perror("ChannelCreate");result=1;goto cleanup;}
    int pulse_coid=ConnectAttach(0,0,chid,_NTO_SIDE_CHANNEL,0);
    if(pulse_coid<0){perror("ConnectAttach");ChannelDestroy(chid);result=1;goto cleanup;}
    while(!interrupted && !atomic_load(&a.stop) && next) {
        int coid=name_open(BROKER_NAME,0), registered=0;
        struct sigevent event;
        if(coid<0) {
            perror("name_open");sleep_period_until(monotonic_ns()+1000000000ULL);continue;
        }
        printf("[ipc] connected to %s\n",BROKER_NAME);
        memset(&event,0,sizeof event);
        SIGEV_PULSE_INIT(&event,pulse_coid,SIGEV_PULSE_PRIO_INHERIT,PULSE_DATA_READY,42);
        ems_reply_t reply;
        if(MsgRegisterEvent(&event,coid)<0) perror("MsgRegisterEvent");
        else {
            registered=1;
            if(request(coid,MSG_REGISTER_EVENT,&next,&event,sizeof event,&reply)<0)
                perror("register request");
            else if(reply.status!=EMS_OK) {
                fprintf(stderr,"register status=%u\n",reply.status);
                if(reply.status==EMS_REPLAY) {
                    fputs("Replay rejected: restart with correct --first-seq or fresh broker.\n",stderr);
                    result=1; atomic_store(&a.stop,true);
                }
            }
            else {
                puts("[ipc] event registration successful");
                if(!fetch(&a,coid,&next)) {
                    while(!interrupted && !atomic_load(&a.stop) && next) {
                        struct _pulse pulse;uint64_t timeout=1000000000ULL;
                        if(TimerTimeout(CLOCK_MONOTONIC,_NTO_TIMEOUT_RECEIVE,NULL,&timeout,NULL)<0) break;
                        int n=MsgReceivePulse(chid,&pulse,sizeof pulse,NULL);
                        if(n<0 && errno!=ETIMEDOUT && errno!=EINTR) break;
                        if(interrupted || atomic_load(&a.stop)) break;
                        if(n>=0 && (pulse.code!=PULSE_DATA_READY || pulse.value.sival_int!=42)) continue;
                        if(fetch(&a,coid,&next)<0) break;
                    }
                }
            }
        }
        if(registered && MsgUnregisterEvent(&event)<0) perror("MsgUnregisterEvent");
        name_close(coid);mark_no_data(&a);
        if(!interrupted && !atomic_load(&a.stop)) sleep_period_until(monotonic_ns()+1000000000ULL);
    }
    ConnectDetach(pulse_coid);ChannelDestroy(chid);
    if(!next){fprintf(stderr,"request sequence exhausted\n");result=1;}
cleanup:
    atomic_store(&a.stop,true);
    int join_failed=0;
    if(cp && pthread_join(cpu,NULL)) join_failed=1;
    if(ud && pthread_join(udp,NULL)) join_failed=1;
    if(ag && pthread_join(agg,NULL)) join_failed=1;
    if(join_failed) {fputs("worker join failed\n",stderr);return 1;}
    if(pthread_mutex_destroy(&a.lock)) result=1;
    puts("[analytics] stopped");
    return result || atomic_load(&a.failed);
}
