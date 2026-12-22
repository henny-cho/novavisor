// The virtual counter as a guest reads it, and a busy-wait on it.

#ifndef NOVAVISOR_DEMO_TIMER_EL1_H
#define NOVAVISOR_DEMO_TIMER_EL1_H

#include <stdint.h>

static inline uint64_t read_cntfrq(void) {
  uint64_t v;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
  return v;
}

static inline uint64_t read_cntvct(void) {
  uint64_t v;
  __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
  return v;
}

// Holds the core: no trap, no yield, no wfi.
static inline void spin_ms(uint64_t ms) {
  const uint64_t until = read_cntvct() + read_cntfrq() * ms / 1000;
  while (read_cntvct() < until) {
  }
}

#endif // NOVAVISOR_DEMO_TIMER_EL1_H
