// VM 0 makes core 1 work for it without pause, in two ways: a doorbell to a VM there, which takes an ivc_peers
// entry, and a sibling vCPU's interrupt switched on and off, which takes nothing. VM 2 must keep its core.
#include "demo_hvc.h"
#include "flood_shm.h"
#include "gic_el1.h"
#include "guest_psci.h"
#include "timer_el1.h"

#include <stdint.h>

#define NEIGHBOR_VM  2
#define SIBLING_PPI  20U
#define WINDOW_MS    50U
#define ROUNDS       10U
#define KEPT_PERCENT 40U // about 75 with a bound on what a core gives to others

extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

static volatile uint32_t g_refused = 0;

void secondary_main(void) {
  for (;;) {
    __asm__ volatile("wfi");
  }
}

static void nothing(void) {
}

static void doorbell(void) {
  if (hvc_ivc_doorbell(NEIGHBOR_VM) != 0) {
    g_refused = 1;
  }
}

static void enable_on_off(void) {
  *gic_reg32(gicr_frame(1) + NOVA_GICR_ISENABLER0) = 1U << SIBLING_PPI;
  *gic_reg32(gicr_frame(1) + NOVA_GICR_ICENABLER0) = 1U << SIBLING_PPI;
}

// How far the neighbor counts while this vCPU repeats `flood`.
static uint64_t counted_during(void (*flood)(void)) {
  const uint64_t until  = read_cntvct() + (read_cntfrq() * WINDOW_MS / 1000U);
  const uint64_t before = *NEIGHBOR_COUNT;
  while (read_cntvct() < until) {
    flood();
  }
  return *NEIGHBOR_COUNT - before;
}

// Alternate short windows with and without the flood, so that a busy host slows both alike.
static void compare(void (*flood)(void)) {
  uint64_t alone   = 0;
  uint64_t flooded = 0;
  for (uint32_t round = 0; round < ROUNDS; ++round) {
    alone += counted_during(nothing);
    flooded += counted_during(flood);
  }
  const uint64_t percent = flooded * 100U / alone;
  if (percent > KEPT_PERCENT) {
    hvc_puts_lit("neighbor kept ");
  } else {
    hvc_puts_lit("neighbor starved ");
  }
  hvc_put_dec(percent);
  hvc_puts_lit("%\n");
}

int main(void) {
  if (psci_cpu_on(1, (uint64_t)_secondary_start, (uint64_t)__stack_top - 0x10000U) != PSCI_SUCCESS ||
      hvc_vm_start(NEIGHBOR_VM) != 0) {
    return 1;
  }
  while (*NEIGHBOR_COUNT == 0) {
  }
  hvc_puts_lit("flood: doorbell, ");
  compare(doorbell);
  hvc_puts_lit("flood: enable on/off, ");
  compare(enable_on_off);
  return g_refused ? 1 : 0;
}
