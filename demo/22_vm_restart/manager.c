// Manager guest: starts the worker, and starts it again once it is off.

#include "demo_hvc.h"

int main(void) {
  for (int life = 0; life < 2; ++life) {
    while (hvc_vm_start(1) != 0) {
      hvc_yield(); // refused while the previous life is still ending
    }
  }
  return 0;
}
