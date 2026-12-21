#pragma once
// Time per compiler stage, summed over all compiles (prime3 measurement, build 34). Only with UAM_PHASE_TIMING.
#include <stdint.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { UAM_T_PARSE, UAM_T_LINK, UAM_T_ST_LINK, UAM_T_TGSI, UAM_T_FROM_TGSI, UAM_T_SSA, UAM_T_OPT_SSA, UAM_T_RA,
       UAM_T_POST_RA, UAM_T_EMIT, UAM_T_TOTAL, UAM_T_COUNT };
extern uint64_t uam_phase_ns[UAM_T_COUNT];
#ifdef __cplusplus
}
#endif
static inline uint64_t uam_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#ifdef UAM_PHASE_TIMING
#define UAM_TIME(phase, stmt) do { const uint64_t uam_t0_ = uam_now_ns(); stmt; uam_phase_ns[phase] += uam_now_ns() - uam_t0_; } while (0)
#else
#define UAM_TIME(phase, stmt) do { stmt; } while (0)
#endif
