#pragma once

// PCI enhanced configuration (ECAM) address layout.

#include "nova/arch/pci/regs.h"

#include <cstdint>

namespace nova::arch::pci {

struct Bdf {
  std::uint8_t bus      = 0;
  std::uint8_t device   = 0;
  std::uint8_t function = 0;
};

[[nodiscard]] constexpr auto valid(Bdf bdf) noexcept -> bool {
  return bdf.device < (1U << (NOVA_PCI_RID_BUS_SHIFT - NOVA_PCI_RID_DEVICE_SHIFT)) &&
         bdf.function < (1U << NOVA_PCI_RID_DEVICE_SHIFT);
}

// The tag a valid(bdf) requester puts on its transactions; ECAM addresses the same fields one 4 KiB frame apart.
[[nodiscard]] constexpr auto requester_id(Bdf bdf) noexcept -> std::uint16_t {
  return static_cast<std::uint16_t>((bdf.bus << NOVA_PCI_RID_BUS_SHIFT) | (bdf.device << NOVA_PCI_RID_DEVICE_SHIFT) |
                                    bdf.function);
}

[[nodiscard]] constexpr auto ecam_offset(Bdf bdf, std::uint16_t register_offset) noexcept -> std::uint64_t {
  if (!valid(bdf) || register_offset >= (1U << NOVA_PCI_ECAM_FRAME_SHIFT)) {
    return 0;
  }
  return (std::uint64_t{requester_id(bdf)} << NOVA_PCI_ECAM_FRAME_SHIFT) | register_offset;
}

} // namespace nova::arch::pci
