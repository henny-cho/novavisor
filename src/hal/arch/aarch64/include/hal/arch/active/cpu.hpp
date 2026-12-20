#pragma once

// Per-core identity, the idle wait and the SMC conduit of an AArch64 PE.

#include "nova/arch/cpu_features.hpp"
#include "nova/arch/mpidr.h"

#include <cstddef>
#include <cstdint>

// boot.S: the PSCI CPU_ON target for secondaries. EL2 runs flat, so its address is its PA.
extern "C" void nova_secondary_entry() noexcept;

namespace nova::arch {

// Physical affinity in the MPIDR/IROUTER representation.
[[nodiscard]] inline auto cpu_affinity() noexcept -> std::uint64_t {
  std::uint64_t mpidr = 0;
  __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  return mpidr & std::uint64_t{NOVA_MPIDR_AFFINITY_MASK};
}

// Dense per-core index: boot.S writes each core's kCpuAffinity position into TPIDR_EL2 before any C++
// runs, so one MRS replaces an affinity-table scan on every cpu::id().
[[nodiscard]] inline auto core_index() noexcept -> std::size_t {
  std::uint64_t index = 0;
  __asm__ volatile("mrs %0, tpidr_el2" : "=r"(index));
  return static_cast<std::size_t>(index);
}

// Raw ID_AA64MMFR0_EL1 for the boot-time CPU contract gate (nova/arch/cpu_contract.hpp decodes it).
[[nodiscard]] inline auto id_aa64mmfr0() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(v));
  return v;
}

// The speculation-barrier ID registers nova/arch/cpu_features.hpp decodes.
[[nodiscard]] inline auto id_aa64pfr0() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(v));
  return v;
}

[[nodiscard]] inline auto id_aa64pfr1() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, id_aa64pfr1_el1" : "=r"(v));
  return v;
}

[[nodiscard]] inline auto id_aa64isar2() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, id_aa64isar2_el1" : "=r"(v));
  return v;
}

namespace detail {
// Decoded once by the boot contract gate, before secondaries exist: the boot report and the guest-facing
// SMCCC workaround answers read this one verdict, so they cannot disagree.
inline SpeculationState g_speculation{};
} // namespace detail

inline void adopt_speculation_state() noexcept {
  detail::g_speculation = read_speculation_state(id_aa64pfr0(), id_aa64pfr1(), id_aa64isar2());
}

[[nodiscard]] inline auto speculation() noexcept -> const SpeculationState& {
  return detail::g_speculation;
}

// The MPIDR the guest reads at EL1, written on every switch-in: Aff0 names the vCPU whatever core runs
// it, bit 31 is RES1 and U stays 0 (an SMP topology). The following ERET synchronizes.
inline void write_vmpidr(std::uint64_t vcpu) noexcept {
  const std::uint64_t v = (1ULL << 31) | (vcpu & 0xFFU);
  __asm__ volatile("msr vmpidr_el2, %0" ::"r"(v));
}

// Wait for the next interrupt; falls through even with PSTATE.I masked.
inline void wait_for_interrupt() noexcept {
  __asm__ volatile("wfi");
}

[[nodiscard]] inline auto secondary_entry_pa() noexcept -> std::uint64_t {
  return reinterpret_cast<std::uint64_t>(&nova_secondary_entry);
}

// SMCCC call toward firmware over SMC: the hypervisor's own outbound side (guests reach PSCI over HVC).
// SMCCC lets the callee clobber x4-x17.
[[nodiscard]] inline auto smc_call(std::uint64_t fid, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3) noexcept
    -> std::uint64_t {
  register std::uint64_t x0 __asm__("x0") = fid;
  register std::uint64_t x1 __asm__("x1") = a1;
  register std::uint64_t x2 __asm__("x2") = a2;
  register std::uint64_t x3 __asm__("x3") = a3;
  __asm__ volatile("smc #0"
                   : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                   :
                   : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
                     "memory");
  return x0;
}

} // namespace nova::arch
