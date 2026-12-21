// Host-side tests for the vCPU power decisions.

#include "core_vcpu/power_model.hpp"

#include <gtest/gtest.h>

namespace {

using nova::vcpu::carries_vm;
using nova::vcpu::may_start;
using nova::vcpu::PowerState;

TEST(PowerModel, AReservedSiblingCarriesTheVmAndStillStarts) {
  EXPECT_TRUE(carries_vm(PowerState::kOnPending)); // the caller's CPU_OFF claims no stop
  EXPECT_TRUE(may_start(PowerState::kOnPending));  // and the sibling starts after the caller is gone
}

TEST(PowerModel, ARunningSiblingCarriesTheVmAndStartsNothing) {
  EXPECT_TRUE(carries_vm(PowerState::kOn));
  EXPECT_FALSE(may_start(PowerState::kOn)); // already started
}

TEST(PowerModel, ALeavingOrOffSiblingCarriesNothingAndStartsNothing) {
  EXPECT_FALSE(carries_vm(PowerState::kOffPending));
  EXPECT_FALSE(carries_vm(PowerState::kOff));
  EXPECT_FALSE(may_start(PowerState::kOff)); // a lifecycle cancelled the reservation
  EXPECT_FALSE(may_start(PowerState::kOffPending));
}

} // namespace
