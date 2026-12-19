#pragma once

// Lazy FP/SIMD ownership: the register file belongs to at most one vCPU, whose bank copy is stale
// while it owns; every other vCPU runs trapped and claims the file on first use.

#include "nova/abi/guest.hpp"

#include <optional>
#include <utility>

namespace nova::fp {

class Ownership {
public:
  // First FP use by `current`: it becomes owner. Returns the previous owner, whose live state must be
  // saved first: empty when the file holds no guest state, `current` itself when the trap was spurious.
  constexpr auto claim(VcpuSlot current) noexcept -> std::optional<VcpuSlot> {
    if (!owner_) {
      owner_ = current;
      return std::nullopt;
    }
    return std::exchange(*owner_, current);
  }

  // Only the owner may touch the file untrapped.
  [[nodiscard]] constexpr auto trap_needed(VcpuSlot resident) const noexcept -> bool { return owner_ != resident; }

  // A reseeded vCPU's live hardware state is garbage: drop ownership so no one ever saves it.
  constexpr void invalidate(VcpuSlot index) noexcept {
    if (owner_ == index) {
      owner_.reset();
    }
  }

private:
  std::optional<VcpuSlot> owner_;
};

// One ownership walk: who traps, what each claim hands back to be saved,
// and what invalidation drops. The last line is the one that matters —
// saving a reseeded VCPU's registers would write a dead guest's state
// into the bank of whatever runs next.
static_assert(
    [] {
      constexpr VcpuSlot kA = VcpuSlot::at<0>();
      constexpr VcpuSlot kB = VcpuSlot::at<1>();
      Ownership          fp;
      const bool         unowned  = fp.trap_needed(kA) && fp.trap_needed(kB); // no owner: every VCPU traps
      const bool         first    = fp.claim(kA) == std::nullopt && !fp.trap_needed(kA) && fp.trap_needed(kB);
      const bool         second   = fp.claim(kB) == kA && fp.trap_needed(kA) && !fp.trap_needed(kB);
      const bool         bounce   = fp.claim(kA) == kB && fp.claim(kB) == kA; // ownership follows preemption
      const bool         spurious = fp.claim(kB) == kB;                       // already owner: nothing to move
      fp.invalidate(kA);                                                      // not the owner: no effect
      const bool kept = !fp.trap_needed(kB);
      fp.invalidate(kB);
      return unowned && first && second && bounce && spurious && kept && fp.trap_needed(kB) &&
             fp.claim(kA) == std::nullopt;
    }(),
    "the FP register file has one owner, and every claim names the state that must be saved first");

} // namespace nova::fp
