#pragma once

// GICv3 physical CPU interface (ICC_* system registers). Written with S3_* encodings so the assembler
// needs no GIC extension; the architectural name stands next to each access.

#include "nova/arch/gicv3/sgi.hpp"

#include <cstdint>

namespace nova::arch::icc {

inline constexpr std::uint64_t kSreSre       = 1ULL << 0; // system-register interface
inline constexpr std::uint64_t kSreEnable    = 1ULL << 3; // allow lower-EL ICC_SRE access
inline constexpr std::uint64_t kPmrAcceptAll = 0xFF;      // lowest priority mask
inline constexpr std::uint64_t kIgrpen1On    = 1ULL << 0;

inline void init() noexcept {
  std::uint64_t v = kSreSre | kSreEnable;
  __asm__ volatile("msr S3_4_C12_C9_5, %0" ::"r"(v)); // ICC_SRE_EL2
  __asm__ volatile("isb");
  v = kSreSre;
  __asm__ volatile("msr S3_0_C12_C12_5, %0" ::"r"(v)); // ICC_SRE_EL1
  __asm__ volatile("isb");
  // EOImode = 0 written explicitly: eoi() relies on EOI meaning drop + deactivate, and a firmware-left
  // EOImode = 1 would wedge the first acknowledged INTID active forever.
  v = 0;
  __asm__ volatile("msr S3_0_C12_C12_4, %0" ::"r"(v)); // ICC_CTLR_EL1
  v = kPmrAcceptAll;
  __asm__ volatile("msr S3_0_C4_C6_0, %0" ::"r"(v)); // ICC_PMR_EL1
  v = kIgrpen1On;
  __asm__ volatile("msr S3_0_C12_C12_7, %0" ::"r"(v)); // ICC_IGRPEN1_EL1
  __asm__ volatile("isb");
}

// Send a Group 1 SGI to one PE selected by its MPIDR affinity.
inline void send_sgi(std::uint64_t affinity, std::uint32_t intid) noexcept {
  const std::uint64_t v = gicv3::sgi1r_value(affinity, intid);
  __asm__ volatile("dsb ishst");                       // publish memory written before the IPI
  __asm__ volatile("msr S3_0_C12_C11_5, %0" ::"r"(v)); // ICC_SGI1R_EL1
  __asm__ volatile("isb");
}

// Acknowledge the highest-priority pending Group 1 interrupt. The DSB orders the acknowledge before the
// handler's device accesses, as the architecture requires.
inline auto ack() noexcept -> std::uint32_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, S3_0_C12_C12_0" : "=r"(v)); // ICC_IAR1_EL1
  __asm__ volatile("dsb sy" ::: "memory");
  return static_cast<std::uint32_t>(v);
}

// Priority drop + deactivate (EOImode = 0). The ISB makes the drop effective before the next IAR read.
inline void eoi(std::uint32_t intid) noexcept {
  const auto v = static_cast<std::uint64_t>(intid);
  __asm__ volatile("msr S3_0_C12_C12_1, %0" ::"r"(v)); // ICC_EOIR1_EL1
  __asm__ volatile("isb");
}

} // namespace nova::arch::icc
