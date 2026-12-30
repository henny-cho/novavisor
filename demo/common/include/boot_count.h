// Counts a VM's boots across warm resets: a reset restores the guest window, never the IVC page. The config must
// list the VM on ivc_page.

#ifndef NOVAVISOR_DEMO_BOOT_COUNT_H
#define NOVAVISOR_DEMO_BOOT_COUNT_H

#include "nova/abi/guest_layout.h"
#include "nova/abi/ivc_ring.h"

#include <stdint.h>

// The page's last words, one per VM.
#define BOOT_COUNT_OFF (NOVA_IVC_SHM_SIZE - (NOVA_MAX_GUESTS * sizeof(uint64_t)))

_Static_assert(NOVA_IVC_RING1_OFF + NOVA_IVC_RING_SLOTS_OFF + (NOVA_IVC_RING_SLOTS * sizeof(uint64_t)) <=
                   BOOT_COUNT_OFF,
               "the boot counts overlap ring 1");

// 1 on the VM's first boot. `vm` is the caller's guest_table index; call once per boot.
static inline uint64_t count_boot(unsigned vm) {
  volatile uint64_t* const count = (volatile uint64_t*)(uintptr_t)(NOVA_IVC_SHM_IPA + BOOT_COUNT_OFF) + vm;
  const uint64_t           boot  = *count + 1U;
  *count                         = boot;
  return boot;
}

#endif // NOVAVISOR_DEMO_BOOT_COUNT_H
