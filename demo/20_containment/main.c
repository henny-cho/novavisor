// Debug and PMU state must read back as zero after the guest arms it; then a fault on the IVC page,
// which a VM off the config's ivc_page does not map, and which containment must never resume.

#include "demo_hvc.h"
#include "nova/abi/guest_layout.h"

#include <stdint.h>

int main(void) {
  uint64_t mdscr = 0;
  uint64_t pmcr  = 0;
  __asm__ volatile("msr mdscr_el1, %0" ::"r"(1UL << 15)); // MDE: would arm hardware breakpoints
  __asm__ volatile("msr pmcr_el0, %0" ::"r"(1UL));        // E: would start the shared counters
  __asm__ volatile("mrs %0, mdscr_el1" : "=r"(mdscr));
  __asm__ volatile("mrs %0, pmcr_el0" : "=r"(pmcr));
  if (mdscr == 0 && pmcr == 0) {
    hvc_puts_lit("containment: debug and pmu raz/wi\n");
  } else {
    hvc_puts_lit("containment: debug or pmu leaked\n");
  }
  *(volatile uint64_t*)NOVA_IVC_SHM_IPA = 0;
  hvc_puts_lit("containment: fault resumed\n");
  return 1;
}
