#pragma once

// Boot-time CPU contract: the silicon must implement the VTCR_EL2 PS and 4 KiB Stage 2 granule the
// hypervisor hardcodes. Programming either unimplemented is CONSTRAINED UNPREDICTABLE and never reported,
// so boot validates the ID register and refuses with a reason.

#include <array>
#include <cstdint>
#include <string_view>

namespace nova::arch {

enum class CpuContractError : std::uint8_t {
  kNone,
  kPaRangeTooSmall, // ID_AA64MMFR0_EL1.PARange below the configured VTCR_EL2.PS
  kNoStage2Gran4,   // 4 KiB granule not implemented for stage-2 walks
};

// ID_AA64MMFR0_EL1.PARange, VTCR_EL2.PS, STE.S2PS and SMMU_IDR5.OAS share this code, ordered by size.
[[nodiscard]] constexpr auto pa_range_bits(std::uint64_t code) noexcept -> std::uint32_t {
  constexpr std::array<std::uint32_t, 7> kBits{32, 36, 40, 42, 44, 48, 52};
  return code < kBits.size() ? kBits[code] : 0U;
}

// PARange [3:0], comparable with a PS code directly.
[[nodiscard]] constexpr auto mmfr0_pa_range(std::uint64_t mmfr0) noexcept -> std::uint64_t {
  return mmfr0 & 0xFU;
}

// TGran4 (bits 31:28): 0b1111 = 4 KiB not implemented at stage 1.
// TGran4_2 (bits 43:40): stage-2 override — 0b0000 follows TGran4,
// 0b0001 forbids 4 KiB at stage 2, anything else grants it.
[[nodiscard]] constexpr auto mmfr0_stage2_gran4(std::uint64_t mmfr0) noexcept -> bool {
  const std::uint64_t tgran4   = (mmfr0 >> 28U) & 0xFU;
  const std::uint64_t tgran4_2 = (mmfr0 >> 40U) & 0xFU;
  if (tgran4_2 == 0U) {
    return tgran4 != 0xFU;
  }
  return tgran4_2 != 1U;
}

[[nodiscard]] constexpr auto validate_cpu_contract(std::uint64_t mmfr0, std::uint64_t required_pa_range) noexcept
    -> CpuContractError {
  if (mmfr0_pa_range(mmfr0) < required_pa_range) {
    return CpuContractError::kPaRangeTooSmall;
  }
  if (!mmfr0_stage2_gran4(mmfr0)) {
    return CpuContractError::kNoStage2Gran4;
  }
  return CpuContractError::kNone;
}

[[nodiscard]] constexpr auto to_string(CpuContractError error) noexcept -> std::string_view {
  switch (error) {
  case CpuContractError::kPaRangeTooSmall:
    return "PARange below configured VTCR_EL2.PS";
  case CpuContractError::kNoStage2Gran4:
    return "4 KiB stage-2 granule not implemented";
  case CpuContractError::kNone:
    return "ok";
  }
  return "unknown";
}

} // namespace nova::arch
