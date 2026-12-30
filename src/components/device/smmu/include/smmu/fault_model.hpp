#pragma once

// What an SMMU event means for the VM behind the stream. The recovery it calls for is the DMA policy's answer,
// asked through dma_device.

#include "nova/arch/smmuv3/event.hpp"

#include <cstdint>

namespace nova::smmu {

using arch::smmuv3::DecodedEvent;
using arch::smmuv3::EventType;

// What a fault says of itself, before anyone looks up whose stream it is: the address is the one the device
// asked for, else the one the SMMU was fetching, else 0.
struct StreamFault {
  std::uint32_t stream_id = 0;
  EventType     type      = EventType::kNone;
  std::uint64_t address   = 0;
};

[[nodiscard]] constexpr auto stream_fault(const DecodedEvent& event) noexcept -> StreamFault {
  return {.stream_id = event.stream_id,
          .type      = event.type,
          .address   = event.input_address.value_or(event.fetch_address.value_or(0))};
}

[[nodiscard]] constexpr auto requires_quarantine(const DecodedEvent& event) noexcept -> bool {
  switch (event.type) {
  case EventType::kTranslationFault:
  case EventType::kAddressSizeFault:
  case EventType::kAccessFault:
  case EventType::kPermissionFault:
    return true;
  case EventType::kNone:
  case EventType::kBadStreamId:
  case EventType::kSteFetch:
  case EventType::kBadSte:
  case EventType::kCdFetch:
    return false;
  }
  return false;
}

} // namespace nova::smmu
