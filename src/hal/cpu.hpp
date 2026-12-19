#pragma once

// Physical-CPU facade: core identity and the core count the board is built for.

#include "hal/arch/aarch64/cpu.hpp"
#include "hal/board/active/board.hpp"
#include "nova/index.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace nova::cpu {

inline constexpr std::size_t kMaxCpus = board::active::kSmpCpus;

using CpuId = Index<struct CpuTag, kMaxCpus>;

// One MRS: boot.S seeds TPIDR_EL2 with a dense index below kMaxCpus.
[[nodiscard]] inline auto id() noexcept -> CpuId {
  const std::optional<CpuId> core = CpuId::from(arch::core_index());
  if (!core) {
    std::unreachable();
  }
  return *core;
}

inline constexpr CpuId kBootCpu = CpuId::at<0>();

// Raw ID_AA64MMFR0_EL1 for the boot-time CPU contract gate.
[[nodiscard]] inline auto id_aa64mmfr0() noexcept -> std::uint64_t {
  return arch::id_aa64mmfr0();
}

// Speculation-barrier features, decoded once by the boot contract gate.
// The boot report and the guest-facing SMCCC workaround answers both
// read this, so they cannot disagree about what the PE reported.
inline void adopt_speculation_state() noexcept {
  arch::adopt_speculation_state();
}

[[nodiscard]] inline auto speculation() noexcept -> const arch::SpeculationState& {
  return arch::speculation();
}

static_assert(board::active::kCpuAffinity.size() == kMaxCpus);

// MPIDR affinity of a core: what PSCI CPU_ON and GIC routing take.
[[nodiscard]] inline auto affinity_of(CpuId core) noexcept -> std::uint64_t {
  return board::active::kCpuAffinity[core.raw()];
}

// The MPIDR a guest reads at EL1 — per-vCPU, installed on switch-in.
inline void write_vmpidr(std::uint64_t vcpu) noexcept {
  arch::write_vmpidr(vcpu);
}

// The hypervisor's outbound firmware conduit (SMCCC over SMC). The
// guest-facing PSCI emulation uses HVC and does not come through here.
[[nodiscard]] inline auto smc_call(std::uint64_t fid, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3) noexcept
    -> std::uint64_t {
  return arch::smc_call(fid, a1, a2, a3);
}

} // namespace nova::cpu
