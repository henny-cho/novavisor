#pragma once

// Stream ownership and translation-context lifecycle.

#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/index.hpp"
#include "nova/range.hpp"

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

struct TranslationContext {
  std::size_t   owner_vm = dma::kNoVm;
  std::uint16_t vmid     = 0;
  std::uint64_t root_pa  = 0;
};

enum class ContextError : std::uint8_t {
  kNone,
  kInvalidOwner,
  kInvalidVmid,
  kDuplicateVmid,
  kUnalignedRoot,
  kRootOutOfRange,
  kGuestPaOutOfRange,
  kDuplicateRoot,
};

struct StreamBinding {
  std::optional<VmId> owner_vm;
  std::uint64_t       generation = 0;
  DomainState         state      = DomainState::kDetached;

  [[nodiscard]] constexpr auto configured() const noexcept -> bool { return owner_vm.has_value(); }
};

// Per-VM stream lists derived once from the configured bindings: owner
// assignment is fixed at build time while only state/generation mutate,
// so every domain operation walks its own streams instead of rescanning
// the whole stream table.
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

// One notice per stream with a live owner; the batch has the streams' capacity, so it never fills.
template <std::size_t Capacity, typename Quarantine>
[[nodiscard]] auto collect_fault_notices(const BoundedVec<std::uint32_t, Capacity>& stream_ids,
                                         Quarantine quarantine) noexcept -> BoundedVec<FaultNotice, Capacity> {
  BoundedVec<FaultNotice, Capacity> notices;
  for (const std::uint32_t stream_id : stream_ids.span()) {
    if (const std::optional<FaultNotice> notice = quarantine(stream_id)) {
      static_cast<void>(notices.push(*notice)); // at most one per stream
    }
  }
  return notices;
}

// Only a live attachment has an owner to notify; any other binding yields no notice.
[[nodiscard]] constexpr auto snapshot_fault(const StreamBinding& binding, std::uint32_t stream_id) noexcept
    -> std::optional<FaultNotice> {
  if (!binding.owner_vm || binding.state != DomainState::kAttached || binding.generation == 0U) {
    return std::nullopt;
  }
  return FaultNotice{.owner_vm = *binding.owner_vm, .stream_id = stream_id, .generation = binding.generation};
}

// Output address space the Stage-2 contexts are encoded for: 40 bits.
// A root table and a guest's whole PA window have to sit below it.
inline constexpr std::uint64_t kOutputAddressLimit = std::uint64_t{1} << 40U;

[[nodiscard]] constexpr auto validate_contexts(std::span<const TranslationContext> contexts,
                                               std::span<const GuestDescriptor> guests, bool vmid16) noexcept
    -> ContextError {
  if (contexts.size() != guests.size()) {
    return ContextError::kInvalidOwner;
  }
  for (std::size_t i = 0; i < contexts.size(); ++i) {
    const TranslationContext& context = contexts[i];
    if (context.owner_vm != i) {
      return ContextError::kInvalidOwner;
    }
    if (context.vmid == 0U || context.vmid != guests[i].vmid || (!vmid16 && context.vmid > 0xFFU)) {
      return ContextError::kInvalidVmid;
    }
    if ((context.root_pa & 0xFFFU) != 0U) {
      return ContextError::kUnalignedRoot;
    }
    if (context.root_pa >= kOutputAddressLimit) {
      return ContextError::kRootOutOfRange;
    }
    // The window must be a range at all before it can fit inside the
    // output space: an empty one is contained by every address, so the
    // contract states it here rather than inheriting it from the DMA
    // policy having run first.
    if (!range_well_formed(guests[i].load_pa, guests[i].ipa_size) ||
        !range_contains(0, kOutputAddressLimit, guests[i].load_pa, guests[i].ipa_size)) {
      return ContextError::kGuestPaOutOfRange;
    }
    for (std::size_t j = 0; j < i; ++j) {
      if (context.vmid == contexts[j].vmid) {
        return ContextError::kDuplicateVmid;
      }
      if (context.root_pa == contexts[j].root_pa) {
        return ContextError::kDuplicateRoot;
      }
    }
  }
  return ContextError::kNone;
}

// A stream has one owner for the whole run: a binding already claimed refuses another.
[[nodiscard]] constexpr auto configure_binding(StreamBinding& binding, VmId owner) noexcept -> bool {
  if (binding.configured()) {
    return false;
  }
  binding.owner_vm = owner;
  binding.state    = DomainState::kDetached;
  return true;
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
