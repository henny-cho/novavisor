#include "nova/arch/timebase.hpp"
#include "watchdog/watchdog_model.hpp"

#include <gtest/gtest.h>

namespace {

using namespace nova::watchdog;

// A zero window is the disarm token, not a deadline of zero ticks: it is accepted, and the deadline it plans is
// the one the caller compares against to mean "nothing armed".
TEST(WatchdogModel, AZeroWindowDisarmsAndAWindowPastTheCountersEndNeverExpires) {
  static_assert(deadline_after_ms(123, 0, 0) == 0U);
  static_assert(!deadline_after_ms(123, 0, 1)); // a rate nobody programmed plans nothing
  static_assert(deadline_after_ms(nova::arch::kNoDeadline - 1, 1'000'000, 10) == nova::arch::kNoDeadline);
}

} // namespace
