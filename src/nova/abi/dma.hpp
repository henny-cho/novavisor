#pragma once

// Static DMA ownership shared by board policy and the SMMU component.

#include "nova/abi/guest.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace nova::dma {

using DeviceId = std::uint16_t;

inline constexpr std::size_t kNoVm     = std::numeric_limits<std::size_t>::max();
inline constexpr DeviceId    kNoDevice = std::numeric_limits<DeviceId>::max();

// How many devices the runtime registry holds. The device component
// sizes its tables from this and the image generator rejects a board
// inventory above it, so a board cannot describe more devices than EL2
// has room to track.
inline constexpr std::size_t kMaxDevices = 8;

// StreamIDs the SMMU stream table covers, as 2^kStreamIdBits linear entries. The image generator refuses an
// inventory stream outside it, so a board cannot assign one EL2 has no entry for.
inline constexpr std::uint8_t kStreamIdBits = 5;

struct Assignment {
  DeviceId      device_id = kNoDevice;
  std::uint32_t stream_id = 0;
  std::size_t   vm        = kNoVm;
};

// An isolated translation fault as the VM owner hears it: VM, stream, and the VM generation live at quarantine.
// Here so the component that reports faults and the one that recovers compile without each other.
struct FaultNotice {
  VmId          owner_vm;
  std::uint32_t stream_id  = 0;
  std::uint64_t generation = 0;
};

struct DeviceRegion {
  DeviceId      device_id = kNoDevice;
  std::uint64_t ipa_base  = 0;
  std::uint64_t pa_base   = 0;
  std::uint64_t size      = 0;
};

enum class InterruptTrigger : std::uint8_t {
  kLevel,
  kEdge,
};

enum class ResetCapability : std::uint8_t {
  kNone,
  kQuiesce,
  kFunction,
};

struct DeviceInterrupt {
  DeviceId         device_id      = kNoDevice;
  std::uint32_t    physical_intid = 0;
  std::uint32_t    virtual_intid  = 0;
  InterruptTrigger trigger        = InterruptTrigger::kLevel;
};

// Defined by the active project. An empty table keeps every stream
// blocked while still initializing guest-owned translation contexts.
auto assignment_table() noexcept -> std::span<const Assignment>;

// Defined by the active project for the devices it assigns.
auto device_region_table() noexcept -> std::span<const DeviceRegion>;
auto device_interrupt_table() noexcept -> std::span<const DeviceInterrupt>;

[[nodiscard]] constexpr auto owner_of(std::span<const Assignment> assignments, DeviceId device_id) noexcept
    -> std::size_t {
  std::size_t owner = kNoVm;
  for (const Assignment& assignment : assignments) {
    if (assignment.device_id != device_id) {
      continue;
    }
    if (owner != kNoVm && owner != assignment.vm) {
      return kNoVm;
    }
    owner = assignment.vm;
  }
  return owner;
}

} // namespace nova::dma
