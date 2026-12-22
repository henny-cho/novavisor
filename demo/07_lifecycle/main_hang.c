// Hang guest: run 1 feeds a 500 ms watchdog window three times, then spins without trapping, so only the
// watchdog's warm reset can recover it. Run 2, counted in the shared page, disarms and powers off.

#include "demo_hvc.h"
#include "guest_psci.h"
#include "nova/abi/guest_layout.h"
#include "timer_el1.h"

#include <stdint.h>

#define RUN_COUNT ((volatile uint64_t*)(NOVA_IVC_SHM_IPA + 0xF80))
#define WINDOW_MS 500

int main(void) {
  const uint64_t run = ++RUN_COUNT[1];

  hvc_puts_lit("B: boot ");
  hvc_putc((char)('0' + run));
  hvc_putc('\n');

  for (int i = 0; i < 3; ++i) {
    hvc_heartbeat(WINDOW_MS);
    spin_ms(100);
  }

  if (run == 1) {
    for (;;) {
      // hang: no heartbeat, no trap — only the watchdog can save us
    }
  }

  hvc_heartbeat(0); // healthy this time — disarm before powering off
  hvc_puts_lit("B: done\n");
  psci_system_off();
}
