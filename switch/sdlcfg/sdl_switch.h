/* Forced into every SDL file: what newlib lacks. Thread priorities are left to the core placement in switch/src. */
#pragma once
#include <pthread.h>
#include <sched.h>
static inline int pthread_getschedparam(pthread_t t, int* p, struct sched_param* s) { (void)t; *p = 0; s->sched_priority = 0; return 0; }
static inline int pthread_setschedparam(pthread_t t, int p, const struct sched_param* s) { (void)t; (void)p; (void)s; return 0; }
static inline int sched_get_priority_min(int p) { (void)p; return 0; }
static inline int sched_get_priority_max(int p) { (void)p; return 0; }
