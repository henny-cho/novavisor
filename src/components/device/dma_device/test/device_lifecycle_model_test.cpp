#include "dma_device/lifecycle_model.hpp"
#include "nova/abi/guest.hpp"

#include <array>
#include <gtest/gtest.h>

namespace {

using nova::VmId;
using nova::dma_device::Registry;
using nova::dma_device::State;

constexpr VmId kVm0 = VmId::at<0>();
constexpr VmId kVm1 = VmId::at<1>();
constexpr VmId kVm2 = VmId::at<2>();

// The one device the board drives.
constexpr nova::dma::DeviceId kBoardDevice = 1;

TEST(DmaDeviceRegistry, GroupsMultipleStreamsByDevice) {
  constexpr std::array assignments{
      nova::dma::Assignment{.device_id = kBoardDevice, .stream_id = 0x10, .vm = kVm1},
      nova::dma::Assignment{.device_id = kBoardDevice, .stream_id = 0x11, .vm = kVm1},
  };
  Registry<4> registry;
  EXPECT_TRUE(registry.load(assignments, kBoardDevice));
  ASSERT_EQ(registry.entries().size(), 1U);
  EXPECT_EQ(registry.find(kBoardDevice)->owner_vm, kVm1);
}

TEST(DmaDeviceRegistry, LoadRejectsADeviceTheBoardDoesNotDrive) {
  constexpr std::array assignments{
      nova::dma::Assignment{.device_id = kBoardDevice, .stream_id = 0x10, .vm = kVm0},
      nova::dma::Assignment{.device_id = 2, .stream_id = 0x20, .vm = kVm1},
  };
  Registry<4> registry;
  EXPECT_FALSE(registry.load(assignments, kBoardDevice));
  EXPECT_TRUE(registry.entries().empty());
}

TEST(DmaDeviceRegistry, RejectsConflictingOwnersAndCapacityOverflow) {
  Registry<1> registry;
  EXPECT_TRUE(registry.add(1, kVm0));
  EXPECT_FALSE(registry.add(1, kVm1));
  EXPECT_FALSE(registry.add(2, kVm0));
  EXPECT_FALSE(registry.add(nova::dma::kNoDevice, kVm0));
}

TEST(DmaDeviceRegistry, RequiresEveryOwnedDeviceAtTheCurrentGeneration) {
  Registry<3> registry;
  ASSERT_TRUE(registry.add(1, kVm0));
  ASSERT_TRUE(registry.add(2, kVm0));
  ASSERT_TRUE(registry.add(3, kVm1));

  registry.find(1)->state      = State::kActive;
  registry.find(1)->generation = 4;
  registry.find(2)->state      = State::kActive;
  registry.find(2)->generation = 4;
  EXPECT_TRUE(registry.owner_active(kVm0, 4));

  registry.find(2)->generation = 3;
  EXPECT_FALSE(registry.owner_active(kVm0, 4));
  EXPECT_FALSE(registry.owner_active(kVm2, 4));

  registry.find(3)->state = State::kFailed;
  EXPECT_TRUE(registry.owner_failed(kVm1));
  EXPECT_FALSE(registry.owner_failed(kVm0));

  registry.fail_owner(kVm0);
  EXPECT_TRUE(registry.owner_failed(kVm0));
  EXPECT_FALSE(registry.owner_active(kVm0, 4));
  EXPECT_EQ(registry.find(1)->generation, 0U);
  EXPECT_EQ(registry.find(2)->state, State::kFailed);
}

} // namespace
