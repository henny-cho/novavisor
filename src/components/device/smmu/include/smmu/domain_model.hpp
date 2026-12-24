#pragma once

// Stream ownership and translation-context lifecycle.

#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/index.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova::smmu {

enum class DomainState : std::uint8_t {
  kDetached,
  kAttached,
  kQuarantined,
};

// What a stream of the VM translates through.
struct TranslationContext {
  std::uint16_t vmid    = 0;
  std::uint64_t root_pa = 0;
};

struct StreamBinding {
  std::optional<VmId> owner_vm;
  std::uint64_t       generation = 0;
  DomainState         state      = DomainState::kDetached;

  [[nodiscard]] constexpr auto configured() const noexcept -> bool { return owner_vm.has_value(); }
};

// Per-VM stream lists, derived once: owners are fixed at build time and only state and generation change,
// so a domain operation walks its own streams instead of the whole table.
template <std::size_t MaxStreams>
struct StreamIndex {
  DomainArray<VmId, std::array<std::uint16_t, MaxStreams>> sids{};
  DomainArray<VmId, std::size_t>                           counts{};

  [[nodiscard]] constexpr auto streams_of(VmId vm) const noexcept -> std::span<const std::uint16_t> {
    return {sids[vm].data(), counts[vm]};
  }
};

// Unconfigured streams belong to no VM.
template <std::size_t MaxStreams>
[[nodiscard]] constexpr auto build_stream_index(std::span<const StreamBinding> bindings) noexcept
    -> StreamIndex<MaxStreams> {
  StreamIndex<MaxStreams> index{};
  for (std::size_t sid = 0; sid < bindings.size(); ++sid) {
    const std::optional<VmId> vm = bindings[sid].owner_vm;
    if (!vm || index.counts[*vm] >= MaxStreams) {
      continue;
    }
    index.sids[*vm][index.counts[*vm]++] = static_cast<std::uint16_t>(sid);
  }
  return index;
}

// The notice itself is part of the DMA ABI (nova/abi/dma.hpp) so the
// recovery side can name it without depending on this component.
using FaultNotice = dma::FaultNotice;

// A notice and the fault it answers.
template <typename Fault>
struct ChargedFault {
  FaultNotice notice;
  Fault       fault;
};

// One notice per stream with a live owner; the batch has the faults' capacity, so it never fills.
template <typename Fault, std::size_t Capacity, typename Quarantine>
[[nodiscard]] auto charge_faults(const BoundedVec<Fault, Capacity>& faults, Quarantine quarantine) noexcept
    -> BoundedVec<ChargedFault<Fault>, Capacity> {
  BoundedVec<ChargedFault<Fault>, Capacity> charged;
  for (const Fault& fault : faults.span()) {
    if (const std::optional<FaultNotice> notice = quarantine(fault.stream_id)) {
      static_cast<void>(charged.push({.notice = *notice, .fault = fault})); // at most one per fault
    }
  }
  return charged;
}

// Only a live attachment has an owner to notify; any other binding yields no notice.
[[nodiscard]] constexpr auto snapshot_fault(const StreamBinding& binding, std::uint32_t stream_id) noexcept
    -> std::optional<FaultNotice> {
  if (!binding.owner_vm || binding.state != DomainState::kAttached || binding.generation == 0U) {
    return std::nullopt;
  }
  return FaultNotice{.owner_vm = *binding.owner_vm, .stream_id = stream_id, .generation = binding.generation};
}

[[nodiscard]] constexpr auto can_attach(const StreamBinding& binding, std::uint64_t generation) noexcept -> bool {
  return binding.configured() && binding.state != DomainState::kAttached && generation > binding.generation;
}

[[nodiscard]] constexpr auto attachment_matches(const StreamBinding& binding, std::uint64_t generation) noexcept
    -> bool {
  return binding.configured() && binding.state == DomainState::kAttached && binding.generation == generation;
}

// True when every stream of the VM can move to (or already sits at) the
// requested generation — the all-or-nothing gate before any STE install.
[[nodiscard]] constexpr auto can_attach_vm(std::span<const StreamBinding> bindings, std::span<const std::uint16_t> sids,
                                           std::uint64_t generation) noexcept -> bool {
  for (const std::uint16_t sid : sids) {
    const StreamBinding& binding = bindings[sid];
    const bool           ok      = binding.state == DomainState::kAttached ? attachment_matches(binding, generation)
                                                                           : can_attach(binding, generation);
    if (!ok) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr auto mark_attached(StreamBinding& binding, std::uint64_t generation) noexcept -> bool {
  if (!can_attach(binding, generation)) {
    return false;
  }
  binding.generation = generation;
  binding.state      = DomainState::kAttached;
  return true;
}

[[nodiscard]] constexpr auto mark_detached(StreamBinding& binding) noexcept -> bool {
  if (!binding.configured() || binding.state != DomainState::kAttached) {
    return false;
  }
  binding.state = DomainState::kDetached;
  return true;
}

[[nodiscard]] constexpr auto mark_quarantined(StreamBinding& binding) noexcept -> bool {
  if (!binding.configured()) {
    return false;
  }
  binding.state = DomainState::kQuarantined;
  return true;
}

} // namespace nova::smmu
