#pragma once

// The devices this image assigns to VMs, and the streams they master with.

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

// A device this image gives to a VM: where its registers are for each side, and which interrupt becomes which.
struct AssignedDevice {
  DeviceId                id;
  VmId                    owner;
  std::uint64_t           ipa_base       = 0;
  std::uint64_t           pa_base        = 0;
  std::uint64_t           size           = 0;
  std::uint32_t           physical_intid = 0;
  std::uint32_t           virtual_intid  = 0;
  arch::gicv3::SpiTrigger trigger        = arch::gicv3::SpiTrigger::kLevel;
};

// A stream of an assigned device, as the SMMU sees it: a device may master with several.
struct Stream {
  std::uint32_t id = 0;
  VmId          owner;
};

// Defined by the composition root. Both are empty when the image assigns nothing: every stream then stays
// blocked while the guests' translation contexts are still built.
auto device_table() noexcept -> std::span<const AssignedDevice>;
auto stream_table() noexcept -> std::span<const Stream>;

// Null when this image gives the device to no VM.
[[nodiscard]] constexpr auto find_device(std::span<const AssignedDevice> devices, DeviceId id) noexcept
    -> const AssignedDevice* {
  for (const AssignedDevice& device : devices) {
    if (device.id == id) {
      return &device;
    }
  }
  return nullptr;
}

// The VM whose device a stream belongs to; nothing for a stream no device was given.
[[nodiscard]] constexpr auto stream_owner(std::span<const Stream> streams, std::uint32_t id) noexcept
    -> std::optional<VmId> {
  for (const Stream& stream : streams) {
    if (stream.id == id) {
      return stream.owner;
    }
  }
  return std::nullopt;
}

} // namespace nova::dma
