// Smallest guest: anything it prints already needs Stage 2, the vCPU switch and HVC dispatch working end to end.

#include "demo_hvc.h"

int main(void) {
  hvc_puts_lit("Hello from EL1 guest!\n");
  return 0;
}
