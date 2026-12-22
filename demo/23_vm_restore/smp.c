// Two-vCPU guest that reboots itself while one of its cores is restoring another VM.

#include "guest_psci.h"
#include "timer_el1.h"

#include <stdint.h>

extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

void secondary_main(void) {
  for (;;) {
    spin_ms(1000);
  }
}

int main(void) {
  (void)psci_cpu_on(/*mpidr=*/1, (uint64_t)_secondary_start, (uint64_t)__stack_top - 0x10000U);
  spin_ms(100);
  psci_system_reset();
}
