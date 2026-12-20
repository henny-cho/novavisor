#pragma once

#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/bounded_vec.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova::dma_device {

enum class State : std::uint8_t {
  kUnavailable,
  kQuiesced,
  kQuiescing,
  kDetaching,
  kResuming,
  kActive,
  kFailed,
};

struct Entry {
  dma::DeviceId device_id = dma::kNoDevice;
  VmId          owner_vm;
  State         state              = State::kUnavailable;
  std::uint64_t generation         = 0;
  std::uint64_t deadline           = 0;
  bool          bus_master_blocked = true;
};

// --- Lifecycle walk classification (pure, host-testable) ---------------------
//
// Every quiesce/resume walk visits the VM's entries and reacts to each
// state; these verdicts ARE the transition table, extracted so the
// component's locked walks reduce to classify → act and the matrix is
// testable without hardware.

enum class ScanAction : std::uint8_t {
  kSkip,    // not this walk's concern (unavailable, or already at the target)
  kFail,    // the VM must fail closed
  kPending, // not ready yet — retry through the poll path
  kCollect, // act on this device in this walk
};

// begin_quiesce: only kActive entries start a new quiesce. kPending
// here means "already mid-quiesce — keep walking and converge through
// complete_quiesce"; a mid-resume entry is a protocol break.
[[nodiscard]] constexpr auto classify_begin_quiesce(State s) noexcept -> ScanAction {
  switch (s) {
  case State::kUnavailable:
  case State::kQuiesced:
    return ScanAction::kSkip;
  case State::kQuiescing:
  case State::kDetaching:
    return ScanAction::kPending;
  case State::kActive:
    return ScanAction::kCollect;
  case State::kFailed:
  case State::kResuming:
    return ScanAction::kFail;
  }
  return ScanAction::kFail;
}

// complete_quiesce / poll_quiesce: only a fully bus-master-blocked
// kQuiescing entry advances; kFailed fails closed; anything else means
// the walk ran ahead of the state machine.
[[nodiscard]] constexpr auto classify_quiescing(State s, bool bus_master_blocked) noexcept -> ScanAction {
  switch (s) {
  case State::kUnavailable:
  case State::kQuiesced:
    return ScanAction::kSkip;
  case State::kQuiescing:
    return bus_master_blocked ? ScanAction::kCollect : ScanAction::kPending;
  case State::kDetaching:
  case State::kResuming:
  case State::kActive:
    return ScanAction::kPending;
  case State::kFailed:
    return ScanAction::kFail;
  }
  return ScanAction::kFail;
}

// resume_vm: only a fully quiesced VM may adopt a new generation.
[[nodiscard]] constexpr auto classify_resume(State s) noexcept -> ScanAction {
  switch (s) {
  case State::kUnavailable:
    return ScanAction::kSkip;
  case State::kQuiesced:
    return ScanAction::kCollect;
  case State::kQuiescing:
  case State::kDetaching:
  case State::kResuming:
  case State::kActive:
  case State::kFailed:
    return ScanAction::kFail;
  }
  return ScanAction::kFail;
}

// The table itself, row by row. Each verdict decides what a walk does
// to a real device — start a quiesce, wait, or fail the VM closed — so
// a row that moves is a policy change, not a refactor, and is pinned
// here rather than left to the switch to imply.
static_assert(
    [] {
      return classify_begin_quiesce(State::kUnavailable) == ScanAction::kSkip &&
             classify_begin_quiesce(State::kQuiesced) == ScanAction::kSkip &&     // already at the target
             classify_begin_quiesce(State::kQuiescing) == ScanAction::kPending && // converges through complete_quiesce
             classify_begin_quiesce(State::kDetaching) == ScanAction::kPending && //
             classify_begin_quiesce(State::kActive) == ScanAction::kCollect &&    // the only entry a walk starts on
             classify_begin_quiesce(State::kFailed) == ScanAction::kFail &&       //
             classify_begin_quiesce(State::kResuming) == ScanAction::kFail;       // a quiesce racing a resume
    }(),
    "begin_quiesce starts a new quiesce on active devices alone");

