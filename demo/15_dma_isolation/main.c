#include "boot_count.h"
#include "demo_hvc.h"
#include "guest_psci.h"

#include <stdint.h>

int main(void) {
  const uint64_t run = count_boot(0);
  if (run == 1) {
    hvc_puts_lit("dma lifecycle boot 1\n");
    psci_system_reset();
  }

  if (run == 2) {
    hvc_puts_lit("dma lifecycle boot 2\n");
    if (hvc_dma_fault_inject() != 0) {
      hvc_puts_lit("dma runtime fault request failed\n");
      return 1;
    }
    for (;;) {
      hvc_yield();
    }
  }

  hvc_puts_lit("dma lifecycle boot 3\n");
  return 0;
}
