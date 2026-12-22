#include "dma_device/device_model.hpp"
#include "nova/abi/guest.hpp"

#include <gtest/gtest.h>

namespace {

using nova::VmId;
using nova::dma_device::Device;
using nova::dma_device::State;

constexpr VmId kOwner = VmId::at<1>();
constexpr VmId kOther = VmId::at<0>();

TEST(DmaDevice, ServesExactlyTheInstanceItWasActivatedFor) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  EXPECT_FALSE(device.serves(kOwner, 4));
  ASSERT_TRUE(device.activate(4));
  EXPECT_TRUE(device.serves(kOwner, 4));
  EXPECT_FALSE(device.serves(kOwner, 3));
  EXPECT_FALSE(device.serves(kOther, 4));

  ASSERT_TRUE(device.drain(100));
  EXPECT_FALSE(device.serves(kOwner, 4)); // refused from the first step of a quiesce
  EXPECT_EQ(device.deadline, 100U);
  EXPECT_TRUE(device.settle());
  EXPECT_EQ(device.state, State::kQuiesced);
  EXPECT_EQ(device.deadline, 0U);
}

TEST(DmaDevice, EachStepLeavesOnlyTheStateItExpects) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  EXPECT_FALSE(device.settle());
  EXPECT_FALSE(device.drain(1));
  EXPECT_FALSE(device.activate(0)); // no instance has generation zero
  ASSERT_TRUE(device.activate(1));
  EXPECT_FALSE(device.activate(2)); // its DMA was never stopped
}

TEST(DmaDevice, AFailureOutlivesTheStepItInterrupted) {
  Device device{.owner = kOwner, .state = State::kQuiesced};
  ASSERT_TRUE(device.activate(1));
  ASSERT_TRUE(device.drain(1));
  device.fail(); // from another core, mid-detach
  EXPECT_FALSE(device.settle());
  EXPECT_FALSE(device.activate(2));
  EXPECT_EQ(device.state, State::kFailed);
  EXPECT_EQ(device.deadline, 0U);

  Device absent{.owner = kOwner};
  absent.fail();
  EXPECT_EQ(absent.state, State::kUnavailable);
}

} // namespace
