// Host-side GTest suite for the pure PL011 register model: RX FIFO,
// flag and interrupt views, register decode.

#include "vuart/vuart_model.hpp"

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::vuart;

TEST(VuartFifo, PushPopFifoOrder) {
  UartState u{};
  EXPECT_TRUE(rx_empty(u));
  EXPECT_TRUE(rx_push(u, 'a'));
  EXPECT_TRUE(rx_push(u, 'b'));
  EXPECT_EQ(rx_pop(u), 'a');
  EXPECT_EQ(rx_pop(u), 'b');
  EXPECT_TRUE(rx_empty(u));
}

TEST(VuartFifo, FullFifoDropsAndWrapsAround) {
  UartState u{};
  for (std::size_t i = 0; i < kFifoDepth; ++i) {
    EXPECT_TRUE(rx_push(u, static_cast<std::uint8_t>(i)));
  }
  EXPECT_FALSE(rx_push(u, 0xFF)); // overrun: dropped

  EXPECT_EQ(rx_pop(u), 0U);
  EXPECT_TRUE(rx_push(u, 0x42)); // wraps past the array end
  for (std::size_t i = 1; i < kFifoDepth; ++i) {
    EXPECT_EQ(rx_pop(u), i);
  }
  EXPECT_EQ(rx_pop(u), 0x42U);
}

TEST(VuartIrq, MisIsRisGatedByImsc) {
  UartState u{};
  EXPECT_EQ(ris(u), 0U);
  EXPECT_TRUE(rx_push(u, 'x'));
  EXPECT_EQ(ris(u), kIntRx); // level follows occupancy
  EXPECT_EQ(mis(u), 0U);     // masked at reset

  u.imsc = kIntRx;
  EXPECT_EQ(mis(u), kIntRx);
  static_cast<void>(rx_pop(u)); // the byte itself is not under test
  EXPECT_EQ(mis(u), 0U);        // draining DR clears the level
}

TEST(VuartReg, DrReadPopsAndFrTracksFifo) {
  UartState u{};
  EXPECT_EQ(reg_read(u, kUartFr), kFrTxfe | kFrRxfe); // TX always empty

  EXPECT_TRUE(rx_push(u, 'z'));
  EXPECT_EQ(reg_read(u, kUartFr), kFrTxfe);
  EXPECT_EQ(reg_read(u, kUartDr), 'z');
  EXPECT_EQ(reg_read(u, kUartFr), kFrTxfe | kFrRxfe);
}

TEST(VuartReg, DrWriteReportsTxByte) {
  UartState  u{};
  const auto e = reg_write(u, kUartDr, 'A');
  EXPECT_TRUE(e.known);
  EXPECT_TRUE(e.tx);
  EXPECT_EQ(e.tx_byte, 'A');
}

TEST(VuartReg, ImscRoundTripsMasked) {
  UartState u{};
  EXPECT_TRUE(reg_write(u, kUartImsc, ~0ULL).known);
  EXPECT_EQ(reg_read(u, kUartImsc), kImscMask);
}

// The identification block is one table indexed by its own offset; an address the model does not cover
// stays unknown both ways, so the trap handler reports it instead of inventing an answer.
TEST(VuartModel, TheIdBlockReadsFromItsTableAndNobodyAnswersPastIt) {
  static_assert(
      [] {
        UartState  u{};
        const auto first = reg_read(u, kUartIds);
        const auto last  = reg_read(u, kUartIds + ((kUartIdValues.size() - 1) * 4U));
        return first == kUartIdValues.front() && last == kUartIdValues.back() &&         //
               !reg_read(u, kUartIds + 2U) &&                                            // misaligned inside the block
               !reg_read(u, kUartFrameSize) &&                                           // past the frame
               !reg_read(u, kUartDmacr + 4U) && !reg_write(u, kUartDmacr + 4U, 1).known; // past the last register
      }(),
      "the identification block reads out of its table, and an unmodeled offset is answered by nobody");
}
