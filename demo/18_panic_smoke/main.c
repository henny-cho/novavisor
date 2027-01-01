// Asks EL2 to fault itself (a W^X write into its own .rodata), so the report of an EL2 exception is run here and
// not for the first time on a board.

#include "demo_hvc.h"

int main(void) {
  hvc_puts_lit("panic smoke: triggering an EL2 fault\n");
  hvc_diag_el2_fault();
}
