// Busy guest: after starting its sibling it never yields or sleeps and traps only to print each mark, burning
// five 200 ms intervals of the virtual time the sibling's CNTV deadlines use. Only a slice lets the sibling tick.

#include "demo_hvc.h"
#include "timer_el1.h"

#include <stdint.h>

#define INTERVALS 5

int main(void) {
  hvc_vm_start(1); // wake the sleeper, then stop cooperating

  const uint64_t interval = read_cntfrq() / 5; // 200 ms of virtual time
  uint64_t       deadline = read_cntvct() + interval;

  for (unsigned i = 1; i <= INTERVALS; ++i) {
    while (read_cntvct() < deadline) {
      // burn — no yield, no wfi
    }
    deadline += interval;
    hvc_puts_lit("busy ");
    hvc_putc((char)('0' + i));
    hvc_putc('\n');
  }

  hvc_puts_lit("preempt: busy done\n");
  return 0;
}
