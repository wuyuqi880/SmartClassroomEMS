#define _POSIX_C_SOURCE 200809L
#include "sensors.h"
#include "telemetry.h"
#include "actuator.h"
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>

static sem_t gate;
static atomic_bool armed;
static int writer_status;
static SensorReading update;

void ems_phase5_gap(size_t index)
{
    if(index==0 && atomic_load(&armed)){
        sem_post(&gate);
        struct timespec pause={0,100000000L};
        while(nanosleep(&pause,&pause)<0 && errno==EINTR){}
    }
}
static int insert(SensorReading *r)
{
    unsigned flags=0;
    int e=sensor_process_reading(r,&flags);
    return e?e:sensor_data_buffer_insert(r);
}
static void *writer(void *arg)
{
    (void)arg;
    writer_status=insert(&update);
    return NULL;
}
int main(void)
{
    int result=1, module=0, act=0, started=0, semready=0;
    SensorReading snap[TOTAL_CLASSROOMS];
    ems_batch_t batch={0};
    pthread_t t;
    if(sensor_module_init())return 1;
    module=1;
    if(sem_init(&gate,0,0))goto cleanup;
    semready=1;
    for(size_t i=0;i<TOTAL_CLASSROOMS;i++){
        SensorReading r={0};
        r.building_id=(int)(i/ROOMS_PER_BUILDING)+1;
        r.room_id=(int)(i%ROOMS_PER_BUILDING)+1;
        r.occupancy=5;r.indoor_temperature=28;r.outdoor_temperature=32;
        if(insert(&r))goto cleanup;
        if(i==0)update=r;
    }
    update.indoor_temperature=30;
    atomic_store(&armed,true);
    if(pthread_create(&t,NULL,writer,NULL))goto cleanup;
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME,&limit);limit.tv_sec+=3;
    int wait_status;
    do {wait_status=sem_timedwait(&gate,&limit);}while(wait_status<0 && errno==EINTR);
    uint64_t start=now_ns();
    int read_status=wait_status?errno:sensor_data_buffer_get_latest_snapshot(snap);
    uint64_t end=now_ns();
    if(pthread_join(t,NULL)||writer_status||read_status)goto cleanup;
    atomic_store(&armed,false);
    if(sensor_build_telemetry_batch(snap,1,&batch))goto cleanup;
    uint32_t begin=batch.rooms[0].seq_begin,endseq=batch.rooms[0].seq_end;
    printf("mode=%d read_ms=%.3f begin=%u end=%u torn=%d\n",SENSOR_SYNC_MODE,(end-start)/1e6,begin,endseq,begin!=endseq);
    if(actuator_init(LOCK_PI_MUTEX))goto cleanup;
    act=1;
    if(actuator_start())goto cleanup;
    started=1;
    uint64_t release=now_ns();
    if(actuator_submit_batch(&batch,release)||actuator_wait(release))goto cleanup;
    uint8_t lamp=0,ac=0;
    actuator_relay(1,&lamp,&ac);
    printf("room1 lamp=%u ac=%u retained_temp_mc=%d\n",lamp,ac,batch.rooms[0].room_temp_mc);
#if SENSOR_SYNC_MODE==0
    result=(begin==endseq||lamp||ac);
#else
    result=(begin!=endseq||!lamp||!ac);
#endif
    puts(result?"FAIL controlled interleave":"PASS controlled interleave and relay behavior");
cleanup:
    if(started)actuator_stop();
    if(act)actuator_destroy();
    if(semready)sem_destroy(&gate);
    if(module)sensor_module_shutdown();
    return result;
}
