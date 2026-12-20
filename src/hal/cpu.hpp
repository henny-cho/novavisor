#pragma once

// Physical-CPU facade: core identity and the core count the board is built for.

#include "hal/arch/active/cpu.hpp"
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

using arch::adopt_speculation_state;
using arch::id_aa64mmfr0;
using arch::secondary_entry_pa;
using arch::smc_call;
using arch::speculation;
using arch::wait_for_interrupt;
using arch::write_vmpidr;

static_assert(board::active::kCpuAffinity.size() == kMaxCpus);

// MPIDR affinity of a core: what PSCI CPU_ON and GIC routing take.
[[nodiscard]] inline auto affinity_of(CpuId core) noexcept -> std::uint64_t {
  return board::active::kCpuAffinity[core.raw()];
}

// Terminal state of every stop path.
[[noreturn]] inline void halt() noexcept {
  for (;;) {
    wait_for_interrupt();
  }
}

} // namespace nova::cpu
