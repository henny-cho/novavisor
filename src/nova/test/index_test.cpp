#include "nova/abi/guest.hpp"
#include "nova/index.hpp"
#include "nova/sync.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <span>

namespace nova {
namespace {
std::array<GuestDescriptor, kMaxGuests> g_table{};
std::size_t                             g_count = 0;
} // namespace
// The composition symbols a project TU defines; each test shapes its own table.
auto guest_table() noexcept -> std::span<const GuestDescriptor> {
  return {g_table.data(), g_count};
}
} // namespace nova

using namespace nova;
using Small = Index<struct SmallTag, 3>;

template <typename Array, typename Key>
concept IndexableBy = requires(Array& array, Key key) { array[key]; };

TEST(Index, FromAcceptsExactlyTheBound) {
  EXPECT_EQ(Small::from(2)->raw(), 2U);
  EXPECT_FALSE(Small::from(3).has_value());
  EXPECT_FALSE(Small::from(~std::size_t{0}).has_value());
}

TEST(Index, ConstantsAndProvenMapsNeedNoCheck) {
  static_assert(Small::at<2>().raw() == 2U);
  static_assert(vm_of(VcpuSlot::at<kMaxVcpus - 1>()) == VmId::at<kMaxGuests - 1>());
  static_assert(boot_slot(VmId::at<kMaxGuests - 1>()).raw() == kMaxVcpus - kMaxVcpusPerVm);
}

TEST(Index, SlotConversionsStayInTheirDomain) {
  for (std::size_t raw = 0; const auto slot = VcpuSlot::from(raw); ++raw) {
    EXPECT_EQ(vm_of(*slot).raw() * kMaxVcpusPerVm + vcpu_of(*slot), raw);
  }
  for (std::size_t raw = 0; const auto vm = VmId::from(raw); ++raw) {
    EXPECT_EQ(vm_of(boot_slot(*vm)), *vm);
  }
}

TEST(Index, ParsersAdmitOnlyConfiguredGuests) {
  g_table[0].vcpus = 2;
  g_table[1].vcpus = 1;
  g_count          = 2;
  EXPECT_FALSE(vm_id(2).has_value());                       // in bound, not configured
  EXPECT_FALSE(vm_id(std::uint64_t{1} << 32U).has_value()); // a guest register is 64 bits wide
  EXPECT_EQ(vcpu_slot(VmId::at<0>(), 1), VcpuSlot::from(1));
  EXPECT_FALSE(vcpu_slot(VmId::at<1>(), 1).has_value()); // VM 1 runs one vCPU
}

TEST(DomainArray, IndexesOnlyByItsOwnDomain) {
  DomainArray<Small, int> values;
  values[Small::at<2>()] = 7;
  EXPECT_EQ(values[Small::at<2>()], 7);
  EXPECT_EQ(values[Small::at<0>()], 0);
  static_assert(IndexableBy<DomainArray<Small, int>, Small>);
  static_assert(!IndexableBy<DomainArray<Small, int>, std::size_t>); // a raw number never indexes
}

TEST(DomainArray, GivesEveryEntryItsOwnCacheLine) {
  static_assert(alignof(DomainArray<Small, char>) == nova::sync::kCacheLine);
  static_assert(sizeof(DomainArray<Small, char>) == Small::kBound * nova::sync::kCacheLine);
}

TEST(DomainArray, KeepsTheAlignmentItsEntriesAskFor) {
  struct alignas(4096) Page {
    char first = 0;
  };
  static_assert(alignof(DomainArray<Small, Page>) == alignof(Page));
}
