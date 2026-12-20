#pragma once

// The board's guest-assignable DMA device: identity, bring-up, bus-master gating, transfer start/drain,
// interrupt acknowledge and the barriers around descriptor handoff. The active board defines it.

#include "hal/board/active/dma_device.hpp"

namespace nova::dma_device::hw {

namespace device = board::active::pci_edu;

} // namespace nova::dma_device::hw
