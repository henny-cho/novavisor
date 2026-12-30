#pragma once

#include "nova/arch/gicv3/regs.h"

#include <cstdint>

namespace nova::arch::gicv3 {

inline constexpr std::uint32_t kSgiCount = 16;

[[nodiscard]] constexpr auto sgi_target_supported(std::uint64_t affinity) noexcept -> bool {
  return (affinity & 0xFFU) < 16U;
}

// ICC_SGI1R_EL1 as named fields; decode_sgi1r and encode_sgi1r are exact inverses.
struct Sgi1r {
  std::uint32_t intid   = 0;
  std::uint16_t targets = 0; // Aff0 bitmap inside the RS block
  std::uint8_t  aff1    = 0;
  std::uint8_t  aff2    = 0;
  std::uint8_t  aff3    = 0;
  std::uint8_t  rs      = 0;
  bool          irm     = false; // every PE but the sender

  friend constexpr auto operator==(const Sgi1r&, const Sgi1r&) noexcept -> bool = default;
};

[[nodiscard]] constexpr auto decode_sgi1r(std::uint64_t v) noexcept -> Sgi1r {
  const auto field = [v](unsigned shift, std::uint64_t mask) noexcept { return (v >> shift) & mask; };
  return {
      .intid   = static_cast<std::uint32_t>(field(NOVA_ICC_SGI1R_INTID_SHIFT, NOVA_ICC_SGI1R_INTID_MASK)),
      .targets = static_cast<std::uint16_t>(field(0, NOVA_ICC_SGI1R_TARGETS_MASK)),
      .aff1    = static_cast<std::uint8_t>(field(NOVA_ICC_SGI1R_AFF1_SHIFT, NOVA_ICC_SGI1R_AFF_MASK)),
      .aff2    = static_cast<std::uint8_t>(field(NOVA_ICC_SGI1R_AFF2_SHIFT, NOVA_ICC_SGI1R_AFF_MASK)),
      .aff3    = static_cast<std::uint8_t>(field(NOVA_ICC_SGI1R_AFF3_SHIFT, NOVA_ICC_SGI1R_AFF_MASK)),
      .rs      = static_cast<std::uint8_t>(field(NOVA_ICC_SGI1R_RS_SHIFT, NOVA_ICC_SGI1R_RS_MASK)),
      .irm     = field(NOVA_ICC_SGI1R_IRM_SHIFT, 1) != 0U,
  };
}

[[nodiscard]] constexpr auto encode_sgi1r(const Sgi1r& s) noexcept -> std::uint64_t {
  const auto put = [](std::uint64_t value, std::uint64_t mask, unsigned shift) noexcept {
    return (value & mask) << shift;
  };
  return put(s.targets, NOVA_ICC_SGI1R_TARGETS_MASK, 0) |
         put(s.aff1, NOVA_ICC_SGI1R_AFF_MASK, NOVA_ICC_SGI1R_AFF1_SHIFT) |
         put(s.intid, NOVA_ICC_SGI1R_INTID_MASK, NOVA_ICC_SGI1R_INTID_SHIFT) |
         put(s.aff2, NOVA_ICC_SGI1R_AFF_MASK, NOVA_ICC_SGI1R_AFF2_SHIFT) |
         put(s.irm ? 1U : 0U, 1, NOVA_ICC_SGI1R_IRM_SHIFT) |
         put(s.rs, NOVA_ICC_SGI1R_RS_MASK, NOVA_ICC_SGI1R_RS_SHIFT) |
         put(s.aff3, NOVA_ICC_SGI1R_AFF_MASK, NOVA_ICC_SGI1R_AFF3_SHIFT);
}

// One PE by MPIDR affinity (the caller checked sgi_target_supported): Aff0 becomes a target bit. Range
// selection is unnecessary on the supported boards, whose every Aff0 is below 16.
[[nodiscard]] constexpr auto sgi1r_value(std::uint64_t affinity, std::uint32_t intid) noexcept -> std::uint64_t {
  return encode_sgi1r({.intid   = intid,
                       .targets = static_cast<std::uint16_t>(1ULL << (affinity & 0xFFU)),
                       .aff1    = static_cast<std::uint8_t>(affinity >> 8U),
                       .aff2    = static_cast<std::uint8_t>(affinity >> 16U),
                       .aff3    = static_cast<std::uint8_t>(affinity >> 32U)});
}

} // namespace nova::arch::gicv3
