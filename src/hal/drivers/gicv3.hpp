#pragma once

// GICv3 distributor and redistributor driver, parameterized on the frame bases a board supplies. Boards bind
// it in their active/gicv3.hpp facade.

#include "hal/arch/active/cpu.hpp"
#include "hal/cpu.hpp"
#include "hal/per_cpu.hpp"
#include "hal/timer.hpp"
#include "nova/arch/gicv3/regs.h"
#include "nova/arch/gicv3/spi.hpp"
#include "nova/poll.hpp"
#include "nova/sync.hpp"

#include <cstdint>
#include <optional>

namespace nova::drivers {

template <typename Config>
struct Gicv3 {
  static auto mmio32(std::uintptr_t address) noexcept -> volatile std::uint32_t* {
    return reinterpret_cast<volatile std::uint32_t*>(address);
  }

  // RWP polls are time-bounded (silicon takes real time, QEMU always reads clear), so a stuck distributor
  // surfaces as a diagnosable failure rather than a hang inside an IRQ handler.
  static constexpr std::uint64_t kRwpTimeoutUs = 10'000;

  // The redistributor wake is the slower handshake of the two: it can
  // involve a power domain coming up, not just a register settling.
  static constexpr std::uint64_t kWakeTimeoutUs = 100'000;

  [[nodiscard]] static auto wait_for_rwp() noexcept -> bool {
    return poll_until(timer::Budget{kRwpTimeoutUs},
                      [] { return (*mmio32(Config::kDistributorBase + NOVA_GICD_CTLR) & NOVA_GICD_CTLR_RWP) == 0U; });
  }

  [[nodiscard]] static auto wait_for_redist_rwp(std::uintptr_t frame) noexcept -> bool {
    return poll_until(timer::Budget{kRwpTimeoutUs},
                      [frame] { return (*mmio32(frame + NOVA_GICR_CTLR) & NOVA_GICR_CTLR_RWP) == 0U; });
  }

  // GICR_TYPER packs Aff3 into bits 31:24 of the high word, while the
  // MPIDR/IROUTER representation keeps Aff3 at bits 39:32.
  static constexpr auto typer_affinity(std::uint64_t affinity) noexcept -> std::uint32_t {
    return static_cast<std::uint32_t>(((affinity >> 32U) & 0xFFU) << 24U | (affinity & 0x00FFFFFFU));
  }

  // Walk to GICR_TYPER.Last, not the CPU count: a build for some PEs must still find its frame, and the stride
  // depends on TYPER.VLPIS. Returns 0 without a frame; the caller reports it once the console exists.
  static auto find_redistributor_frame() noexcept -> std::uintptr_t {
    const std::uint32_t affinity = typer_affinity(arch::cpu_affinity());

    std::uintptr_t frame = Config::kRedistributorBase;
    for (;;) {
      const std::uint32_t typer_lo = *mmio32(frame + NOVA_GICR_TYPER);
      const std::uint32_t typer_hi = *mmio32(frame + NOVA_GICR_TYPER_HI);
      if (typer_hi == affinity) {
        return frame;
      }
      if ((typer_lo & NOVA_GICR_TYPER_LAST) != 0U) {
        return 0;
      }
      frame += arch::gicv3::redistributor_stride(typer_lo);
    }
  }

  // The frame assignment is fixed hardware — resolve the MMIO walk once
  // per core and serve later calls (enable_ppi runs several times per
  // core during bring-up) from the cache. Frame 0 is never a valid
  // redistributor base, so zero marks "unresolved".
  static auto redistributor_frame() noexcept -> std::uintptr_t {
    static constinit PerCpu<std::uintptr_t> frames;

    std::uintptr_t& cached = frames.local();
    if (cached == 0U) {
      cached = find_redistributor_frame(); // stays 0 when this PE has none
    }
    return cached;
  }

  // Scrub inherited distributor state before enabling anything: after TF-A/UEFI, leftover enables and pending
  // bits arrive unclaimed and a still-asserted level SPI livelocks the drain. Bank 0 is the redistributor's.
  [[nodiscard]] static auto scrub_distributor() noexcept -> bool {
    const std::uint32_t banks = arch::gicv3::implemented_banks(distributor_typer());
    for (std::uint32_t bank = 1; bank < banks; ++bank) {
      const std::uint32_t offset                                       = bank * arch::gicv3::kBankStride;
      *mmio32(Config::kDistributorBase + NOVA_GICD_ICENABLER + offset) = ~0U;
      *mmio32(Config::kDistributorBase + NOVA_GICD_ICPENDR + offset)   = ~0U;
      *mmio32(Config::kDistributorBase + NOVA_GICD_ICACTIVER + offset) = ~0U;
    }
    return wait_for_rwp();
  }

