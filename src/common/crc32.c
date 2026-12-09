#include "protocol.h"
#include <string.h>
uint32_t ems_crc32(const void *data, size_t size) {
    const uint8_t *p=data;
    uint32_t crc=UINT32_C(0xffffffff);
    while(size--) {
        crc ^= *p++;
        for(int i=0;i<8;i++)
            crc=(crc>>1)^((crc&1)?UINT32_C(0xedb88320):0);
    }
    return crc^UINT32_C(0xffffffff);
}
size_t ems_encode(uint8_t *wire, uint16_t type, uint16_t source,
                  uint32_t token, uint32_t seq, const void *payload, uint32_t len) {
    ems_header_t h={type,source,token,seq,len,0};
    if(len>EMS_MAX_PAYLOAD || (len && !payload)) return 0;
    memcpy(wire,&h,sizeof h);
    if(len) memcpy(wire+sizeof h,payload,len);
    h.crc32=ems_crc32(wire,sizeof h+len);
    memcpy(wire,&h,sizeof h);
    return sizeof h+len;
}
