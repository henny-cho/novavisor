#pragma once

// Static DMA ownership shared by board policy and the SMMU component.

#include "nova/abi/guest.hpp"
#include "nova/arch/gicv3/spi.hpp"
#include "nova/index.hpp"

#include <cstdint>
#include <optional>
#include <span>

namespace nova::dma {

// A device by its number in the board's inventory, which the image generator holds to the same bound.
using DeviceId = Index<struct DeviceTag, 0xFFFF>;

// StreamIDs the SMMU stream table covers, as 2^kStreamIdBits linear entries. The image generator refuses an
// inventory stream outside it, so a board cannot assign one EL2 has no entry for.
inline constexpr std::uint8_t kStreamIdBits = 5;

struct Assignment {
  DeviceId      device_id;
  std::uint32_t stream_id = 0;
  VmId          vm;
};

struct DeviceRegion {
  DeviceId      device_id;
  std::uint64_t ipa_base = 0;
  std::uint64_t pa_base  = 0;
  std::uint64_t size     = 0;
};

struct DeviceInterrupt {
  DeviceId                device_id;
  std::uint32_t           physical_intid = 0;
  std::uint32_t           virtual_intid  = 0;
  arch::gicv3::SpiTrigger trigger        = arch::gicv3::SpiTrigger::kLevel;
};

// Defined by the active project. An empty table keeps every stream
// blocked while still initializing guest-owned translation contexts.
auto assignment_table() noexcept -> std::span<const Assignment>;

// Defined by the active project for the devices it assigns.
auto device_region_table() noexcept -> std::span<const DeviceRegion>;
auto device_interrupt_table() noexcept -> std::span<const DeviceInterrupt>;

// The generator gives a device one owner, so its first assignment names it.
[[nodiscard]] constexpr auto owner_of(std::span<const Assignment> assignments, DeviceId device_id) noexcept
    -> std::optional<VmId> {
  for (const Assignment& assignment : assignments) {
    if (assignment.device_id == device_id) {
      return assignment.vm;
    }
  }
  return std::nullopt;
}

// The VM whose device a stream belongs to; nothing for a stream no device was given.
[[nodiscard]] constexpr auto stream_owner(std::span<const Assignment> assignments, std::uint32_t stream_id) noexcept
    -> std::optional<VmId> {
  for (const Assignment& assignment : assignments) {
    if (assignment.stream_id == stream_id) {
      return assignment.vm;
    }
  }
  return std::nullopt;
}

} // namespace nova::dma
