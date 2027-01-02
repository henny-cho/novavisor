// The IVC page of this demo holds one number: how far the neighbor has counted.

#ifndef NOVAVISOR_DEMO_FLOOD_SHM_H
#define NOVAVISOR_DEMO_FLOOD_SHM_H

#include "nova/abi/guest_layout.h"

#include <stdint.h>

#define NEIGHBOR_COUNT ((volatile uint64_t*)NOVA_IVC_SHM_IPA)

#endif // NOVAVISOR_DEMO_FLOOD_SHM_H
