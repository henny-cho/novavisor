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

} // namespace nova::fp
