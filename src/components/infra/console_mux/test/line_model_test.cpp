// Host-side GTest suite for the console multiplexer's pure logic: line
// assembly, tag rendering and input-focus cycling.

#include "console_mux/line_model.hpp"
#include "nova/abi/guest.hpp"

#include <cstddef>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <string_view>

namespace {

using nova::VmId;
using nova::console_mux::kLineMax;
using nova::console_mux::kTagLen;
using nova::console_mux::LineBuf;
using nova::console_mux::next_focus;
using nova::console_mux::put_char;
using nova::console_mux::render_tag;

// The component hands the console exactly what finish_line returns, so
// the test asks the model rather than restating how a line is framed.
auto completed_line(LineBuf& l, std::size_t vm) -> std::string {
  return std::string{nova::console_mux::finish_line(l, vm)};
}

// Feed a string; returns how many times the caller would have emitted.
auto feed(LineBuf& l, std::string_view sv) -> int {
  int emits = 0;
  for (const char c : sv) {
    if (put_char(l, c)) {
      ++emits;
      l.len = 0; // emit() resets the payload
    }
  }
  return emits;
}

// ---------------------------------------------------------------------------
// Line assembly
// ---------------------------------------------------------------------------

TEST(ConsoleMuxLine, NewlineCompletesTaggedLine) {
  LineBuf l{};
  EXPECT_FALSE(put_char(l, 'h'));
  EXPECT_FALSE(put_char(l, 'i'));
  EXPECT_TRUE(put_char(l, '\n'));
  EXPECT_EQ(l.len, 2U);
  EXPECT_EQ(completed_line(l, 1), "[vm1] hi\n");
}

TEST(ConsoleMuxLine, EmptyLineStillEmits) {
  LineBuf l{};
  EXPECT_TRUE(put_char(l, '\n'));
  EXPECT_EQ(l.len, 0U);
  EXPECT_EQ(completed_line(l, 0), "[vm0] \n");
}

TEST(ConsoleMuxLine, CarriageReturnDropped) {
  LineBuf l{};
  EXPECT_EQ(feed(l, "a\r"), 0);
  EXPECT_EQ(l.len, 1U);       // '\r' consumed no payload byte
  EXPECT_EQ(feed(l, "b"), 0); // and did not complete the line
  EXPECT_EQ(l.len, 2U);
  EXPECT_EQ(feed(l, "\r\n"), 1); // CRLF emits exactly once
}

TEST(ConsoleMuxLine, EarlyFlushAtLineMax) {
  LineBuf l{};
  EXPECT_EQ(feed(l, std::string(kLineMax - 1, 'x')), 0);
  EXPECT_TRUE(put_char(l, 'x')); // the kLineMax-th byte forces the flush
  EXPECT_EQ(l.len, kLineMax);
  // A full payload is framed like any other: nothing is dropped to make
  // room for the newline the tag and the buffer already account for.
  EXPECT_EQ(completed_line(l, 2), "[vm2] " + std::string(kLineMax, 'x') + "\n");
  l.len = 0;

  // The flush is per line, not per buffer: the next payload starts over.
  EXPECT_EQ(feed(l, std::string(2 * kLineMax, 'y')), 2);
}

// ---------------------------------------------------------------------------
// Tag rendering
// ---------------------------------------------------------------------------

TEST(ConsoleMuxTag, RendersEveryVmIndex) {
  for (std::size_t vm = 0; vm < 4; ++vm) {
    LineBuf l{};
    render_tag(l, vm);
    EXPECT_EQ(std::string_view(l.data.data(), kTagLen), "[vm" + std::to_string(vm) + "] ");
  }
}

// ---------------------------------------------------------------------------
// Focus cycling
// ---------------------------------------------------------------------------

TEST(ConsoleMuxFocus, WrapsPastTheLastVm) {
  const auto all = [](VmId) { return true; };
  EXPECT_EQ(next_focus(VmId::at<0>(), 3, all), VmId::at<1>());
  EXPECT_EQ(next_focus(VmId::at<1>(), 3, all), VmId::at<2>());
  EXPECT_EQ(next_focus(VmId::at<2>(), 3, all), VmId::at<0>());
}

TEST(ConsoleMuxFocus, SkipsInvalidTargets) {
  const auto only_two = [](VmId vm) { return vm == VmId::at<2>(); };
  EXPECT_EQ(next_focus(VmId::at<0>(), 4, only_two), VmId::at<2>());
  EXPECT_EQ(next_focus(VmId::at<3>(), 4, only_two), VmId::at<2>()); // wraps forward to find it
  EXPECT_EQ(next_focus(VmId::at<2>(), 4, only_two), VmId::at<2>()); // full turn back to itself
}

// A focus kept on a VM that takes no input would be announced as if typing reached it.
TEST(ConsoleMuxFocus, NamesNoVmWhenNoneIsValid) {
  const auto none = [](VmId) { return false; };
  EXPECT_EQ(next_focus(VmId::at<1>(), 4, none), std::nullopt);
  EXPECT_EQ(next_focus(std::nullopt, 4, none), std::nullopt);
}

TEST(ConsoleMuxFocus, LooksFromTheFirstVmWhenThereIsNoFocus) {
  const auto all = [](VmId) { return true; };
  EXPECT_EQ(next_focus(std::nullopt, 4, all), VmId::at<0>());
}

TEST(ConsoleMuxFocus, SingleTargetStaysPut) {
  const auto all = [](VmId) { return true; };
  EXPECT_EQ(next_focus(VmId::at<0>(), 1, all), VmId::at<0>());
}

} // namespace
