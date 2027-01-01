// Asks EL2 to overflow its own stack: the one demo whose panic report cannot use the stack EL2 was running on.

#include "demo_hvc.h"

int main(void) {
  hvc_puts_lit("stack overflow: asking EL2 to run off its stack\n");
  hvc_diag_el2_overflow();
}
