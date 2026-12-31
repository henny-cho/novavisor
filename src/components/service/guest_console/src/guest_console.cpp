#include "guest_console/guest_console.hpp"

#include "console_mux/console_mux.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"
#include "vm_power/vm_power.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace nova {
namespace {

// Cap on bytes one PUTS copies out of guest memory.
constexpr std::size_t kMaxPutsLen = 1024;

} // namespace

// A buffer outside the caller's IPA window is refused, so x1 cannot point the UART at EL2 memory.
void guest_console_component::handle_puts(const HvcCall& call) noexcept {
  const auto        ipa     = call.ctx->x[1];
  const auto        req_len = call.ctx->x[2];
  const std::size_t len     = (req_len > kMaxPutsLen) ? kMaxPutsLen : static_cast<std::size_t>(req_len);

  const GuestDescriptor& guest = guest_of(vm_of(call.self));
  if (!guest.contains(ipa, len)) {
    console_mux::guest_diag(vm_of(call.self), "guest_console", "PUTS rejected: buffer outside guest window");
    return;
  }

  const auto pa = static_cast<std::uintptr_t>(guest.to_pa(ipa));
  cache::sync_guest_data(pa, len); // the caller may have written it with its caches off
  console_mux::guest_write(call.self, std::string_view{reinterpret_cast<const char*>(pa), len});
}

void guest_console_component::handle_putc(const HvcCall& call) noexcept {
  console_mux::guest_putc(call.self, static_cast<char>(call.ctx->x[1] & 0xFFU));
}

// Flushes the guest's partial line, prints the untagged exit line the harness greps as one atomic line,
// then stops the whole VM.
void guest_console_component::handle_exit(const HvcCall& call) noexcept {
  console_mux::flush(call.self);
  console::line(kExitLog, console::Dec{call.ctx->x[1]}, "\n");
  vm_power::stop_current(call.self);
}

void guest_console_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(NOVA_HVC_FN_PUTS, &guest_console_component::handle_puts);
  call->declare(NOVA_HVC_FN_PUTC, &guest_console_component::handle_putc);
  call->declare(NOVA_HVC_FN_EXIT, &guest_console_component::handle_exit);
}

} // namespace nova
