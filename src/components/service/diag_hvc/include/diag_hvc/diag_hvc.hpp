#pragma once

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

// Guest-reachable diagnostics: EL2 self-fault and IRQ latency sample.
// Composed only when NOVA_DIAG is on; otherwise both IDs stay unclaimed.
struct diag_hvc_component {
  static void handle_hvc(HvcCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcService>(&diag_hvc_component::handle_hvc));
};

} // namespace nova
