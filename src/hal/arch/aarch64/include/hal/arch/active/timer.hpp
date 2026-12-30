#pragma once

// The generic timer as the PE exposes it, standard PPI assignment. EL2 owns CNTHP; guests keep CNTV
// (CNTVOFF per VM, rewritten on switch-in) and read the physical counter, and CNTP programming traps.

#include "nova/arch/timebase.hpp"

#include <cstdint>

namespace nova::arch::hyp_timer {

// The EL2 physical timer's PPI. The guest-visible CNTV PPI belongs to
// the guest-timer contract (the core_timer component).
inline constexpr std::uint32_t kHypTimerIntid = 26; // CNTHP

// CNTHCTL_EL2 (HCR_EL2.E2H = 0):
//   EL1PCTEN (bit 0) = 1 → EL1/EL0 may read the physical counter
//   EL1PCEN  (bit 1) = 0 → EL1 physical-timer programming traps to EL2
inline constexpr std::uint64_t kCnthctlEl1PhysCounterRead = 1ULL << 0;

// CNTHP_CTL_EL2: ENABLE (bit 0) = 1, IMASK (bit 1) = 0 → IRQ on expiry.
inline constexpr std::uint64_t kCnthpEnable = 1ULL << 0;

// CNT*_CTL ENABLE/IMASK bits (shared layout across the generic timers).
inline constexpr std::uint64_t kCntCtlEnable = 1ULL << 0;
inline constexpr std::uint64_t kCntCtlImask  = 1ULL << 1;

// This core's guest-timer regime. CNTHP is left to its one programmer, the soft timer.
inline void init() noexcept {
  __asm__ volatile("msr cntvoff_el2, xzr"); // reset default — switch-in installs the VM's offset
  __asm__ volatile("msr cnthctl_el2, %0" ::"r"(kCnthctlEl1PhysCounterRead));
  __asm__ volatile("isb");
}

// Install a VM's virtual-counter offset (CNTVCT = CNTPCT - offset), part of the switch-in set.
inline void write_cntvoff(std::uint64_t offset) noexcept {
  __asm__ volatile("msr cntvoff_el2, %0" ::"r"(offset));
}

// Physical counter. The leading ISB orders the read after preceding register writes, so a
// just-reprogrammed timer never compares against a stale count.
[[nodiscard]] inline auto now() noexcept -> std::uint64_t {
  std::uint64_t cnt = 0;
  __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(cnt));
  return cnt;
}

// The same counter without the ISB, for stamping an event that already happened on trap and injection
// paths. Nothing compares against a just-written register, and the stores recording two events on one
// core are ordered anyway, so a few cycles of skew cannot reorder them.
[[nodiscard]] inline auto now_relaxed() noexcept -> std::uint64_t {
  std::uint64_t cnt = 0;
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(cnt));
  return cnt;
}

namespace detail {
// The adopted counter frequency, written once by the boot contract gate ahead of every other boot action.
// A secondary reads it after PSCI hands the core over, which orders the boot core's write first.
inline std::uint64_t g_freq_hz = 0;
} // namespace detail

// Raw CNTFRQ_EL0, for the boot gate and the per-PE agreement check; everything else uses freq().
[[nodiscard]] inline auto raw_freq() noexcept -> std::uint64_t {
  std::uint64_t f = 0;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
  return f;
}

// Judge CNTFRQ_EL0 and adopt it as the machine timebase. Every bounded wait and timer arm derives from
// it, so a failed judgement has no safe fallback: the caller stops the boot.
[[nodiscard]] inline auto adopt_timebase() noexcept -> TimebaseError {
  const std::uint64_t hz    = raw_freq();
  const TimebaseError error = validate_timebase(hz);
  if (error == TimebaseError::kNone) {
    detail::g_freq_hz = hz;
  }
  return error;
}

// Counter frequency in Hz: the adopted value, one load instead of an MRS.
[[nodiscard]] inline auto freq() noexcept -> std::uint64_t {
  return detail::g_freq_hz;
}

// Ticks in a span the code fixes; one the timebase cannot express saturates to kNoDeadline (never, not now).
[[nodiscard]] inline auto ms_to_ticks(std::uint64_t ms) noexcept -> std::uint64_t {
  return nova::arch::ms_to_ticks(freq(), ms).value_or(kNoDeadline);
}

[[nodiscard]] inline auto us_to_ticks(std::uint64_t us) noexcept -> std::uint64_t {
  return nova::arch::us_to_ticks(freq(), us).value_or(kNoDeadline);
}

// Absolute counter value `ticks` from now, saturating.
[[nodiscard]] inline auto deadline_after(std::uint64_t ticks) noexcept -> std::uint64_t {
  return nova::arch::deadline_after(now(), ticks);
}

[[nodiscard]] inline auto deadline_after_ms(std::uint64_t ms) noexcept -> std::uint64_t {
  return deadline_after(ms_to_ticks(ms));
}

// Arm CNTHP to fire kHypTimerIntid at absolute counter value `cval`; a passed cval fires immediately.
inline void arm_at(std::uint64_t cval) noexcept {
  __asm__ volatile("msr cnthp_cval_el2, %0" ::"r"(cval));
  __asm__ volatile("msr cnthp_ctl_el2, %0" ::"r"(kCnthpEnable));
  __asm__ volatile("isb");
}

inline void stop() noexcept {
  __asm__ volatile("msr cnthp_ctl_el2, xzr");
  __asm__ volatile("isb");
}

// The resident guest's virtual timer; a parked vCPU holds it in its EL1 bank.
[[nodiscard]] inline auto guest_cntv_ctl() noexcept -> std::uint64_t {
  std::uint64_t ctl = 0;
  __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl));
  return ctl;
}

[[nodiscard]] inline auto guest_cntv_cval() noexcept -> std::uint64_t {
  std::uint64_t cval = 0;
  __asm__ volatile("mrs %0, cntv_cval_el0" : "=r"(cval));
  return cval;
}

// Mask the resident guest's level-triggered CNTV, which asserts its PPI while expired and would re-fire
// after every EOI. The guest unmasks it by rewriting CNTV_CTL_EL0 when it re-arms.
inline void mask_guest_virtual_timer() noexcept {
  std::uint64_t ctl = 0;
  __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl));
  ctl |= kCntCtlImask;
  __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(ctl));
  __asm__ volatile("isb");
}

} // namespace nova::arch::hyp_timer
