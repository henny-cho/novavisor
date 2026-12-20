#include "nova/bounded_vec.hpp"
#include "smmu/domain_model.hpp"

#include <array>
#include <cstddef>
#include <gtest/gtest.h>
#include <optional>
#include <type_traits>
#include <utility>

namespace {

using namespace nova;
using namespace nova::smmu;

constexpr VmId kVm0 = VmId::at<0>();
constexpr VmId kVm1 = VmId::at<1>();
constexpr VmId kVm2 = VmId::at<2>();

constexpr std::array<GuestDescriptor, 2> kGuests{{
    {.ipa_base = 0x5000'0000, .ipa_size = 0x20'0000, .load_pa = 0x5000'0000, .vmid = 1},
    {.ipa_base = 0x5000'0000, .ipa_size = 0x20'0000, .load_pa = 0x5020'0000, .vmid = 2},
}};

constexpr std::array<TranslationContext, 2> kContexts{{
    {.owner_vm = 0, .vmid = 1, .root_pa = 0x4000},
    {.owner_vm = 1, .vmid = 2, .root_pa = 0x8000},
}};

TEST(SmmuDomain, AcceptsDedicatedGuestContexts) {
  EXPECT_EQ(validate_contexts(kContexts, kGuests, false), ContextError::kNone);
}

TEST(SmmuDomain, RejectsInvalidOwnershipAndIdentity) {
  auto contexts        = kContexts;
  contexts[1].owner_vm = 0;
  EXPECT_EQ(validate_contexts(contexts, kGuests, false), ContextError::kInvalidOwner);

  contexts         = kContexts;
  contexts[1].vmid = 1;
  EXPECT_EQ(validate_contexts(contexts, kGuests, false), ContextError::kInvalidVmid);

  auto guests      = kGuests;
  guests[1].vmid   = 1;
  contexts         = kContexts;
  contexts[1].vmid = 1;
  EXPECT_EQ(validate_contexts(contexts, guests, false), ContextError::kDuplicateVmid);
}

TEST(SmmuDomain, RejectsInvalidOrSharedRoots) {
  auto contexts = kContexts;
  contexts[1].root_pa += 8;
  EXPECT_EQ(validate_contexts(contexts, kGuests, false), ContextError::kUnalignedRoot);

  contexts            = kContexts;
  contexts[1].root_pa = mmu::kStage2PaLimit;
  EXPECT_EQ(validate_contexts(contexts, kGuests, false), ContextError::kRootOutOfRange);

  auto guests       = kGuests;
  guests[1].load_pa = mmu::kStage2PaLimit - 0x10'0000;
  EXPECT_EQ(validate_contexts(kContexts, guests, false), ContextError::kGuestPaOutOfRange);

  // An empty window fits inside every address space, so containment
  // alone would admit it — the range has to be a range first.
  guests             = kGuests;
  guests[1].ipa_size = 0;
  EXPECT_EQ(validate_contexts(kContexts, guests, false), ContextError::kGuestPaOutOfRange);

  contexts            = kContexts;
  contexts[1].root_pa = contexts[0].root_pa;
  EXPECT_EQ(validate_contexts(contexts, kGuests, false), ContextError::kDuplicateRoot);
}

TEST(SmmuDomain, EnforcesEightBitVmidCapability) {
  auto guests      = kGuests;
  guests[1].vmid   = 0x100;
  auto contexts    = kContexts;
  contexts[1].vmid = 0x100;

  EXPECT_EQ(validate_contexts(contexts, guests, false), ContextError::kInvalidVmid);
  EXPECT_EQ(validate_contexts(contexts, guests, true), ContextError::kNone);
}

TEST(SmmuDomain, TracksAttachDetachAndQuarantine) {
  StreamBinding binding{};
  EXPECT_TRUE(configure_binding(binding, kVm1));
  EXPECT_EQ(binding.owner_vm, kVm1);
  EXPECT_EQ(binding.state, DomainState::kDetached);

  EXPECT_TRUE(mark_attached(binding, 1));
  EXPECT_TRUE(attachment_matches(binding, 1));
  const std::optional<FaultNotice> attached = snapshot_fault(binding, 0x10);
  ASSERT_TRUE(attached.has_value());
  EXPECT_EQ(attached->owner_vm, kVm1);
  EXPECT_EQ(attached->stream_id, 0x10);
  EXPECT_EQ(attached->generation, 1);
  EXPECT_FALSE(attachment_matches(binding, 2));
  EXPECT_FALSE(mark_attached(binding, 1));
  EXPECT_TRUE(mark_detached(binding));
  EXPECT_FALSE(snapshot_fault(binding, 0x10).has_value());
  EXPECT_TRUE(mark_quarantined(binding));
  EXPECT_FALSE(mark_attached(binding, 1));
  EXPECT_TRUE(mark_attached(binding, 2));
  EXPECT_EQ(binding.generation, 2);
  const std::optional<FaultNotice> reattached = snapshot_fault(binding, 0x10);
  ASSERT_TRUE(reattached.has_value());
  EXPECT_EQ(reattached->generation, 2);
}

TEST(SmmuDomain, UnconfiguredBindingHasNoFaultOwner) {
  const StreamBinding unowned{.owner_vm = std::nullopt, .generation = 1, .state = DomainState::kAttached};
  EXPECT_FALSE(snapshot_fault(unowned, 0x10).has_value());
}

TEST(SmmuDomain, CoalescesRepeatedStreamFaultsBeforeRecovery) {
  StreamBinding binding{};
  ASSERT_TRUE(configure_binding(binding, kVm0));
  ASSERT_TRUE(mark_attached(binding, 2));
  nova::BoundedVec<std::uint32_t, 2> streams;
  ASSERT_TRUE(streams.push(0x10));
  ASSERT_TRUE(streams.push(0x10));

  const auto notices = collect_fault_notices(streams, [&](std::uint32_t stream_id) {
    const std::optional<FaultNotice> notice = snapshot_fault(binding, stream_id);
    if (notice) {
      EXPECT_TRUE(mark_quarantined(binding));
    }
    return notice;
  });

  ASSERT_EQ(notices.size(), 1);
  EXPECT_EQ(notices.span()[0].owner_vm, kVm0);
  EXPECT_EQ(notices.span()[0].stream_id, 0x10);
  EXPECT_EQ(notices.span()[0].generation, 2);
  EXPECT_EQ(binding.state, DomainState::kQuarantined);
}

TEST(SmmuDomain, RefusesAClaimedBinding) {
  StreamBinding binding{};
  EXPECT_TRUE(configure_binding(binding, kVm0));
  EXPECT_FALSE(configure_binding(binding, kVm0));
  EXPECT_FALSE(configure_binding(binding, kVm1));
  EXPECT_EQ(binding.owner_vm, kVm0);
}

// --- Per-VM stream index ----------------------------------------------------

constexpr std::size_t kTestStreams = 8;

// An owner is a parsed VM: a raw config value reaches neither a binding nor the stream index.
static_assert(!std::is_invocable_v<decltype(&configure_binding), StreamBinding&, std::size_t>);
static_assert(!std::is_invocable_v<decltype(&StreamIndex<kTestStreams>::streams_of), const StreamIndex<kTestStreams>&,
                                   std::size_t>);

// Bindings owned as configured by the policy: stream ids are sparse and
// interleaved between the two VMs, the rest stay unconfigured.
[[nodiscard]] auto make_bindings() -> std::array<StreamBinding, kTestStreams> {
  constexpr std::array<std::pair<std::size_t, VmId>, 4> kOwners{{{1, kVm1}, {2, kVm0}, {5, kVm1}, {7, kVm0}}};
  std::array<StreamBinding, kTestStreams>               bindings{};
  for (const auto& [sid, vm] : kOwners) {
    EXPECT_TRUE(configure_binding(bindings[sid], vm));
  }
  return bindings;
}

TEST(SmmuStreamIndex, GroupsSparseStreamsByOwner) {
  const auto bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);

  const auto vm0 = index.streams_of(kVm0);
  ASSERT_EQ(vm0.size(), 2);
  EXPECT_EQ(vm0[0], 2);
  EXPECT_EQ(vm0[1], 7);

  const auto vm1 = index.streams_of(kVm1);
  ASSERT_EQ(vm1.size(), 2);
  EXPECT_EQ(vm1[0], 1);
  EXPECT_EQ(vm1[1], 5);

  // Unconfigured streams belong to nobody.
  EXPECT_TRUE(index.streams_of(kVm2).empty());
  EXPECT_TRUE(index.streams_of(VmId::at<kMaxGuests - 1>()).empty());
}

TEST(SmmuStreamIndex, IgnoresUnconfiguredBindings) {
  std::array<StreamBinding, kTestStreams> bindings{};
  bindings[0].generation = 4; // state alone does not make an owner
  bindings[1].state      = DomainState::kAttached;
  ASSERT_TRUE(configure_binding(bindings[3], kVm0));

  const auto index = build_stream_index<kTestStreams>(bindings);
  ASSERT_EQ(index.streams_of(kVm0).size(), 1);
  EXPECT_EQ(index.streams_of(kVm0)[0], 3);
  for (std::size_t raw = 1; const auto vm = VmId::from(raw); ++raw) {
    EXPECT_TRUE(index.streams_of(*vm).empty());
  }
}

TEST(SmmuAttachGate, EmptyStreamListIsTriviallyAttachable) {
  const auto bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);
  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm2), 1));
}

