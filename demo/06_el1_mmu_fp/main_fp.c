// Guest B, MMU left off: the ln 2 series with twice A's iterations, so it finishes second. An exact sum means
// the lazy FP switch kept its registers apart from A's; staying flat-mapped means A's Stage 1 regime never leaked in.

#include "demo_hvc.h"

#include <stdint.h>

#define ITERATIONS 4000000u
#define EXPECTED   693147055ull // (uint64_t)(ln 2 partial sum * 1e9)

static void put_u64(uint64_t v) {
  char buf[20];
  int  i = 0;
  do {
    buf[i++] = (char)('0' + (v % 10));
    v /= 10;
  } while (v != 0);
  while (i > 0) {
    hvc_putc(buf[--i]);
  }
}

int main(void) {
  double acc  = 0.0;
  double sign = 1.0;
  for (uint32_t k = 1; k <= ITERATIONS; ++k) {
    acc += sign / (double)k;
    sign = -sign;
  }

  const uint64_t scaled = (uint64_t)(acc * 1e9);
  if (scaled != EXPECTED) {
    hvc_puts_lit("fp: B bad ");
    put_u64(scaled);
    hvc_putc('\n');
    return 1;
  }
  hvc_puts_lit("fp: B ok\n");
  return 0;
}
