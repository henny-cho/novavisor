#pragma once

// Guest output assembled into per-vCPU line buffers, each completed line one tagged console write
// ("[vm0] ..."), so concurrent VMs never interleave mid-line. A slot is written only on its
// affinity core, so buffers need no lock. Also owns host-input focus across vuart-carrying VMs, and
// the per-VM budget of EL2 lines a guest can cause (guest_diag).

#include "console_mux/diag_model.hpp"
#include "contracts/vm_reset.hpp"
#include "hal/console.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <optional>
#include <string_view>

namespace nova::console_mux {

// Append guest bytes to the slot's line buffer; every completed line
// leaves as one tagged console write. '\r' is dropped, an over-long
// line is flushed early.
void guest_write(VcpuSlot slot, std::string_view sv) noexcept;
void guest_putc(VcpuSlot slot, char c) noexcept;

// Emit whatever the slot has buffered (untagged partial tails would
// otherwise be lost when the vCPU retires).
void flush(VcpuSlot slot) noexcept;

// Focus cycling skips VMs whose boot vCPU is off. The scheduler owns that state and writes into this
// component, so it injects the predicate rather than being depended on. Unset means "all live".
using LivenessProbe = bool (*)(VcpuSlot slot);
void set_liveness_probe(LivenessProbe probe) noexcept;

// Route one host RX byte to the focused VM; empty when the byte was the focus-switch control,
// consumed here. Single caller: the physical UART IRQ is routed to one core.
inline constexpr char kFocusByte = 0x14; // Ctrl-T
[[nodiscard]] auto    input_route(char c) noexcept -> std::optional<VmId>;

// Charge one guest-triggered EL2 line to `vm`'s budget.
[[nodiscard]] auto admit_diag(VmId vm) noexcept -> DiagVerdict;

// One EL2 line a guest caused, as [<source>] VM n ..., rate-limited per VM so no guest floods the console or
// spends another VM's budget.
template <typename... Parts>
void guest_diag(VmId vm, std::string_view source, Parts... parts) noexcept {
  const DiagVerdict verdict = admit_diag(vm);
  if (verdict.dropped != 0) { // the budget is the VM's, across sources, so its owner reports it
    console::line("[mux] VM ", console::Dec{vm.raw()}, " ", console::Dec{verdict.dropped},
                  " guest diagnostics suppressed\n");
  }
  if (verdict.print) {
    console::line("[", source, "] VM ", console::Dec{vm.raw()}, " ", parts..., "\n");
  }
}

} // namespace nova::console_mux

namespace nova {

struct console_mux_component {
  // Drops the VM's partial lines; the VM is quiesced, so no slot writer is live.
  static void on_vm_reset(VmResetCall* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<VmResetService>(&console_mux_component::on_vm_reset));
};

} // namespace nova