TEST(SmmuAttachGate, AllOrNothingAcrossTheDomain) {
  auto       bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);

  // A single quarantined stream blocks the whole domain at the old
  // generation, and only a newer one lets it back in.
  ASSERT_TRUE(mark_attached(bindings[2], 1));
  ASSERT_TRUE(mark_quarantined(bindings[2]));
  EXPECT_FALSE(can_attach_vm(bindings, index.streams_of(kVm0), 1));
  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm0), 2));
  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm1), 1)); // the other VM is untouched
}

TEST(SmmuAttachGate, GenerationMustAdvancePastTheBinding) {
  auto       bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);
  ASSERT_TRUE(mark_attached(bindings[7], 3));
  ASSERT_TRUE(mark_detached(bindings[7]));

  EXPECT_FALSE(can_attach_vm(bindings, index.streams_of(kVm0), 3)); // replay of the retired generation
  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm0), 4));
}

TEST(SmmuAttachGate, AttachedDomainIsIdempotentOnlyAtItsGeneration) {
  auto       bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);
  ASSERT_TRUE(mark_attached(bindings[2], 5));
  ASSERT_TRUE(mark_attached(bindings[7], 5));

  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm0), 5)); // retry of the same attach
  EXPECT_FALSE(can_attach_vm(bindings, index.streams_of(kVm0), 6));
  EXPECT_FALSE(can_attach_vm(bindings, index.streams_of(kVm0), 4));
}

TEST(SmmuAttachGate, PartiallyAttachedDomainNeedsTheSameGeneration) {
  auto       bindings = make_bindings();
  const auto index    = build_stream_index<kTestStreams>(bindings);
  ASSERT_TRUE(mark_attached(bindings[2], 5)); // one stream installed, one still detached

  EXPECT_TRUE(can_attach_vm(bindings, index.streams_of(kVm0), 5)); // resumes the interrupted attach
  EXPECT_FALSE(can_attach_vm(bindings, index.streams_of(kVm0), 6));
}

} // namespace
