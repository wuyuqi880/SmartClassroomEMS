#include "../src/telemetry_genai_client/analytics.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void) {
    ems_batch_t b={0};analytics_sample_t a;
    for(unsigned i=0;i<ROOM_COUNT;++i)
        b.rooms[i]=(ems_room_t){.timestamp_ns=100,.room_id=i+1,.seq_begin=2,.seq_end=2,
            .room_temp_mc=25000,.outdoor_temp_mc=32000,.occupied=1,.lamp_on=1,.ac_on=1};
    CHECK(!analytics_compute(&b,40,1,&a));
    CHECK(a.valid==15 && a.occupied==15 && a.ac==15 && a.lamps==15);
    CHECK(fabs(a.mean_c-25)<0.0001 && fabs(a.actual_w-9000)<0.001 && fabs(a.fixed_w-9000)<0.001);
    b.rooms[0].reserved=1;b.rooms[1].seq_end=4;b.rooms[2].timestamp_ns=0;
    CHECK(!analytics_compute(&b,40,0,&a));
    CHECK(a.valid==12 && a.invalid==2 && a.inconsistent==1 && a.fixed_w==0);
    CHECK(fabs(a.actual_w-7200)<0.001);
    b.rooms[3].outdoor_temp_mc=20000;
    CHECK(!analytics_compute(&b,40,1,&a));
    CHECK(fabs(a.actual_w-6640)<0.001);
    CHECK(analytics_compute(&b,-1,1,&a)!=0);
    puts("PASS analytics mock-data assertions (not measured energy)");
    return 0;
}
