#pragma once

// Platform bring-up that precedes every component, and the GIC join each core makes for itself.

#include "boot_contract.hpp"
#include "guest_config.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/trace.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova {

// The calling core's redistributor and CPU interface; a core without a usable redistributor never joins.
inline void join_gic() noexcept {
  if (!gic::init_cpu()) {
    panic::refuse_core("no usable redistributor");
  }
}

// The console reports the contract gate, the adopted timebase stamps the trace rings, every SPI/PPI
// programmer and the panic-stop SGI need the GIC, and the guest table exists before its first reader.
struct boot_component {
  constexpr static auto CONSOLE     = flow::action<"boot_console">([]() noexcept { console::ensure_enabled(); });
  constexpr static auto CONTRACT    = flow::action<"boot_contract">([]() noexcept { boot_contract::enforce(); });
  constexpr static auto TRACE       = flow::action<"boot_trace">([]() noexcept { trace_place(); });
  constexpr static auto GIC         = flow::action<"boot_gic">([]() noexcept {
    gic::init_distributor();
    join_gic();
  });
  constexpr static auto GUEST_TABLE = flow::action<"boot_guest_table">([]() noexcept { project::init_guest_table(); });

  constexpr static auto config =
      cib::config(cib::extend<cib::EarlyRuntimeInit>(*CONSOLE >> *CONTRACT >> *TRACE >> *GIC >> *GUEST_TABLE));
};

} // namespace nova
