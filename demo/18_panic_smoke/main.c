// Asks EL2 to fault itself (a W^X write into its own .rodata): the only demo that runs EL2's panic report path.

#include "demo_hvc.h"

int main(void) {
  hvc_puts_lit("panic smoke: triggering an EL2 fault\n");
  hvc_diag_el2_fault();
}
