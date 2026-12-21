// Responder on core 1: echoes ring 0 back on ring 1. MSG_READY keeps its boot out of ping's RTT, and echoing
// MSG_DONE orders its farewell before ping's final fault; it then retires through PSCI SYSTEM_OFF.

#include "demo_hvc.h"
#include "guest_psci.h"
#include "guest_ring.h"

#include <stdint.h>

#define MSG_READY (~(uint64_t)0)
#define MSG_DONE  (~(uint64_t)1)

int main(void) {
  hvc_puts_lit("pong: ready\n");
  while (!ring_push(ring1_base(), MSG_READY)) {
  }

  for (;;) {
    uint64_t v;
    while (!ring_pop(ring0_base(), &v)) {
      // initiator is on its own core — just poll
    }
    if (v == MSG_DONE) {
      break;
    }
    while (!ring_push(ring1_base(), v)) {
    }
  }

  hvc_puts_lit("pong: done\n");
  while (!ring_push(ring1_base(), MSG_DONE)) {
  }
  psci_system_off();
}
