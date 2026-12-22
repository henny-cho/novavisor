// A neighbour that never stops: a beat missing from the log is a core it was kept off.

#include "demo_hvc.h"
#include "timer_el1.h"

int main(void) {
  for (;;) {
    hvc_puts_lit("steady: beat\n");
    spin_ms(20);
  }
}
