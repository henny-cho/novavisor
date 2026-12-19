#pragma once

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

// Guest console hypercalls (PUTS/PUTC/EXIT); every other ID is left for its own subscriber.
struct guest_console_component {
  static void handle_hvc(HvcCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcService>(&guest_console_component::handle_hvc));
};

} // namespace nova
