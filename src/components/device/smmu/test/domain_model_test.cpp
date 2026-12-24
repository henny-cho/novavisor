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

TEST(SmmuDomain, TracksAttachDetachAndQuarantine) {
  StreamBinding binding{.owner_vm = kVm1};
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
  StreamBinding binding{.owner_vm = kVm0};
  ASSERT_TRUE(mark_attached(binding, 2));
  struct Fault {
    std::uint32_t stream_id = 0;
    std::uint32_t what      = 0;
  };
  nova::BoundedVec<Fault, 3> faults;
  ASSERT_TRUE(faults.push({.stream_id = 0x11, .what = 1})); // a stream nobody owns: no notice, and no shift
  ASSERT_TRUE(faults.push({.stream_id = 0x10, .what = 2}));
  ASSERT_TRUE(faults.push({.stream_id = 0x10, .what = 3}));

  const auto charged = charge_faults(faults, [&](std::uint32_t stream_id) -> std::optional<FaultNotice> {
    if (stream_id != 0x10) {
      return std::nullopt;
    }
    const std::optional<FaultNotice> notice = snapshot_fault(binding, stream_id);
    if (notice) {
      EXPECT_TRUE(mark_quarantined(binding));
    }
    return notice;
  });

  ASSERT_EQ(charged.size(), 1);
  EXPECT_EQ(charged.span()[0].notice.owner_vm, kVm0);
  EXPECT_EQ(charged.span()[0].notice.stream_id, 0x10);
  EXPECT_EQ(charged.span()[0].notice.generation, 2);
  EXPECT_EQ(charged.span()[0].fault.what, 2) << "the first fault is the one the notice answers";
  EXPECT_EQ(binding.state, DomainState::kQuarantined);
}

// --- Per-VM stream index ----------------------------------------------------

constexpr std::size_t kTestStreams = 8;

// An owner is a VM: a raw value does not reach the stream index.
static_assert(!std::is_invocable_v<decltype(&StreamIndex<kTestStreams>::streams_of), const StreamIndex<kTestStreams>&,
                                   std::size_t>);

// Bindings owned as configured by the policy: stream ids are sparse and
// interleaved between the two VMs, the rest stay unconfigured.
[[nodiscard]] auto make_bindings() -> std::array<StreamBinding, kTestStreams> {
  constexpr std::array<std::pair<std::size_t, VmId>, 4> kOwners{{{1, kVm1}, {2, kVm0}, {5, kVm1}, {7, kVm0}}};
  std::array<StreamBinding, kTestStreams>               bindings{};
  for (const auto& [sid, vm] : kOwners) {
    bindings[sid].owner_vm = vm;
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
  bindings[3].owner_vm   = kVm0;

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
