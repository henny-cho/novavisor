// Worker guest: counts its lives in initialised data, so a boot that finds the last life's memory says so.

#include "demo_hvc.h"

#include <stdint.h>

static volatile uint32_t g_life = 1;

int main(void) {
  hvc_puts_lit("W: life ");
  hvc_put_dec(g_life);
  hvc_putc('\n');
  ++g_life;
  return 0;
}
