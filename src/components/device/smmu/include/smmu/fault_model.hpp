#pragma once

// What an SMMU event asks of EL2. The recovery a quarantine calls for is the DMA policy's answer, asked through
// dma_device.

#include "nova/arch/smmuv3/event.hpp"

#include <cstdint>

namespace nova::smmu {

using arch::smmuv3::EventType;

enum class Verdict : std::uint8_t {
  kAudit,      // the SMMU refused the transfer, and nothing more is known to be wrong
  kQuarantine, // the device reached past what its VM owns
  kIntegrity,  // the SMMU could not use what EL2 wrote for it, which no guest can cause
};

// `owned`: a VM has the stream. A type outside the list is only audited, for a device may be able to raise it at will.
[[nodiscard]] constexpr auto judge(EventType type, bool owned) noexcept -> Verdict {
  switch (type) {
  case EventType::kTranslationFault:
  case EventType::kAddressSizeFault:
  case EventType::kAccessFault:
  case EventType::kPermissionFault:
    return owned ? Verdict::kQuarantine : Verdict::kAudit;
  case EventType::kSteFetch:
  case EventType::kCdFetch:
  case EventType::kWalkAbort:
    return Verdict::kIntegrity;
  case EventType::kBadSte: // a stream nobody has is left invalid on purpose
    return owned ? Verdict::kIntegrity : Verdict::kAudit;
  case EventType::kNone:
  case EventType::kBadStreamId:
    return Verdict::kAudit;
  }
  return Verdict::kAudit;
}

} // namespace nova::smmu
