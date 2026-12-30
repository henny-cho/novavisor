// Arms a ~100 ms one-shot through NOVA_HVC_FN_TIMER_SET and waits in wfi for the injected vINTID 27.
// The vGIC is the delivery authority, so PPI 27 must be enabled at the emulated GICR before arming.

#include "demo_hvc.h"
#include "gic_el1.h"
#include "timer_el1.h"

#include <stdint.h>

extern char _demo_vectors[]; // common/irq_vectors.S

static volatile uint64_t g_irq_count;

void demo_irq(uint32_t intid) {
  (void)intid; // the timer's is the only one enabled
  ++g_irq_count;
}

int main(void) {
  __asm__ volatile("msr vbar_el1, %0" ::"r"(_demo_vectors));

  gicr_wake();
  gicr_enable(NOVA_TIMER_VINTID); // vINTID injected by NOVA_HVC_FN_TIMER_SET

  __asm__ volatile("msr daifclr, #2"); // unmask IRQ (vIRQ under HCR_EL2.IMO)

  if (hvc_timer_set(read_cntfrq() / 10) != 0) { // ~100 ms
    hvc_puts_lit("timer_set failed\n");
    return 1;
  }

  while (g_irq_count == 0) {
    __asm__ volatile("wfi");
  }

  hvc_puts_lit("timer_fired\n");
  return 0;
}
