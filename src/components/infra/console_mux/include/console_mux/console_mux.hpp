#pragma once

// Guest output assembled into per-vCPU line buffers, each completed line one tagged console write
// ("[vm0] ..."), so concurrent VMs never interleave mid-line. A slot is written only on its
// affinity core, so buffers need no lock. Also owns host-input focus across vuart-carrying VMs.

#include "nova/abi/guest.hpp"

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

// Drop the VM's buffered partial lines on warm reset — the caller
// guarantees the VM is quiesced, so no slot writer is live.
void vm_reset(VmId vm) noexcept;

// Focus cycling skips VMs whose boot vCPU is off; the scheduler owns
// that state, so it injects the predicate here (keeps this component
// passive with no scheduler dependency). Unset means "all live".
using LivenessProbe = bool (*)(VcpuSlot slot);
void set_liveness_probe(LivenessProbe probe) noexcept;

// Route one host RX byte to the focused VM; empty when the byte was the focus-switch control,
// consumed here. Single caller: the physical UART IRQ is routed to one core.
inline constexpr char kFocusByte = 0x14; // Ctrl-T
[[nodiscard]] auto    input_route(char c) noexcept -> std::optional<VmId>;

} // namespace nova::console_mux
