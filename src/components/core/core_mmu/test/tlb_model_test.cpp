#include "core_mmu/tlb_model.hpp"

#include <gtest/gtest.h>

namespace {

using nova::VcpuSlot;
using nova::vm_of;
using nova::mmu::TlbOwners;

constexpr VcpuSlot kVm0Boot    = VcpuSlot::at<0>();
constexpr VcpuSlot kVm0Sibling = VcpuSlot::at<1>();
constexpr VcpuSlot kVm1Boot    = VcpuSlot::at<2>();

static_assert(vm_of(kVm0Boot) == vm_of(kVm0Sibling) && vm_of(kVm0Boot) != vm_of(kVm1Boot));

TEST(TlbOwners, AVcpuKeepsWhatItCached) {
  TlbOwners owners;
  EXPECT_FALSE(owners.claim(kVm0Boot)); // boot left the TLB empty
  EXPECT_FALSE(owners.claim(kVm0Boot));
  EXPECT_FALSE(owners.claim(kVm1Boot)); // another VM's entries carry another VMID
  EXPECT_FALSE(owners.claim(kVm0Boot));
}

TEST(TlbOwners, ASiblingStartsCleanEveryTime) {
  TlbOwners owners;
  EXPECT_FALSE(owners.claim(kVm0Boot));
  EXPECT_TRUE(owners.claim(kVm0Sibling));
  EXPECT_FALSE(owners.claim(kVm0Sibling));
  EXPECT_TRUE(owners.claim(kVm0Boot));
}

// The other VM's turn evicts nothing, so the sibling's entries are still there after it.
TEST(TlbOwners, AnotherVmInBetweenHidesNoSibling) {
  TlbOwners owners;
  EXPECT_FALSE(owners.claim(kVm0Boot));
  EXPECT_FALSE(owners.claim(kVm1Boot));
  EXPECT_TRUE(owners.claim(kVm0Sibling));
}

} // namespace
