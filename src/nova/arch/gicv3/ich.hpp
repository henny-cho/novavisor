#pragma once

// The virtual CPU interface as EL2 programs it (IHI 0069 §9.4): ICH_LR<n>_EL2 and ICH_VMCR_EL2 encodings, the
// ICH_VTR_EL2 facts, and the views that track them: the ICC_CTLR_EL1 value guests read and the VMCR reset.

#include <cstddef>
#include <cstdint>

namespace nova::arch::gicv3 {

// ICH_VMCR_EL2: the guest's own ICC_PMR_EL1 and ICC_IGRPEN1_EL1, as the hardware keeps them.
inline constexpr std::uint64_t kVmcrVeng1     = 1ULL << 1U; // Group 1 interrupts are signalled
inline constexpr std::uint64_t kVmcrVpmrShift = 24;         // only an interrupt of a lower priority value is signalled
inline constexpr std::uint64_t kVmcrVpmrMask  = 0xFF;
inline constexpr std::uint64_t kVmcrVpmrAll   = kVmcrVpmrMask << kVmcrVpmrShift;

// ICH_LR<n>_EL2.
inline constexpr std::uint64_t kLrStateMask     = 3ULL << 62U; // 00 = inactive
inline constexpr std::uint64_t kLrStatePending  = 1ULL << 62U;
inline constexpr std::uint64_t kLrStateActive   = 1ULL << 63U; // acknowledged, not deactivated
inline constexpr std::uint64_t kLrGroup1        = 1ULL << 60U;
inline constexpr std::uint64_t kLrPriorityShift = 48;
inline constexpr std::uint64_t kLrEoi           = 1ULL << 41U; // maintenance on EOI
inline constexpr std::uint64_t kLrVintidMask    = 0xFFFFFFFF;

[[nodiscard]] constexpr auto make_lr(std::uint32_t vintid, std::uint8_t priority, bool maintenance_eoi = false) noexcept
    -> std::uint64_t {
  return kLrStatePending | kLrGroup1 | (static_cast<std::uint64_t>(priority) << kLrPriorityShift) |
         (maintenance_eoi ? kLrEoi : 0U) | vintid;
}

// True while the entry is pending or active — the guest has not
// finished consuming it.
[[nodiscard]] constexpr auto lr_in_flight(std::uint64_t lr) noexcept -> bool {
  return (lr & kLrStateMask) != 0U;
}

[[nodiscard]] constexpr auto lr_vintid(std::uint64_t lr) noexcept -> std::uint32_t {
  return static_cast<std::uint32_t>(lr & kLrVintidMask);
}

// ICH_VTR_EL2 fields. PRIbits and PREbits are minus-one encoded, the
// same encoding their ICC_CTLR_EL1 counterparts use.
[[nodiscard]] constexpr auto vtr_list_regs(std::uint64_t vtr) noexcept -> std::size_t {
  return static_cast<std::size_t>(vtr & 0x1FU) + 1;
}

[[nodiscard]] constexpr auto vtr_pri_bits_field(std::uint64_t vtr) noexcept -> std::uint64_t {
  return (vtr >> 29U) & 0x7U;
}

[[nodiscard]] constexpr auto vtr_pre_bits_field(std::uint64_t vtr) noexcept -> std::uint64_t {
  return (vtr >> 26U) & 0x7U;
}

// Group 1 active-priority registers: one per 32 preemption levels, and reading past them is UNDEFINED.
[[nodiscard]] constexpr auto vtr_active_regs(std::uint64_t vtr) noexcept -> std::size_t {
  const std::uint64_t pre_bits = vtr_pre_bits_field(vtr) + 1U;
  return pre_bits <= 5U ? 1U : pre_bits == 6U ? 2U : 4U;
}

[[nodiscard]] constexpr auto vtr_id_bits_field(std::uint64_t vtr) noexcept -> std::uint64_t {
  return (vtr >> 23U) & 0x7U;
}

// Emulated ICC_CTLR_EL1 read value: mirror the implemented PRIbits
// [10:8] and IDbits [13:11]; EOImode and CBPR stay 0. A fabricated
// zero would tell the guest "one priority bit, 16-bit INTIDs".
[[nodiscard]] constexpr auto icc_ctlr_view(std::uint64_t vtr) noexcept -> std::uint64_t {
  return (vtr_id_bits_field(vtr) << 11U) | (vtr_pri_bits_field(vtr) << 8U);
}

// ICH_VMCR_EL2 reset: guest PMR accepts all, Group 1 enabled, and both
// binary points at the implemented minimum — VBPR0 below 7 − PREbits
// is not honoured, and VBPR1's floor sits one above VBPR0's.
[[nodiscard]] constexpr auto vmcr_reset(std::uint64_t vtr) noexcept -> std::uint64_t {
  const std::uint64_t vbpr0 = 7U - vtr_pre_bits_field(vtr);
  const std::uint64_t vbpr1 = vbpr0 >= 7U ? 7U : vbpr0 + 1U;
  return kVmcrVpmrAll | kVmcrVeng1 | (vbpr0 << 21U) | (vbpr1 << 18U);
}

} // namespace nova::arch::gicv3
