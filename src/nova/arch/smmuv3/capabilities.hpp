#pragma once

// What an SMMUv3 says it can do, read from its ID registers.

#include "nova/arch/smmuv3/regs.hpp"

#include <cstdint>

namespace nova::arch::smmuv3 {

struct Capabilities {
  bool         stage2          = false;
  bool         aarch64_tables  = false;
  bool         coherent_access = false;
  bool         queues_preset   = false;
  bool         tables_preset   = false;
  bool         granule4k       = false;
  std::uint8_t sid_bits        = 0;
  std::uint8_t cmdq_max_log2   = 0;
  std::uint8_t eventq_max_log2 = 0;
  std::uint8_t output_size     = 0;
};

[[nodiscard]] constexpr auto decode_capabilities(std::uint32_t idr0, std::uint32_t idr1, std::uint32_t idr5) noexcept
    -> Capabilities {
  return {
      .stage2          = (idr0 & kIdr0S2p) != 0U,
      .aarch64_tables  = (idr0 & kIdr0TtfMask) >= kIdr0TtfAarch64,
      .coherent_access = (idr0 & kIdr0Coherent) != 0U,
      .queues_preset   = (idr1 & kIdr1QueuePreset) != 0U,
      .tables_preset   = (idr1 & kIdr1TablePreset) != 0U,
      .granule4k       = (idr5 & kIdr5Granule4k) != 0U,
      .sid_bits        = static_cast<std::uint8_t>(idr1 & kIdr1SidSizeMask),
      .cmdq_max_log2   = static_cast<std::uint8_t>((idr1 >> kIdr1CmdqsShift) & kIdr1QsizeMask),
      .eventq_max_log2 = static_cast<std::uint8_t>((idr1 >> kIdr1EvtqsShift) & kIdr1QsizeMask),
      .output_size     = static_cast<std::uint8_t>(idr5 & kIdr5OasMask),
  };
}

} // namespace nova::arch::smmuv3
