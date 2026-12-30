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

// The window bound, in every shape a caller reaches it by. This is the
// check that stops a guest from pointing a NOVA_HVC_FN_PUTS buffer at
// hypervisor memory and reading EL2 out through the UART.
TEST(GuestDescriptor, TheWindowAdmitsExactlyTheBuffersInsideIt) {
  constexpr GuestDescriptor window{.ipa_base = 0x4000'0000, .ipa_size = 0x0010'0000};
  constexpr std::uint64_t   base = window.ipa_base;
  constexpr std::uint64_t   size = window.ipa_size;
  static_assert(window.contains(base, 16));
  static_assert(window.contains(base + size - 16, 16));
  static_assert(window.contains(base + size - 1, 1)); // the exact last byte
  static_assert(window.contains(base, size));         // the whole window, only from its base
  static_assert(!window.contains(base + 1, size));
  // Straddling either end.
  static_assert(!window.contains(base + size - 8, 16));
  static_assert(!window.contains(base - 8, 16));
  static_assert(!window.contains(0, 16));                // the hypervisor's own low memory
  static_assert(!window.contains(~std::uint64_t{0}, 1)); // no wrap into the window
  // A zero-length buffer dereferences nothing, so it is in bounds up to one past the end.
  static_assert(window.contains(base, 0));
  static_assert(window.contains(base + size, 0));
  static_assert(!window.contains(base - 1, 0));
  static_assert(!window.contains(base, size + 1)); // longer than the window: no address satisfies it
  static_assert(!window.contains(base + 0x1000, size + 1));
}

// Authority is exactly the bits declared: nothing is implied by holding another grant or by being VM 0.
TEST(GuestDescriptor, AuthorityIsExactlyTheBitsDeclared) {
  constexpr GuestDescriptor manager{.authority = {.manages = 0b0100U, .ivc_peers = 0b0010U, .ivc_page = true}};
  constexpr GuestDescriptor alone{.authority = {.ivc_page = true}};
  constexpr GuestDescriptor none{};
  static_assert(manager.may_start(VmId::at<2>()));
  static_assert(!manager.may_start(VmId::at<1>()));
  static_assert(!manager.may_start(VmId::at<0>()));
  static_assert(manager.may_ring(VmId::at<1>()));
  static_assert(!manager.may_ring(VmId::at<2>()));
  static_assert(manager.maps_ivc());
  static_assert(alone.maps_ivc());
  static_assert(!alone.may_ring(VmId::at<0>()));
  static_assert(!none.may_start(VmId::at<0>()));
  static_assert(!none.may_ring(VmId::at<0>()));
  static_assert(!none.maps_ivc());
}

// A window ending at the last byte of the address space is ordinary:
// the bound never computes an address past its own end.
TEST(GuestDescriptor, AWindowAtTheTopOfMemoryNeedsNoSpecialCase) {
  constexpr GuestDescriptor top{.ipa_base = ~std::uint64_t{0} - 0xFFFU, .ipa_size = 0x1000};
  static_assert(top.contains(~std::uint64_t{0} - 7U, 8));
  static_assert(top.contains(top.ipa_base, 0x1000));
  static_assert(!top.contains(top.ipa_base, 0x1001));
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
