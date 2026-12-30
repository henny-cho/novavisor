#include "dma_device/device_model.hpp"
#include "nova/abi/guest.hpp"

#include <gtest/gtest.h>

namespace {

using nova::VmId;
using nova::dma_device::Device;
using nova::dma_device::State;

constexpr VmId kOwner = VmId::at<1>();
constexpr VmId kOther = VmId::at<0>();

TEST(DmaDevice, ServesItsOwnerOnlyWhileActive) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  EXPECT_FALSE(device.serves(kOwner));
  ASSERT_TRUE(device.activate());
  EXPECT_TRUE(device.serves(kOwner));
  EXPECT_FALSE(device.serves(kOther));

  ASSERT_TRUE(device.drain(100));
  EXPECT_FALSE(device.serves(kOwner)); // refused from the first step of a quiesce
  EXPECT_EQ(device.deadline, 100U);
  EXPECT_TRUE(device.settle());
  EXPECT_EQ(device.state, State::kQuiesced);
  EXPECT_EQ(device.deadline, 0U);
}

TEST(DmaDevice, EachStepLeavesOnlyTheStateItExpects) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  EXPECT_FALSE(device.settle());
  EXPECT_FALSE(device.drain(1));
  ASSERT_TRUE(device.activate());
  EXPECT_FALSE(device.activate()); // its DMA was never stopped
}

TEST(DmaDevice, AFailureOutlivesTheStepItInterrupted) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  ASSERT_TRUE(device.activate());
  ASSERT_TRUE(device.drain(1));
  device.fail(); // from another core, mid-detach
  EXPECT_FALSE(device.settle());
  EXPECT_FALSE(device.activate());
  EXPECT_EQ(device.state, State::kFailed);
  EXPECT_EQ(device.deadline, 0U);

  Device absent{.owner = kOwner};
  absent.fail();
  EXPECT_EQ(absent.state, State::kUnavailable);
}

} // namespace
