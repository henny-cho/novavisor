#pragma once

// The board's one DMA device as its owner VM drives it. The detach and attach sequences between two states need
// none of their own: the owner's lifecycle runs them on one core, and a failure from another core wins, since
// each step leaves only the state it expects.
//
//   kQuiesced --activate--> kActive --drain--> kDraining --settle--> kQuiesced
//   any but kUnavailable --fail--> kFailed, which nothing leaves

#include "nova/abi/guest.hpp"

#include <cstdint>
#include <optional>

namespace nova::dma_device {

enum class State : std::uint8_t {
  kUnavailable, // absent, or assigned to no VM: nothing to isolate
  kQuiesced,    // streams blocked, bus mastering off
  kActive,      // serves one instance of its owner
  kDraining,    // bus mastering off, its last transfer still running
  kFailed,      // its owner stays off
};

struct Device {
  std::optional<VmId> owner;
  State               state    = State::kUnavailable;
  std::uint64_t       deadline = 0; // kDraining: when the drain has failed

  // Whether `vm` may use the device and its interrupt: only while its owner's instance runs is it active.
  [[nodiscard]] constexpr auto serves(VmId vm) const noexcept -> bool { return state == State::kActive && owner == vm; }

  [[nodiscard]] constexpr auto activate() noexcept -> bool {
    if (state != State::kQuiesced) {
      return false;
    }
    state = State::kActive;
    return true;
  }

  [[nodiscard]] constexpr auto drain(std::uint64_t until) noexcept -> bool {
    if (state != State::kActive) {
      return false;
    }
    state    = State::kDraining;
    deadline = until;
    return true;
  }

  [[nodiscard]] constexpr auto settle() noexcept -> bool {
    if (state != State::kDraining) {
      return false;
    }
    state    = State::kQuiesced;
    deadline = 0;
    return true;
  }

  constexpr void fail() noexcept {
    if (state != State::kUnavailable) {
      state    = State::kFailed;
      deadline = 0;
    }
  }
};

} // namespace nova::dma_device
