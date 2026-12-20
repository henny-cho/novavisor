// The entry points boot.S branches to, shared by every profile; nexus.hpp names the composition they run.

#include "nexus.hpp"

extern "C" [[noreturn]] void novavisor_main() noexcept;
extern "C" [[noreturn]] void novavisor_secondary() noexcept;

// The boot core, BSS zeroed and EL2 Stage 1 on, runs each phase in turn; the composed components place
// their own actions in phases 2–5:
//   1. EarlyRuntimeInit → platform bring-up (boot_component): console, contract gate, trace,
//                         GIC distributor and this core's interface, guest table.
//   2. RuntimeInit      → state every core shares, built once here.
//   3. PerCpuInit       → this core's banked registers.
//   4. PerCpuOnline     → what this core announces, after every banked init is done.
//   5. RuntimeStart     → go-live, ordered by the boot milestones (announced, cores online, observable).
//   6. MainLoop         → core_vcpu_component: ERET into EL1 ([[noreturn]]).
void novavisor_main() noexcept {
  nova::ProjectNexus::init();
  flow::run<cib::EarlyRuntimeInit>();
  flow::run<cib::RuntimeInit>();
  flow::run<nova::PerCpuInit>();
  flow::run<nova::PerCpuOnline>();
  flow::run<cib::RuntimeStart>();
  for (;;) {
    flow::run<cib::MainLoop>();
  }
}

// A secondary the boot core powered on in RuntimeStart: match the boot PE, join the GIC, bring up its own
// banked state and schedule, through the same per-core flows the boot core ran.
void novavisor_secondary() noexcept {
  nova::boot_contract::enforce_cpu();
  nova::join_gic();
  flow::run<nova::PerCpuInit>();
  flow::run<nova::PerCpuOnline>();
  for (;;) {
    flow::run<cib::MainLoop>();
  }
}
