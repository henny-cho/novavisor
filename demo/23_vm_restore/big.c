// The VM whose window takes long to restore: it reboots itself until its restart budget is spent.

#include "guest_psci.h"
#include "timer_el1.h"

int main(void) {
  spin_ms(50);
  psci_system_reset();
}
