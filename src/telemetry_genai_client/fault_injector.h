#ifndef EMS_FAULT_INJECTOR_H
#define EMS_FAULT_INJECTOR_H
#include <stdatomic.h>
#include <stdint.h>
uint64_t monotonic_ns(void);
void sleep_period_until(uint64_t deadline_ns);
void *cpu_load_worker(void *arg);
int contention_selftest(void);
#endif
