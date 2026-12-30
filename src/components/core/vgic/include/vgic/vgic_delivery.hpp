#pragma once

// Pure vGICv3 delivery: multiplexes each vCPU's pending bitmap (vgic_model.hpp) onto a shadow of the ICH list
// registers; refill() moves deliverable INTIDs into free LRs in priority order (Arm IHI 0069).

#include "nova/bounded_vec.hpp"
#include "vgic/vgic_model.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace nova::vgic {

// Architectural maxima.
inline constexpr std::size_t kMaxLrs        = 16;
inline constexpr std::size_t kMaxActiveRegs = 4;

// --- ICH_LR<n>_EL2 field encoding --------------------------------------------
// Field positions come from the shared GICv3 register header, which the workbench bridge decodes too.

inline constexpr std::uint64_t kLrStateMask     = NOVA_ICH_LR_STATE_MASK;
inline constexpr std::uint64_t kLrStatePending  = NOVA_ICH_LR_STATE_PENDING;
inline constexpr std::uint64_t kLrStateActive   = NOVA_ICH_LR_STATE_ACTIVE;
inline constexpr std::uint64_t kLrGroup1        = NOVA_ICH_LR_GROUP1;
inline constexpr std::uint64_t kLrPriorityShift = NOVA_ICH_LR_PRIORITY_SHIFT;
inline constexpr std::uint64_t kLrEoi           = NOVA_ICH_LR_EOI;
inline constexpr std::uint64_t kLrVintidMask    = NOVA_ICH_LR_VINTID_MASK;

[[nodiscard]] constexpr auto make_lr(std::uint32_t vintid, std::uint8_t priority, bool maintenance_eoi = false) noexcept
    -> std::uint64_t {
  return kLrStatePending | kLrGroup1 | (static_cast<std::uint64_t>(priority) << kLrPriorityShift) |
         (maintenance_eoi ? kLrEoi : 0U) | vintid;
}

// True while the entry is pending or active — the guest has not
// finished consuming it.
[[nodiscard]] constexpr auto lr_in_flight(std::uint64_t lr) noexcept -> bool {
  return (lr & kLrStateMask) != 0U;
}

[[nodiscard]] constexpr auto lr_vintid(std::uint64_t lr) noexcept -> std::uint32_t {
  return static_cast<std::uint32_t>(lr & kLrVintidMask);
}

// The LR a refill writes, read back through its accessors. Group 1 is unconditional, and EOI maintenance is
// armed only on request: an unrequested one re-enters EL2 on every guest deactivate.
static_assert(
    [] {
      const std::uint64_t injected = make_lr(27, 0x80);
      return (injected & kLrStateMask) == kLrStatePending && lr_in_flight(injected) && (injected & kLrGroup1) != 0U &&
             ((injected >> kLrPriorityShift) & 0xFFU) == 0x80U && lr_vintid(injected) == 27U &&
             (injected & kLrEoi) == 0U && (make_lr(27, 0x80, true) & kLrEoi) != 0U &&
             !lr_in_flight(0U); // a zero slot is free
    }(),
    "an injected list register carries the INTID and priority it was built from, as Group 1");

// --- Per-VCPU state ----------------------------------------------------------

// Full per-VCPU virtual interrupt state: the emulated redistributor
// (register model) plus the shadows of the interface registers a guest
// changes by itself, which hold them while the VCPU is not resident.
struct CpuState {
  RedistState                        redist;
  std::array<std::uint64_t, kMaxLrs> lr{};
  std::uint64_t                      vmcr = 0;    // ICH_VMCR_EL2: its priority mask and group enable
  std::array<std::uint32_t, kMaxLrs> lr_source{}; // DistState::spi_source, travelling with the LR
  // ICH_AP1R<n>_EL2, the priorities taken and not ended: left in the core, they would mask the next vCPU's interrupts.
  std::array<std::uint64_t, kMaxActiveRegs> active{};
  // The publisher turn `lr` and `vmcr` were last matched to the hardware
  // at — a lower bound, since the refresh ran after it. Zero
  // until this VCPU has been resident: the shadow is only the truth as
  // of some moment, and a reader has no other way to know which.
  std::uint64_t synced_at = 0;
};

// EOI'd LRs of the shadow the caller synced (EISR bit i: LR i invalid-with-EOI): each is emptied, and those a
// physical interrupt stood behind are reported so it can be re-armed.
struct Eoi {
  std::uint32_t virtual_intid  = 0;
  std::uint32_t physical_intid = 0;
};

struct EoiHarvest {
  BoundedVec<Eoi, kMaxLrs> sourced;
  std::uint64_t            cleared = 0;
};

[[nodiscard]] inline auto harvest_eois(CpuState& cpu, std::uint64_t eisr, std::size_t lr_count) noexcept -> EoiHarvest {
  EoiHarvest harvest{};
  for (std::size_t i = 0; i < lr_count && i < cpu.lr.size(); ++i) {
    if ((eisr & (1ULL << i)) == 0U) {
      continue;
    }
    if (const std::uint32_t source = std::exchange(cpu.lr_source[i], 0U); source != 0U) {
      // An entry per LR: it cannot be full.
      static_cast<void>(harvest.sourced.push({.virtual_intid = lr_vintid(cpu.lr[i]), .physical_intid = source}));
    }
    cpu.lr[i] = 0;
    harvest.cleared |= 1ULL << i;
  }
  return harvest;
}

// --- Delivery -----------------------------------------------------------------

// Pending INTIDs the guest will take: the enable bit is the only gate. Every LR is Group 1 whatever IGROUPR
// says, so a secure-convention guest (Zephyr writes IGROUPR0 = 0) still receives under DS = 1.
[[nodiscard]] inline auto deliverable(const RedistState& r) noexcept -> std::uint32_t {
  return r.pending & r.isenabler0;
}

