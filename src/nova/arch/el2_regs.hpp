#pragma once

// EL2 control-register fields (Arm ARM DDI0487) and the values every guest runs under, composed from them.

#include <cstdint>

namespace nova::arch::hcr {

// HCR_EL2:  VM=1  (Stage 2 translation enable, bit 0)
//           FMO=1 (route physical FIQ to EL2, bit 3)
//           IMO=1 (route physical IRQ to EL2, bit 4)
//           AMO=1 (route physical SError to EL2, bit 5)
//           TWI=1 (trap EL1/EL0 WFI to EL2, bit 13)
//           TWE=1 (trap EL1/EL0 WFE to EL2, bit 14)
//           TSC=1 (trap EL1 SMC to EL2, bit 19)
//           RW=1  (EL1 is AArch64, bit 31)
//           TEA=1 (route synchronous external aborts to EL2, bit 37)
inline constexpr std::uint64_t kVm  = 1ULL << 0U;
inline constexpr std::uint64_t kFmo = 1ULL << 3U;
inline constexpr std::uint64_t kImo = 1ULL << 4U;
inline constexpr std::uint64_t kAmo = 1ULL << 5U;
inline constexpr std::uint64_t kTwi = 1ULL << 13U;
inline constexpr std::uint64_t kTwe = 1ULL << 14U;
inline constexpr std::uint64_t kTsc = 1ULL << 19U;
inline constexpr std::uint64_t kRw  = 1ULL << 31U;
inline constexpr std::uint64_t kTea = 1ULL << 37U; // RES0 without FEAT_RAS

// Stage 2 on; physical interrupts (guests see only ICH_LR vINTIDs through ICV_*), WFx and SMC trapped. An
// attributable external abort faults its VM; an imprecise SError stops the machine via the fatal vector.
inline constexpr std::uint64_t kGuest = kVm | kFmo | kImo | kAmo | kTwi | kTwe | kTsc | kRw | kTea;
static_assert(kGuest == 0x0000'0020'8008'6039);

} // namespace nova::arch::hcr

namespace nova::arch::mdcr {

inline constexpr std::uint64_t kTpmcr = 1ULL << 5U;  // PMCR_EL0
inline constexpr std::uint64_t kTpm   = 1ULL << 6U;  // other PMU registers
inline constexpr std::uint64_t kTda   = 1ULL << 9U;  // debug registers
inline constexpr std::uint64_t kTdosa = 1ULL << 10U; // OS-related debug registers
inline constexpr std::uint64_t kTdra  = 1ULL << 11U; // debug ROM address

// Every guest debug and PMU access traps (core_vcpu answers RAZ/WI); TDE stays 0, so BRK stays at EL1.
inline constexpr std::uint64_t kGuest = kTpmcr | kTpm | kTda | kTdosa | kTdra;

} // namespace nova::arch::mdcr

namespace nova::arch::vtcr {

inline constexpr std::uint64_t kSl0Shift       = 6U;
inline constexpr std::uint64_t kInnerWriteBack = 0b11ULL << 8U;  // IRGN0
inline constexpr std::uint64_t kOuterWriteBack = 0b11ULL << 10U; // ORGN0
inline constexpr std::uint64_t kInnerShareable = 0b11ULL << 12U; // SH0
inline constexpr std::uint64_t kTg0Shift       = 14U;
inline constexpr std::uint64_t kPsShift        = 16U;
inline constexpr std::uint64_t kRes1           = 1ULL << 31U;

// VTCR_EL2 field encoding (the values are the Stage 2 table geometry):
//   T0SZ  = 25    → 39-bit IPA (64 - 25)              bits 5:0     arch::stage2::kT0sz
//   SL0   = 0b01  → start translation at L1            bits 7:6     arch::stage2::kSl0
//   IRGN0 = 0b11  → Normal WB RA WA (inner)            bits 9:8
//   ORGN0 = 0b11  → Normal WB RA WA (outer)            bits 11:10
//   SH0   = 0b11  → Inner Shareable                    bits 13:12
//   TG0   = 0b00  → 4 KiB granule                      bits 15:14   arch::stage2::kGranule4k
//   PS    = 0b010 → 40-bit physical address size       bits 18:16   arch::stage2::kPaSize
//   VS    = 0     → 8-bit VMID                         bit 19
//   RES1                                               bit 31
[[nodiscard]] constexpr auto encode(std::uint64_t t0sz, std::uint64_t sl0, std::uint64_t tg0, std::uint64_t ps) noexcept
    -> std::uint64_t {
  return t0sz | (sl0 << kSl0Shift) | kInnerWriteBack | kOuterWriteBack | kInnerShareable | (tg0 << kTg0Shift) |
         (ps << kPsShift) | kRes1;
}

static_assert(encode(25, 0b01, 0b00, 0b010) == 0x8002'3F59);

} // namespace nova::arch::vtcr

namespace nova::arch::vttbr {

// VTTBR_EL2 layout:
//   bits 47:1  BADDR (L1 table PA; bit 0 is always 0 for 4K-aligned)
//   bits 55:48 VMID (8-bit when VTCR_EL2.VS == 0)
inline constexpr std::uint64_t kVmidShift = 48U;

} // namespace nova::arch::vttbr
