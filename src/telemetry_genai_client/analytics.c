#include "analytics.h"
#include <errno.h>
#include <math.h>
int analytics_compute(const ems_batch_t *batch, double lamp_w, int fixed_active,
                      analytics_sample_t *out) {
    if (!batch || !out || !isfinite(lamp_w) || lamp_w < 0) return EINVAL;
    analytics_sample_t a = {0};
    double sum = 0;
    for (unsigned i=0; i<ROOM_COUNT; ++i) {
        const ems_room_t *r = &batch->rooms[i];
        if (r->room_id != i+1 || r->seq_begin != r->seq_end ||
            (r->seq_begin & 1U)) {
            ++a.inconsistent; continue;
        }
        if (r->timestamp_ns == 0 || r->reserved != 0 ||
            r->room_temp_mc < 10000 || r->room_temp_mc > 40000 ||
            r->outdoor_temp_mc < -10000 || r->outdoor_temp_mc > 50000 ||
            r->occupied > 1 || r->lamp_on > 1 || r->ac_on > 1) {
            ++a.invalid; continue;
        }
        double temp = r->room_temp_mc/1000.0;
        double delta = r->outdoor_temp_mc/1000.0-temp;
        double ac_w = 80.0*(delta > 0 ? delta : 0);
        ++a.valid; sum += temp;
        a.occupied += r->occupied; a.lamps += r->lamp_on; a.ac += r->ac_on;
        a.actual_w += lamp_w*r->lamp_on + ac_w*r->ac_on;
        if (fixed_active) a.fixed_w += lamp_w + ac_w;
    }
    a.mean_c = a.valid ? sum/a.valid : 0;
    *out = a;
    return 0;
}
