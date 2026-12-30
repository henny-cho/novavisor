// The boot vCPU goes off and its sibling turns it back on. The VM never stopped, so a DMA fault after that is still
// charged to the instance the device is attached to, and resets it.
#include "demo_hvc.h"
#include "edu_el1.h"
#include "gic_el1.h"
#include "guest_psci.h"

#include <stdint.h>

// The IVC page is not restored by a reset, so it counts the boots.
#define RUN_COUNT (*(volatile uint64_t*)(NOVA_IVC_SHM_IPA + 0xFC8))

extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

static void turn_on(uint64_t vcpu) {
  const uint64_t stack = (uint64_t)__stack_top - (vcpu * 0x10000U);
  if (psci_cpu_on(vcpu, (uint64_t)_secondary_start, stack) != PSCI_SUCCESS) {
    hvc_puts_lit("fault: CPU_ON refused\n");
  }
}

void secondary_main(void) {
  if (my_vcpu() == 1U) {
    while (psci_affinity_info(0) != PSCI_AFFINITY_OFF) {
      hvc_yield();
    }
    turn_on(0);
    for (;;) {
      hvc_yield();
    }
  }
  hvc_puts_lit("fault: boot vCPU is back, submitting a DMA outside the VM\n");
  nova_edu_submit_dma(NOVA_EDU_INTERNAL_BUFFER, NOVA_GUEST_IPA_BASE + NOVA_GUEST_IPA_SIZE, sizeof(uint64_t),
                      NOVA_EDU_DMA_TO_PCI);
  for (;;) {
    hvc_yield();
  }
}

int main(void) {
  if (++RUN_COUNT > 1U) {
    hvc_puts_lit("fault: the VM was reset\n");
    return 0;
  }
  turn_on(1);
  psci_cpu_off();
  return 1;
}
