#pragma once

// Pure vGICv3 delivery: multiplexes each vCPU's pending bitmap (vgic_model.hpp) onto a shadow of the ICH list
// registers; refill() moves deliverable INTIDs into free LRs in priority order (Arm IHI 0069).

#include "vgic/vgic_model.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nova::vgic {

inline constexpr std::size_t kMaxLrs = 16; // architectural maximum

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
  std::uint64_t                      vmcr = 0; // ICH_VMCR_EL2: its priority mask and group enable
  struct EoiToken {
    std::uint32_t virtual_intid  = 0;
    std::uint32_t physical_intid = 0;
    std::uint64_t generation     = 0;

    [[nodiscard]] constexpr auto valid() const noexcept -> bool { return generation != 0U; }
  };
  std::array<EoiToken, kMaxLrs> lr_token{};
  // The publisher turn `lr` and `vmcr` were last matched to the hardware
  // at — a lower bound, since the refresh ran after it. Zero
  // until this VCPU has been resident: the shadow is only the truth as
  // of some moment, and a reader has no other way to know which.
  std::uint64_t synced_at = 0;
};

using EoiToken = CpuState::EoiToken;

[[nodiscard]] constexpr auto take_eoi_token(CpuState& cpu, std::size_t slot) noexcept -> EoiToken {
  if (slot >= cpu.lr_token.size()) {
    return {};
  }
  const EoiToken token = cpu.lr_token[slot];
  cpu.lr_token[slot]   = {};
  return token;
}

// ISPENDR-word mask of SPIs holding a live EoI token: these must
// survive a guest ICPENDR1 clear (the token still owes a device EOI).
[[nodiscard]] constexpr auto pending_token_mask(std::span<const EoiToken> spi_tokens) noexcept -> std::uint32_t {
  std::uint32_t mask = 0;
  for (std::size_t i = 0; i < spi_tokens.size(); ++i) {
    mask |= (spi_tokens[i].valid() ? 1U : 0U) << i;
  }
  return mask;
}

// Exactly the SPIs still owing a device EOI are protected, and only the
// generation says so — an entry whose intids look plausible but whose
// generation is zero is a cleared slot, and protecting it would pin a
// pending bit no EOI will ever release.
static_assert(
    [] {
      std::array<EoiToken, kNumSpis> tokens{};
      const bool                     cleared = pending_token_mask(tokens) == 0U;                      // no live token
      const bool                     absent  = pending_token_mask(std::span<const EoiToken>{}) == 0U; // no SPI bank

      tokens[0]       = {.virtual_intid = 32, .physical_intid = 32, .generation = 1};
      tokens[5]       = {.virtual_intid = 37, .physical_intid = 37, .generation = 2};
      tokens[31]      = {.virtual_intid = 63, .physical_intid = 63, .generation = 3};
      tokens[7]       = {.virtual_intid = 39, .physical_intid = 39, .generation = 0}; // not a token
      const bool live = pending_token_mask(tokens) == ((1U << 0U) | (1U << 5U) | (1U << 31U));
      for (std::uint32_t i = 0; i < kNumSpis; ++i) {
        tokens[i] = {.virtual_intid = kNumPrivate + i, .physical_intid = kNumPrivate + i, .generation = 1};
      }
      return cleared && absent && live && pending_token_mask(tokens) == ~0U; // a full bank protects the whole word
    }(),
    "a live EoI token protects its SPI's pending bit against a guest clear, and nothing else does");

// Harvest EOI'd LRs from the shadow the caller synced (EISR bit i: LR i invalid-with-EOI): consume each slot's
// token, zero the shadow LR, and report the emptied slots in `cleared` for the hardware copies.
struct EoiHarvest {
  std::array<EoiToken, kMaxLrs> tokens{};
  std::size_t                   count   = 0;
  std::uint64_t                 cleared = 0;
};

[[nodiscard]] constexpr auto harvest_eois(CpuState& cpu, std::uint64_t eisr, std::size_t lr_count) noexcept
    -> EoiHarvest {
  EoiHarvest harvest{};
  for (std::size_t i = 0; i < lr_count && i < cpu.lr.size(); ++i) {
    if ((eisr & (1ULL << i)) == 0U) {
      continue;
    }
    const EoiToken token = take_eoi_token(cpu, i);
    if (token.valid()) {
      harvest.tokens[harvest.count++] = token;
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

// Move deliverable pending INTIDs (with a distributor bank, also the vCPU's routed SPIs) into free LRs, lowest
// priority value then INTID first. One already in an LR stays pending and gets EOI maintenance on that LR instead
// of UIE, which QEMU raises at once while LRs are free; the guest's deactivate then re-runs this refill even on a
// vCPU that never reaches wfi.
[[nodiscard]] inline auto refill(CpuState& c, std::size_t lr_count, DistState* dist = nullptr, std::uint32_t vcpu = 0,
                                 std::size_t vcpus = 1, std::array<EoiToken, kNumSpis>* spi_tokens = nullptr) noexcept
    -> Refill {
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
  const std::uint32_t spis       = dist != nullptr ? spi_deliverable(*dist, vcpu, vcpus) : 0U;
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
      const std::uint8_t prio = id >= kNumPrivate ? dist->spi_prio[id - kNumPrivate] : c.redist.prio[id];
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
    EoiToken token{};
    if (best >= kNumPrivate && spi_tokens != nullptr) {
      token                             = (*spi_tokens)[best - kNumPrivate];
      (*spi_tokens)[best - kNumPrivate] = {};
    }
    c.lr_token[slot] = token;
    c.lr[slot]       = make_lr(best, static_cast<std::uint8_t>(best_prio), token.valid());
    candidates &= ~(1ULL << best);
    if (best < kNumPrivate) {
      c.redist.pending &= ~(1U << best);
    } else {
      dist->spi_pending &= ~(1U << (best - kNumPrivate));
    }
  }
  // No distinct candidate remains; a duplicate waits for a later refill, and still counts as pending.
  bool signals = (wanted & inflight) != 0U;
  for (std::size_t i = 0; i < lr_count; ++i) {
    signals = signals || (c.lr[i] & kLrStatePending) != 0U;
  }
  return {.signals = signals};
}

} // namespace nova::vgic