// Pending SPIs (bit i = INTID 32+i) this vCPU may take: gated by the
// per-VM enable bank and routed here by IROUTER (spi_target's clamp
// keeps out-of-range routes on vCPU 0).
[[nodiscard]] inline auto spi_deliverable(const DistState& d, std::uint32_t vcpu, std::size_t vcpus) noexcept
    -> std::uint32_t {
  std::uint32_t routed = 0;
  for (std::uint32_t i = 0; i < kNumSpis; ++i) {
    routed |= (spi_target(d, kNumPrivate + i, vcpus) == vcpu ? 1U : 0U) << i;
  }
  return d.spi_pending & d.spi_enabled & routed;
}

struct Refill {
  bool overflow = false; // an INTID not yet in an LR found none free: the caller arms UIE
  bool signals  = false; // a vIRQ pends in an LR, or an enabled one waits behind them: what ends the vCPU's wfi
};

// Move deliverable pending INTIDs, private and routed here, into free LRs, lowest priority value then INTID first. One
// already in an LR stays pending and gets EOI maintenance on that LR instead of UIE, which QEMU raises at once while
// LRs are free; the guest's deactivate then re-runs this refill even on a vCPU that never reaches wfi.
[[nodiscard]] inline auto refill(CpuState& c, DistState& dist, std::size_t lr_count, std::uint32_t vcpu,
                                 std::size_t vcpus) noexcept -> Refill {
  constexpr std::uint32_t kPriorityLimit = 0x100; // above every 8-bit priority

  // The deliverable and in-flight sets are invariant across iterations
  // except for the bits this loop itself consumes — compute both once
  // (route resolution walks every SPI, the in-flight scan every LR) and
  // track consumption locally instead of re-deriving them per INTID.
  std::uint64_t inflight = 0;
  for (std::size_t i = 0; i < lr_count; ++i) {
    if (lr_in_flight(c.lr[i])) {
      const std::uint32_t id = lr_vintid(c.lr[i]);
      if (id < kMaxIntid) {
        inflight |= 1ULL << id;
      }
    }
  }
  const std::uint32_t priv       = deliverable(c.redist);
  const std::uint32_t spis       = spi_deliverable(dist, vcpu, vcpus);
  const std::uint64_t wanted     = (static_cast<std::uint64_t>(spis) << kNumPrivate) | priv;
  std::uint64_t       candidates = wanted & ~inflight;

  if ((wanted & inflight) != 0U) {
    for (std::size_t i = 0; i < lr_count; ++i) {
      const std::uint32_t id = lr_vintid(c.lr[i]);
      if (lr_in_flight(c.lr[i]) && id < kMaxIntid && (wanted & (1ULL << id)) != 0U) {
        c.lr[i] |= kLrEoi;
      }
    }
  }

  for (;;) {
    std::uint32_t best      = kMaxIntid;
    std::uint32_t best_prio = kPriorityLimit;
    for (std::uint64_t bits = candidates; bits != 0U; bits &= bits - 1U) {
      const auto         id   = static_cast<std::uint32_t>(std::countr_zero(bits));
      const std::uint8_t prio = id >= kNumPrivate ? dist.spi_prio[id - kNumPrivate] : c.redist.prio[id];
      if (prio < best_prio) {
        best      = id;
        best_prio = prio;
      }
    }
    if (best == kMaxIntid) {
      break; // nothing left that is not already in flight
    }

    std::size_t slot = lr_count;
    for (std::size_t i = 0; i < lr_count; ++i) {
      if (!lr_in_flight(c.lr[i])) {
        slot = i;
        break;
      }
    }
    if (slot == lr_count) {
      return {.overflow = true, .signals = true}; // all LRs busy — maintenance IRQ refills later
    }
    const std::uint32_t source = best >= kNumPrivate ? std::exchange(dist.spi_source[best - kNumPrivate], 0U) : 0U;
    c.lr_source[slot]          = source;
    c.lr[slot]                 = make_lr(best, static_cast<std::uint8_t>(best_prio), source != 0U);
    candidates &= ~(1ULL << best);
    if (best < kNumPrivate) {
      c.redist.pending &= ~(1U << best);
    } else {
      dist.spi_pending &= ~(1U << (best - kNumPrivate));
    }
  }
  // No distinct candidate remains; a duplicate waits for a later refill, and still counts as pending.
  bool signals = (wanted & inflight) != 0U;
  for (std::size_t i = 0; i < lr_count; ++i) {
    signals = signals || (c.lr[i] & kLrStatePending) != 0U;
  }
  return {.signals = signals};
}

// A vCPU going off hands the VM back the SPIs its list registers hold, acknowledged or not: only an EOI reopens
// the source behind one. IROUTER picks who takes them next.
constexpr auto return_spis(CpuState& c, DistState& d) noexcept -> bool {
  bool returned = false;
  for (std::size_t i = 0; i < c.lr.size(); ++i) {
    const std::uint32_t id = lr_vintid(c.lr[i]);
    if (lr_in_flight(c.lr[i]) && id >= kNumPrivate && id < kMaxIntid) {
      d.spi_pending |= 1U << (id - kNumPrivate);
      returned = true;
      if (c.lr_source[i] != 0U) {
        d.spi_source[id - kNumPrivate] = c.lr_source[i]; // one posted behind an unsourced copy keeps its own
      }
    }
    c.lr[i]        = 0;
    c.lr_source[i] = 0;
  }
  return returned;
}

} // namespace nova::vgic
