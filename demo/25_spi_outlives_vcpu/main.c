// A device interrupt belongs to the VM, not to the vCPU holding it. One pending on a vCPU that goes off is taken by the
// vCPU its route names, and one taken but not ended when its vCPU goes off comes again.
#include "demo_hvc.h"
#include "edu_el1.h"
#include "gic_el1.h"
#include "guest_psci.h"
#include "nova/arch/gicv3/regs.h"

#include <stdint.h>

extern char _demo_vectors[];
extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

static volatile uint32_t g_taken   = 0;
static volatile uint32_t g_abandon = 0; // the next one's handler turns its vCPU off

void demo_irq(uint32_t intid) {
  if (intid != NOVA_EDU_SPI) {
    return;
  }
  if (g_abandon) {
    g_abandon = 0;
    psci_cpu_off(); // the device still asserts, and no EOI follows
  }
  nova_edu_write32(NOVA_EDU_IRQ_ACK, nova_edu_read32(NOVA_EDU_IRQ_STATUS));
  nova_edu_publish();
  g_taken = g_taken + 1U;
}

static uint64_t ms_from_now(uint64_t ms) {
  uint64_t count;
  uint64_t hz;
  __asm__ volatile("isb\nmrs %0, cntvct_el0\nmrs %1, cntfrq_el0" : "=r"(count), "=r"(hz));
  return count + (hz / 1000U * ms);
}

static void wait_ms(uint64_t ms) {
  const uint64_t deadline = ms_from_now(ms);
  while (ms_from_now(0) < deadline) {
  }
}

static int taken_within(uint32_t expected, uint64_t ms) {
  const uint64_t deadline = ms_from_now(ms);
  while (g_taken != expected && ms_from_now(0) < deadline) {
  }
  return g_taken == expected;
}

static void route_spi(uint64_t vcpu) {
  *(volatile uint64_t*)(uintptr_t)(NOVA_GICD_IPA_BASE + NOVA_GICD_IROUTER + (8U * NOVA_EDU_SPI)) = vcpu;
}

static void cpu_interface_on(void) {
  __asm__ volatile("msr vbar_el1, %0" ::"r"(_demo_vectors));
  gicr_wake_at(my_vcpu());
  icc_init();
}

static void irq_unmask(void) {
  __asm__ volatile("msr daifclr, #2");
}

static int turn_on(uint64_t vcpu) {
  const uint64_t stack = (uint64_t)__stack_top - (vcpu * 0x10000U);
  return psci_cpu_on(vcpu, (uint64_t)_secondary_start, stack) == PSCI_SUCCESS;
}

static void wait_boot_vcpu_off(void) {
  while (psci_affinity_info(0) != PSCI_AFFINITY_OFF) {
    hvc_yield();
  }
}

// vCPU 1 stays on throughout; vCPU 0 comes back twice, the first time only to abandon the interrupt it takes.
static void outlive_boot_vcpu(void) {
  wait_boot_vcpu_off();
  irq_unmask();
  if (taken_within(1, 1000)) {
    hvc_puts_lit("spi: the pending one followed its route\n");
  } else {
    hvc_puts_lit("spi: the pending one was lost\n");
  }

  nova_edu_write32(NOVA_EDU_IRQ_RAISE, 1U);
  if (taken_within(2, 1000)) {
    hvc_puts_lit("spi: the next one arrived\n");
  } else {
    hvc_puts_lit("spi: the next one never came\n");
  }

  g_abandon = 1;
  route_spi(0);
  if (!turn_on(0)) {
    hvc_puts_lit("spi: CPU_ON refused\n");
  }
  while (g_abandon) {
    hvc_yield();
  }
  wait_boot_vcpu_off();
  if (!turn_on(0)) {
    hvc_puts_lit("spi: CPU_ON refused\n");
  }
  for (;;) {
    hvc_yield();
  }
}

void secondary_main(void) {
  cpu_interface_on();
  if (my_vcpu() == 1U) {
    outlive_boot_vcpu();
  }
  irq_unmask();
  if (g_abandon) {
    nova_edu_write32(NOVA_EDU_IRQ_RAISE, 1U);
    wait_ms(1000);
    hvc_puts_lit("spi: nothing came to abandon\n");
  }
  if (taken_within(3, 1000)) {
    hvc_puts_lit("spi: the abandoned one came again\n");
  } else {
    hvc_puts_lit("spi: the abandoned one was lost\n");
  }
  hvc_exit(0);
}

int main(void) {
  __asm__ volatile("msr daifset, #2");
  gicd_enable_group1();
  gicd_enable_spi(NOVA_EDU_SPI);
  cpu_interface_on();
  if (!turn_on(1)) {
    return 1;
  }
  nova_edu_write32(NOVA_EDU_IRQ_RAISE, 1U);
  wait_ms(200); // long enough to reach this vCPU's list register
  route_spi(1);
  psci_cpu_off();
  return 1;
}
