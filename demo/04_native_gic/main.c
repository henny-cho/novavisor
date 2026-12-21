// Boots as an unmodified OS would, with no paravirtual service beyond PUTS/EXIT: trapped GICD/GICR MMIO, the
// ICV CPU interface, and an untrapped CNTV timer that the handler re-arms.
// After five ticks it turns off what it turned on: a deliverable source makes wfi a NOP, so the idle loop would spin.

#include "demo_hvc.h"
#include "gic_el1.h"

#include <stdint.h>

#define VTIMER_INTID NOVA_TIMER_VINTID
#define TICKS        5

extern char       _demo_vectors[]; // vectors.S
volatile uint64_t g_tick = 0;      // bumped by the IRQ handler

static inline uint64_t read_cntfrq(void) {
  uint64_t v;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
  return v;
}

// Arm the virtual timer ~8 ms out (frequency / 128). Writing CTL=ENABLE
// also clears IMASK, which the hypervisor sets when it forwards an
// expiry of this level-triggered timer.
static inline void cntv_arm(void) {
  uint64_t v = read_cntfrq() >> 7;
  __asm__ volatile("msr cntv_tval_el0, %0" ::"r"(v));
  v = 1; // ENABLE
  __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(v));
  __asm__ volatile("isb");
}

static inline void cntv_disarm(void) {
  const uint64_t off = 0;
  __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(off));
  __asm__ volatile("isb");
}

// Called from vectors.S with the vINTID already acked. Re-arming is a
// decision, not a reflex: a handler that always re-arms is never last.
void demo_irq(uint32_t intid) {
  (void)intid;
  g_tick = g_tick + 1;
  if (g_tick < TICKS) {
    cntv_arm();
  } else {
    cntv_disarm();
  }
}

int main(void) {
  __asm__ volatile("msr vbar_el1, %0" ::"r"(_demo_vectors));

  gicd_enable_group1();
  gicr_wake();
  gicr_enable(VTIMER_INTID);
  icc_init();

  __asm__ volatile("msr daifclr, #2"); // unmask IRQ

  cntv_arm();

  uint64_t seen = 0;
  while (seen < TICKS) {
    while (g_tick == seen) {
      __asm__ volatile("wfi");
    }
    seen = g_tick;
    // One PUTS per line: unserved (minimal), each call is a rate-limited EL2 report, and the whole
    // run must stay within one window's budget for the EXIT report to show.
    char line[]            = "native tick 0\n";
    line[sizeof(line) - 3] = (char)('0' + seen);
    hvc_puts(line, sizeof(line) - 1);
  }
  // The timer stopped itself on the last tick; close the gate too.
  gicr_disable(VTIMER_INTID);
  return 0;
}
