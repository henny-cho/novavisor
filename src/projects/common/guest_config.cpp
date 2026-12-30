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

auto dma::device_table() noexcept -> std::span<const dma::AssignedDevice> {
  return generated::kDevices;
}

auto dma::stream_table() noexcept -> std::span<const dma::Stream> {
  return generated::kStreams;
}

} // namespace nova
