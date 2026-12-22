// Serves the tables novakit generated and validated for this image through the accessors components read.

#include "guest_tables.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"

#include <span>

namespace nova {

static_assert(!generated::kGuests.empty() && generated::kGuests.size() <= kMaxGuests,
              "every per-VM store holds one entry per configured guest");

auto guest_table() noexcept -> std::span<const GuestDescriptor> {
  return generated::kGuests;
}

auto dma::assignment_table() noexcept -> std::span<const dma::Assignment> {
  return generated::kDmaAssignments;
}

auto dma::device_region_table() noexcept -> std::span<const dma::DeviceRegion> {
  return generated::kDeviceRegions;
}

auto dma::device_interrupt_table() noexcept -> std::span<const dma::DeviceInterrupt> {
  return generated::kDeviceInterrupts;
}

} // namespace nova
