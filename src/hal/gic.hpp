#pragma once

// Physical interrupt-controller facade: components bind to the active board's GIC only here.
// The EL2 virtual CPU interface has its own facade, hal/gic_virt.hpp.

#include "hal/arch/active/icc.hpp"
#include "hal/board/active/gicv3.hpp"
#include "hal/cpu.hpp"
#include "nova/arch/gicv3/sgi.hpp"
#include "nova/arch/gicv3/spi.hpp"
#include "nova/panic.hpp"

#include <cstddef>
#include <cstdint>

namespace nova::gic {

using SpiTrigger = arch::gicv3::SpiTrigger;

// INTIDs 1020..1023 are architecturally special (spurious et al.): never dispatch or EOI them.
inline constexpr std::uint32_t kSpecialIntidBase = arch::gicv3::kSpecialIntidBase;

// This core's redistributor and physical CPU interface, run by every core on itself before its banked init.
// False when the redistributor is missing or does not wake: interrupts cannot work on this core.
[[nodiscard]] inline auto init_cpu() noexcept -> bool {
  const bool ok = board::active::Gicv3::redistributor_init();
  arch::icc::init();
  // The panic-stop SGI is deliverable on every PE from cold boot: it keeps a first failure's report
  // free of neighbor output.
  board::active::Gicv3::enable_ppi(kPanicStopSgi);
  return ok;
}

// The system-wide distributor, once on the boot core: inherited state is scrubbed before Group 1 is enabled.
// False when a write never settles.
[[nodiscard]] inline auto init_distributor() noexcept -> bool {
  return board::active::Gicv3::distributor_init();
}

// True when the distributor runs in a single security state. With two, the group registers are
// firmware-owned (RAZ/WI to NS EL2) and SPI grouping is what the firmware set up.
[[nodiscard]] inline auto single_security_state() noexcept -> bool {
  return board::active::Gicv3::single_security_state();
}

// Disable an INTID nobody claims and clear its pending/active state (an SGI or PPI at this PE): without
// this a still-asserted level source re-arrives forever.
[[nodiscard]] inline auto quarantine(std::uint32_t intid) noexcept -> bool {
  return board::active::Gicv3::quarantine(intid);
}

// Enable a private interrupt (SGI/PPI, INTID 0..31) for this PE.
inline void enable_ppi(std::uint32_t intid) noexcept {
  board::active::Gicv3::enable_ppi(intid);
}

// Hold a private interrupt (SGI/PPI) back from this PE: one that arrives meanwhile stays pending. False when this
// GIC keeps it enabled, as it may an SGI.
[[nodiscard]] inline auto mask_ppi(std::uint32_t intid) noexcept -> bool {
  return board::active::Gicv3::mask_ppi(intid);
}

// Route a shared peripheral interrupt to one core and enable it. GICD state is system-wide and not
// serialized.
[[nodiscard]] inline auto enable_spi(std::uint32_t intid, cpu::CpuId target,
                                     SpiTrigger trigger = SpiTrigger::kLevel) noexcept -> bool {
  return board::active::Gicv3::enable_spi(intid, target, trigger);
}

[[nodiscard]] inline auto configure_spi(std::uint32_t intid, cpu::CpuId target,
                                        SpiTrigger trigger = SpiTrigger::kLevel) noexcept -> bool {
  return board::active::Gicv3::configure_spi(intid, target, trigger);
}

// False when the distributor did not take it: the interrupt may still arrive.
[[nodiscard]] inline auto mask_spi(std::uint32_t intid) noexcept -> bool {
  return board::active::Gicv3::mask_spi(intid);
}

[[nodiscard]] inline auto unmask_spi(std::uint32_t intid) noexcept -> bool {
  return board::active::Gicv3::unmask_spi(intid);
}

[[nodiscard]] inline auto clear_pending_spi(std::uint32_t intid) noexcept -> bool {
  return board::active::Gicv3::clear_pending_spi(intid);
}

// Send an SGI to another core (EL2 cross-call IPI).
inline void send_sgi(cpu::CpuId target, std::uint32_t intid) noexcept {
  if (intid >= arch::gicv3::kSgiCount) {
    return;
  }
  const std::uint64_t affinity = cpu::affinity_of(target);
  if (!arch::gicv3::sgi_target_supported(affinity)) {
    return;
  }
  arch::icc::send_sgi(affinity, intid);
}

// Ask every other PE to park at its next trap (hal/panic.hpp). Best effort: a core spinning in EL2 with
// interrupts masked does not take it; cores running guests or waiting in wfi do.
inline void broadcast_panic_stop() noexcept {
  const cpu::CpuId me = cpu::id();
  for (std::size_t i = 0; const auto core = cpu::CpuId::from(i); ++i) {
    if (*core != me) {
      send_sgi(*core, kPanicStopSgi);
    }
  }
}

// Physical interrupt handshake for the EL2 IRQ handler.
using arch::icc::ack;
using arch::icc::eoi;

} // namespace nova::gic
