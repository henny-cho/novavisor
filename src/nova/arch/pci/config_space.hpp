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

// A BDF names one 4 KiB configuration frame; one outside the addressable fields names none.
static_assert(
    [] {
      const Bdf dev = {.bus = 0, .device = 2, .function = 0};
      return ecam_offset(dev, 0x10) == 0x1'0010U &&             // device stride 32 KiB, register byte-addressed
             ecam_offset({.bus = 1}, 0) == 0x10'0000U &&        // bus stride 1 MiB
             ecam_offset({.function = 1}, 0) == 0x1000U &&      // one 4 KiB frame per function
             !valid({.device = 32}) && !valid({.function = 8}); // 5-bit device field, 3-bit function field
    }(),
    "a BDF names one 4 KiB configuration frame");

// An unaddressable BDF, or a register past the frame, must not fold into another function's frame.
static_assert(
    [] {
      return ecam_offset({.device = 32}, 0) == 0 && ecam_offset({.function = 8}, 0) == 0 && //
             ecam_offset({.bus = 0, .device = 2}, 4096) == 0; // the register field is 12 bits wide
    }(),
    "an address this cannot form is refused rather than aliased");

} // namespace nova::arch::pci
