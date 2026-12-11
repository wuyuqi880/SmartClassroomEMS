#ifndef EMS_ANALYTICS_H
#define EMS_ANALYTICS_H
#include "protocol.h"
#include <stddef.h>
typedef struct {
    unsigned valid, invalid, inconsistent, occupied, lamps, ac;
    double mean_c, actual_w, fixed_w;
} analytics_sample_t;
int analytics_compute(const ems_batch_t *batch, double lamp_w, int fixed_active,
                      analytics_sample_t *out);
#endif
