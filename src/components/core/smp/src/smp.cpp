// Secondary power-on. Every shared table exists before CPU_ON is issued, so a secondary brings up only its
// banked state (the assembly root runs it through the same per-core flows), then enters its scheduler.

#include "smp/smp.hpp"

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/psci.h"
#include "smp_internal.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

// boot.S label — PSCI CPU_ON entry point (EL2 runs flat, PC == PA).
extern "C" void nova_secondary_entry() noexcept;

namespace nova::smp {

void init_cpu() noexcept {
  gic::enable_ppi(kCrossCallSgi);
}

void announce_online() noexcept {
  g_online.local().store(true, std::memory_order_release);
}

void start_secondaries() noexcept {
  const auto entry = reinterpret_cast<std::uint64_t>(&nova_secondary_entry);

  for (std::size_t i = 1; const auto core = cpu::CpuId::from(i); ++i) {
    // PSCI takes an MPIDR affinity, not a dense index; they differ on a multi-cluster part. The
    // context id stays the dense index, which boot.S publishes into TPIDR_EL2 for cpu::id().
    const std::uint64_t ret = cpu::smc_call(PSCI_FN_CPU_ON | PSCI_FN_SMC64, cpu::affinity_of(*core), entry, i);
    if (ret != PSCI_SUCCESS) {
      console::line("[smp] core ", console::Dec{i}, " CPU_ON failed — continuing without it\n");
      continue;
    }

    const std::uint64_t deadline = hyp_timer::deadline_after_ms(kOnlineWaitMs);
    while (!online(*core) && hyp_timer::now() < deadline) {
      // secondary is booting
    }
    if (online(*core)) {
      console::line("[smp] core ", console::Dec{i}, " online\n");
    } else {
      console::line("[smp] core ", console::Dec{i}, " did not come online\n");
    }
  }
}

} // namespace nova::smp