  // True when the distributor presents a single security state: with
  // DS=0 the Non-secure EL2 view of IGROUPR/IGRPMODR is RAZ/WI for
  // INTIDs the secure world owns, so grouping is the firmware's job and
  // this driver must not assume its writes took effect.
  static auto single_security_state() noexcept -> bool {
    return (*mmio32(Config::kDistributorBase + NOVA_GICD_CTLR) & NOVA_GICD_CTLR_DS) != 0U;
  }

  // False when a write never settles: nothing the distributor then forwards can be relied on.
  [[nodiscard]] static auto distributor_init() noexcept -> bool {
    // Enable affinity routing first (ARE is a prerequisite for the
    // IROUTER-based routing every SPI uses), scrub, then enable Group 1.
    // Both writes preserve nothing on purpose: the scrub between them
    // means no interrupt can be delivered from inherited state.
    *mmio32(Config::kDistributorBase + NOVA_GICD_CTLR) = NOVA_GICD_CTLR_ARE;
    if (!wait_for_rwp() || !scrub_distributor()) {
      return false;
    }
    *mmio32(Config::kDistributorBase + NOVA_GICD_CTLR) = NOVA_GICD_CTLR_ARE | NOVA_GICD_CTLR_ENABLE_GRP1;
    __asm__ volatile("dsb sy" ::: "memory");
    return wait_for_rwp();
  }

  // Wake this PE's redistributor and scrub its private-interrupt bank.
  // Returns false when the frame is missing or the wake handshake does
  // not complete — with DS=0 GICR_WAKER is a secure register and reads
  // RAZ, so a false negative is impossible but a real hang is caught.
  static auto redistributor_init() noexcept -> bool {
    const std::uintptr_t frame = redistributor_frame();
    if (frame == 0U) {
      return false;
    }
    auto* const waker = mmio32(frame + NOVA_GICR_WAKER);
    *waker            = *waker & ~NOVA_GICR_WAKER_PROCESSOR_SLEEP;
    if (!poll_until(timer::Budget{kWakeTimeoutUs},
                    [waker] { return (*waker & NOVA_GICR_WAKER_CHILDREN_ASLEEP) == 0U; })) {
      return false;
    }

    *mmio32(frame + NOVA_GICR_ICENABLER0) = ~0U; // inherited SGI/PPI state
    *mmio32(frame + NOVA_GICR_ICPENDR0)   = ~0U;
    *mmio32(frame + NOVA_GICR_ICACTIVER0) = ~0U;
    *mmio32(frame + NOVA_GICR_IGROUPR0)   = ~0U; // Non-secure Group 1 (RAZ/WI when DS=0)
    __asm__ volatile("dsb sy" ::: "memory");
    return wait_for_redist_rwp(frame);
  }

  static void enable_ppi(std::uint32_t intid) noexcept {
    const std::uintptr_t frame = redistributor_frame();
    if (frame == 0U) {
      return;
    }
    *mmio32(frame + NOVA_GICR_ISENABLER0) = 1U << intid;
    __asm__ volatile("dsb sy" ::: "memory"); // callers rely on delivery right after
  }

  static auto mask_ppi(std::uint32_t intid) noexcept -> bool {
    const std::uintptr_t frame = redistributor_frame();
    if (frame == 0U) {
      return false;
    }
    *mmio32(frame + NOVA_GICR_ICENABLER0) = 1U << intid;
    __asm__ volatile("dsb sy" ::: "memory");
    return wait_for_redist_rwp(frame) && (*mmio32(frame + NOVA_GICR_ISENABLER0) & (1U << intid)) == 0U;
  }

  // GICD_TYPER is boot-constant hardware identification — read it once
  // instead of on every SPI operation (the level-SPI rearm path issues
  // two per guest EOI). Benign if two cores race the first read.
  static auto distributor_typer() noexcept -> std::uint32_t {
    static std::uint32_t typer = 0;
    if (typer == 0U) {
      typer = *mmio32(Config::kDistributorBase + NOVA_GICD_TYPER);
    }
    return typer;
  }

  // Register view for one SPI; nothing when the INTID is out of range or unimplemented on this distributor.
  static auto resolve_spi(std::uint32_t intid) noexcept -> std::optional<arch::gicv3::SpiRegisters> {
    return arch::gicv3::spi_implemented(intid, distributor_typer()) ? arch::gicv3::spi_registers(intid) : std::nullopt;
  }

