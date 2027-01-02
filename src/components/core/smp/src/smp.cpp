// Secondary power-on. Every shared table exists before CPU_ON is issued, so a secondary brings up only its
// banked state (the assembly root runs it through the same per-core flows), then enters its scheduler.

#include "smp/smp.hpp"

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/abi/psci.h"
#include "nova/poll.hpp"
#include "smp_internal.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::smp {

void hold_back() noexcept {
  if (!gic::mask_ppi(kCrossCallSgi)) {
    panic::fail("[smp] GIC cannot hold back SGI ", console::Dec{kCrossCallSgi});
  }
}

void init_cpu() noexcept {
  gic::enable_ppi(kCrossCallSgi);
  hold_back(); // a GIC that cannot is found here, not when a guest floods
  gic::enable_ppi(kCrossCallSgi);
}

void announce_online() noexcept {
  g_online.local().store(true, std::memory_order_release);
}

void start_secondaries() noexcept {
  const std::uint64_t entry = cpu::secondary_entry_pa();

  for (std::size_t i = 1; const auto core = cpu::CpuId::from(i); ++i) {
    // PSCI takes an MPIDR affinity, not a dense index; they differ on a multi-cluster part. The
    // context id stays the dense index, which boot.S publishes into TPIDR_EL2 for cpu::id().
    const std::uint64_t ret = cpu::smc_call(PSCI_FN_CPU_ON | PSCI_FN_SMC64, cpu::affinity_of(*core), entry, i);
    if (ret != PSCI_SUCCESS) {
      console::line("[smp] core ", *core, " CPU_ON failed — continuing without it\n");
      continue;
    }

    if (poll_until(timer::Budget{kOnlineWaitUs}, [core] { return online(*core); })) {
      console::line("[smp] core ", *core, " online\n");
    } else {
      console::line("[smp] core ", *core, " did not come online\n");
    }
  }
}

} // namespace nova::smp
