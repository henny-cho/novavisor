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

// An MPIDR affinity becomes exactly one target: the upper levels keep fields of their own, Aff0 becomes a
// bit in the target list. Every field survives a round trip.
static_assert(
    [] {
      return sgi1r_value(0x0, 5) == ((5ULL << 24U) | 0b01ULL) &&                      // Aff0 0 is target bit 0
             sgi1r_value(0x1, 5) == ((5ULL << 24U) | 0b10ULL) &&                      // Aff0 selects a bit, not a field
             sgi1r_value(0x0000'0100, 7) == ((7ULL << 24U) | (1ULL << 16U) | 1ULL) && // Aff1 at [23:16]
             sgi1r_value(0x0001'0000, 7) == ((1ULL << 32U) | (7ULL << 24U) | 1ULL) && // Aff2 at [39:32]
             sgi1r_value(0x01'0001'0102, 7) ==                                        // Aff3 at [55:48]
                 ((1ULL << 48U) | (1ULL << 32U) | (7ULL << 24U) | (1ULL << 16U) | (1ULL << 2U)) &&
             sgi_target_supported(0x0F) && // an Aff0 the 16-bit target list can name
             !sgi_target_supported(0x10);  // above it, targeting would need the range selector
    }(),
    "ICC_SGI1R_EL1 encodes one INTID to one affinity's target bit");
static_assert(decode_sgi1r(encode_sgi1r(
                  {.intid = 9, .targets = 0xA5A5, .aff1 = 1, .aff2 = 2, .aff3 = 3, .rs = 4, .irm = true})) ==
                      Sgi1r{.intid = 9, .targets = 0xA5A5, .aff1 = 1, .aff2 = 2, .aff3 = 3, .rs = 4, .irm = true} &&
                  decode_sgi1r(0x0000'4100'0000'0000ULL) == Sgi1r{.rs = 4, .irm = true}, // IRM bit 40, RS [47:44]
              "decode_sgi1r and encode_sgi1r are inverses, with IRM at bit 40 and RS at [47:44]");

} // namespace nova::arch::gicv3