static_assert(
    [] {
      return classify_quiescing(State::kUnavailable, true) == ScanAction::kSkip &&
             classify_quiescing(State::kQuiesced, true) == ScanAction::kSkip &&
             classify_quiescing(State::kQuiescing, true) == ScanAction::kCollect &&  // blocked: this one advances
             classify_quiescing(State::kQuiescing, false) == ScanAction::kPending && // still able to master the bus
             classify_quiescing(State::kDetaching, true) == ScanAction::kPending &&  //
             classify_quiescing(State::kResuming, true) == ScanAction::kPending &&   // the walk ran ahead
             classify_quiescing(State::kActive, true) == ScanAction::kPending &&     //
             classify_quiescing(State::kFailed, true) == ScanAction::kFail;
    }(),
    "a quiescing device advances only once its bus mastering is blocked");

static_assert(
    [] {
      return classify_resume(State::kUnavailable) == ScanAction::kSkip &&
             classify_resume(State::kQuiesced) == ScanAction::kCollect && // the one state a generation advances from
             classify_resume(State::kQuiescing) == ScanAction::kFail &&   //
             classify_resume(State::kDetaching) == ScanAction::kFail &&   //
             classify_resume(State::kResuming) == ScanAction::kFail &&    //
             classify_resume(State::kActive) == ScanAction::kFail &&      // never quiesced: its DMA was never stopped
             classify_resume(State::kFailed) == ScanAction::kFail;
    }(),
    "resume adopts a new generation only from a fully quiesced VM");

template <std::size_t Capacity>
class Registry {
public:
  void reset() noexcept { entries_.clear(); }

  // Assignments are raw config: `parse` (vm_id() in EL2) names each owner, only `board_device` (the one
  // device the board drives) may be assigned, and one refusal rejects the whole table.
  template <typename Parse>
  [[nodiscard]] auto load(std::span<const dma::Assignment> assignments, dma::DeviceId board_device,
                          Parse parse) noexcept -> bool {
    reset();
    for (const dma::Assignment& assignment : assignments) {
      const std::optional<VmId> owner = parse(assignment.vm);
      if (!owner || assignment.device_id != board_device || !add(assignment.device_id, *owner)) {
        reset();
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] auto add(dma::DeviceId device_id, VmId owner_vm) noexcept -> bool {
    if (const Entry* known = find(device_id)) {
      return known->owner_vm == owner_vm;
    }
    return device_id != dma::kNoDevice && entries_.push({.device_id = device_id, .owner_vm = owner_vm});
  }

  [[nodiscard]] auto find(dma::DeviceId device_id) noexcept -> Entry* {
    for (Entry& entry : entries()) {
      if (entry.device_id == device_id) {
        return &entry;
      }
    }
    return nullptr;
  }

  [[nodiscard]] auto find(dma::DeviceId device_id) const noexcept -> const Entry* {
    for (const Entry& entry : entries()) {
      if (entry.device_id == device_id) {
        return &entry;
      }
    }
    return nullptr;
  }

  [[nodiscard]] auto entries() noexcept -> std::span<Entry> { return entries_.span(); }

  [[nodiscard]] auto entries() const noexcept -> std::span<const Entry> { return entries_.span(); }

  [[nodiscard]] auto owner_active(VmId vm, std::uint64_t generation) const noexcept -> bool {
    bool found = false;
    for (const Entry& entry : entries()) {
      if (entry.owner_vm != vm || entry.state == State::kUnavailable) {
        continue;
      }
      found = true;
      if (entry.state != State::kActive || generation == 0U || entry.generation != generation) {
        return false;
      }
    }
    return found;
  }

  [[nodiscard]] auto owner_failed(VmId vm) const noexcept -> bool {
    for (const Entry& entry : entries()) {
      if (entry.owner_vm == vm && entry.state == State::kFailed) {
        return true;
      }
    }
    return false;
  }

  void fail_owner(VmId vm) noexcept {
    for (Entry& entry : entries()) {
      if (entry.owner_vm == vm && entry.state != State::kUnavailable) {
        entry.state              = State::kFailed;
        entry.generation         = 0;
        entry.bus_master_blocked = true;
      }
    }
  }

private:
  BoundedVec<Entry, Capacity> entries_;
};

} // namespace nova::dma_device
