// Asks EL2 to call a cib service no component exports. cib's uninitialized stub reports through stdx::panic,
// so the panic report proves cib's own panic calls reach the project's handler.

#include "demo_hvc.h"

int main(void) {
  hvc_puts_lit("unbound service: calling a service nothing exports\n");
  hvc_diag_unbound_service();
  hvc_puts_lit("unbound service: returned\n");
  return 0;
}
