#include "protocol.h"
#include <string.h>
int ems_validate(const uint8_t *wire, size_t n, ems_header_t *h) {
    uint8_t copy[EMS_MAX_WIRE];
    uint32_t zero=0;
    if(n<sizeof *h || n>sizeof copy) return EMS_BAD_SIZE;
    memcpy(h,wire,sizeof *h);
    if(h->len!=n-sizeof *h) return EMS_BAD_SIZE;
    if(h->src_id!=SENSOR_ID && h->src_id!=CLIENT_ID) return EMS_BAD_SOURCE;
    if(h->type==MSG_TELEMETRY_BATCH && h->src_id==SENSOR_ID) {
        if(h->len!=sizeof(ems_batch_t)) return EMS_BAD_SIZE;
    } else if(h->type==MSG_FETCH_LATEST && h->src_id==CLIENT_ID) {
        if(h->len!=0) return EMS_BAD_SIZE;
    } else if(h->type==MSG_REGISTER_EVENT && h->src_id==CLIENT_ID) {
        if(h->len!=sizeof(struct sigevent)) return EMS_BAD_SIZE;
    } else return EMS_BAD_POLICY;
    if(h->token!=(h->src_id==SENSOR_ID?SENSOR_TOKEN:CLIENT_TOKEN)) return EMS_BAD_TOKEN;
    memcpy(copy,wire,n);
    memcpy(copy+offsetof(ems_header_t,crc32),&zero,sizeof zero);
    if(ems_crc32(copy,n)!=h->crc32) return EMS_BAD_CRC;
    return EMS_OK;
}
const char *ems_status_name(unsigned status) {
    static const char *names[]={"OK","BAD_SIZE","BAD_SOURCE","BAD_POLICY",
        "BAD_TOKEN","BAD_CRC","REPLAY","NO_DATA","NOT_READY"};
    return status<sizeof names/sizeof names[0]?names[status]:"UNKNOWN";
}
