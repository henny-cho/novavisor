// Reset guest: run 1 starts the sibling and reboots itself through PSCI SYSTEM_RESET; run 2 exits.

#include "boot_count.h"
#include "demo_hvc.h"
#include "guest_psci.h"

#include <stdint.h>

int main(void) {
  const uint64_t run = count_boot(0);

  hvc_puts_lit("A: boot ");
  hvc_putc((char)('0' + run));
  hvc_putc('\n');

  if (run == 1) {
    hvc_vm_start(1);     // launch the hang/recovery sibling first
    psci_system_reset(); // reboot ourselves — resumes at _start
  }

  hvc_puts_lit("A: done\n");
  return 0;
}
