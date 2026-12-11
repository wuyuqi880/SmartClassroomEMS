#ifndef EMS_SIM_TIME_H
#define EMS_SIM_TIME_H
#include <stdint.h>
/* One 100 ms wall-time interval represents one simulated minute.
   Independent of OS local time; day 0 is Monday 00:00. */
#define EMS_SIM_SCALE 600.0
#define EMS_ROOM_MAX_AGE_NS UINT64_C(3000000000)
static inline double ems_sim_seconds(uint64_t epoch_ns, uint64_t now_ns) {
    return now_ns >= epoch_ns ? (double)(now_ns - epoch_ns) / 1e9 * EMS_SIM_SCALE : 0.0;
}
static inline double ems_fixed_active_seconds(double start, double end) {
    double active = 0.0;
    if (start < 0.0 || end <= start) return 0.0;
    while (start < end) {
        uint64_t day = (uint64_t)(start / 86400.0);
        double base = (double)day * 86400.0;
        double limit = base + 86400.0;
        if (limit > end) limit = end;
        if (day % 7U < 5U) {
            double lo = start > base + 25200.0 ? start : base + 25200.0;
            double hi = limit < base + 64800.0 ? limit : base + 64800.0;
            if (hi > lo) active += hi - lo;
        }
        if (limit <= start) break;
        start = limit;
    }
    return active;
}
#endif