  // Serializes read-modify-writes of shared GICD words (IGROUPR and IGRPMODR cover 32 INTIDs, ICFGR 16):
  // device assignment configures SPIs from whichever core owns the VM.
  static auto config_lock() noexcept -> sync::SpinLock& {
    static sync::SpinLock lock;
    return lock;
  }

  static auto configure_spi(std::uint32_t intid, cpu::CpuId core, arch::gicv3::SpiTrigger trigger) noexcept -> bool {
    const std::optional<arch::gicv3::SpiRegisters> registers = resolve_spi(intid);
    if (!registers) {
      return false;
    }
    sync::Guard guard{config_lock()};

    *mmio32(Config::kDistributorBase + registers->disable_offset) = registers->bit;
    if (!wait_for_rwp()) {
      return false;
    }

    // Non-secure Group 1 = IGROUPR set, IGRPMODR clear. Both are RAZ/WI
    // for secure-owned INTIDs when DS=0, so verify the group actually
    // took and refuse the SPI otherwise — silently returning success
    // would leave the interrupt going to EL3 as an FIQ we never see.
    *mmio32(Config::kDistributorBase + registers->group_offset) |= registers->bit;
    auto* const grpmod = mmio32(Config::kDistributorBase + registers->grpmod_offset);
    *grpmod            = *grpmod & ~registers->bit;
    const bool grouped = (*mmio32(Config::kDistributorBase + registers->group_offset) & registers->bit) != 0U &&
                         (*grpmod & registers->bit) == 0U;
    if (!grouped) {
      return false; // firmware owns this INTID's security state
    }

    *reinterpret_cast<volatile std::uint8_t*>(Config::kDistributorBase + NOVA_GICD_IPRIORITYR + intid) =
        arch::gicv3::kDefaultPriority;

    auto* const         config = mmio32(Config::kDistributorBase + registers->config_offset);
    const std::uint32_t edge   = trigger == arch::gicv3::SpiTrigger::kEdge ? registers->edge_bit : 0U;
    *config                    = (*config & ~registers->edge_bit) | edge;

    *reinterpret_cast<volatile std::uint64_t*>(Config::kDistributorBase + registers->route_offset) =
        cpu::affinity_of(core);
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
  }

  // Stop an INTID nobody claims from re-arriving: disable it and clear any pending/active state it left
  // behind. SGIs and PPIs are disabled at this PE's redistributor, SPIs at the distributor.
  static auto quarantine(std::uint32_t intid) noexcept -> bool {
    if (intid < arch::gicv3::kSpiIntidBase) {
      const std::uintptr_t frame = redistributor_frame();
      if (frame == 0U) {
        return false;
      }
      *mmio32(frame + NOVA_GICR_ICENABLER0) = 1U << intid;
      *mmio32(frame + NOVA_GICR_ICPENDR0)   = 1U << intid;
      *mmio32(frame + NOVA_GICR_ICACTIVER0) = 1U << intid;
      __asm__ volatile("dsb sy" ::: "memory");
      return wait_for_redist_rwp(frame);
    }
    const std::optional<arch::gicv3::SpiRegisters> registers = resolve_spi(intid);
    if (!registers) {
      return false;
    }
    *mmio32(Config::kDistributorBase + registers->disable_offset)  = registers->bit;
    *mmio32(Config::kDistributorBase + registers->clear_offset)    = registers->bit;
    *mmio32(Config::kDistributorBase + registers->deactive_offset) = registers->bit;
    __asm__ volatile("dsb sy" ::: "memory");
    return wait_for_rwp();
  }

  static auto mask_spi(std::uint32_t intid) noexcept -> bool {
    const std::optional<arch::gicv3::SpiRegisters> registers = resolve_spi(intid);
    if (!registers) {
      return false;
    }
    *mmio32(Config::kDistributorBase + registers->disable_offset) = registers->bit;
    return wait_for_rwp();
  }

  static auto unmask_spi(std::uint32_t intid) noexcept -> bool {
    const std::optional<arch::gicv3::SpiRegisters> registers = resolve_spi(intid);
    if (!registers) {
      return false;
    }
    *mmio32(Config::kDistributorBase + registers->enable_offset) = registers->bit;
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
  }

  static auto clear_pending_spi(std::uint32_t intid) noexcept -> bool {
    const std::optional<arch::gicv3::SpiRegisters> registers = resolve_spi(intid);
    if (!registers) {
      return false;
    }
    *mmio32(Config::kDistributorBase + registers->clear_offset) = registers->bit;
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
  }

  static auto enable_spi(std::uint32_t intid, cpu::CpuId core, arch::gicv3::SpiTrigger trigger) noexcept -> bool {
    return configure_spi(intid, core, trigger) && unmask_spi(intid);
  }
};

} // namespace nova::drivers
