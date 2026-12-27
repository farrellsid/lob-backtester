// Unit tests for lob::FastBook's PER-SYMBOL level/overflow counters, added in the benchmark harness (M1).
//
// PREREG.md's E-P4 is a per-name prediction ("window overflow is < 1 % of level operations for the
// thick names"), and the day-wide counters tests/acceptance/test_book_fast.cpp pins cannot answer
// it: one thick name entirely inside its window plus a long tail of sparse names entirely outside
// theirs gives the same total as the reverse. analysis/bench.py divides overflow_ops by level_ops
// per symbol and compares the result against a pre-registered threshold, so these two fields are
// the numerator and denominator of a published number and are pinned here directly.
#include <gtest/gtest.h>

#include "lob/fast_book.hpp"

namespace {

// Window for a $10.00 centre: tick 100, 10 % = 100 ticks, so [90000, 110000].
constexpr uint32_t kCenter = 100000;

}  // namespace

TEST(FastSymbolOps, UntouchedAndUnknownLocatesReportZero) {
  lob::FastBook b;
  EXPECT_EQ(b.symbol_ops(1).level_ops, 0u);
  EXPECT_EQ(b.symbol_ops(1).overflow_ops, 0u);
  EXPECT_FALSE(b.symbol_ops(1).seeded);
  b.seed_window(7, kCenter);
  EXPECT_TRUE(b.symbol_ops(7).seeded);
  EXPECT_EQ(b.symbol_ops(7).level_ops, 0u);  // seeding is not a level operation
}

TEST(FastSymbolOps, EachSymbolCountsOnlyItsOwnOperations) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.seed_window(2, kCenter);
  b.add(1, 11, 'B', 10, 100000);  // in window
  b.add(1, 12, 'B', 10, 100100);  // in window
  b.add(2, 21, 'S', 10, 500000);  // outside symbol 2's window -> overflow
  EXPECT_EQ(b.symbol_ops(1).level_ops, 2u);
  EXPECT_EQ(b.symbol_ops(1).overflow_ops, 0u);
  EXPECT_EQ(b.symbol_ops(2).level_ops, 1u);
  EXPECT_EQ(b.symbol_ops(2).overflow_ops, 1u);
}

TEST(FastSymbolOps, PerSymbolCountersSumToTheDayWideCounters) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.seed_window(3, kCenter);
  b.add(1, 11, 'B', 10, 100000);
  b.add(1, 12, 'B', 10, 90050);   // sub-penny inside the window -> no grid slot -> overflow
  b.add(3, 31, 'S', 10, 109900);
  b.add(4, 41, 'B', 10, 123456);  // locate 4 never seeded -> overflow
  b.execute(11, 4);               // partial: one more level operation on symbol 1
  b.remove(31);                   // symbol 3
  b.replace(12, 13, 5, 100200);   // symbol 1: the cancel half and the add half

  uint64_t level_sum = 0, overflow_sum = 0;
  for (size_t l = 0; l < b.symbol_capacity(); ++l) {
    const auto ops = b.symbol_ops(uint16_t(l));
    level_sum += ops.level_ops;
    overflow_sum += ops.overflow_ops;
  }
  EXPECT_EQ(level_sum, b.level_ops());
  EXPECT_EQ(overflow_sum, b.overflow_ops());
  EXPECT_GT(b.level_ops(), 0u);
  EXPECT_GT(b.overflow_ops(), 0u);
}

TEST(FastSymbolOps, ReplaceCountsTwoLevelOperationsOnTheSymbolItMoves) {
  lob::FastBook b;
  b.seed_window(5, kCenter);
  b.add(5, 51, 'B', 10, 100000);
  EXPECT_EQ(b.symbol_ops(5).level_ops, 1u);
  ASSERT_TRUE(b.replace(51, 52, 10, 100100));
  EXPECT_EQ(b.symbol_ops(5).level_ops, 3u);  // 1 add + (cancel half, add half)
  EXPECT_EQ(b.symbol_ops(5).overflow_ops, 0u);
}

// The defect the benchmark harness found on real data, pinned as the behaviour it currently is: an
// off-grid centre offsets the whole window grid, so a symbol whose prices are whole cents can
// never land in its array and pays the overflow map for every operation while still holding the
// allocation. This test is the regression anchor whichever way
// that is settled, and must be updated deliberately if the grid is realigned.
TEST(FastSymbolOps, AHalfCentCentreIsSnappedSoWholeCentPricesStayInTheWindow) {
  // Before the tick-grid fix this case overflowed all three operations: the window grid sat a half
  // cent off the price grid. seed_window now snaps the centre to the tick grid.
  lob::FastBook b;
  b.seed_window(9, 100050);  // a half-cent centre, as a mid-seed of a 1-cent spread produces
  ASSERT_TRUE(b.symbol_ops(9).seeded);
  b.add(9, 91, 'B', 10, 100000);
  b.add(9, 92, 'B', 10, 99900);
  b.add(9, 93, 'S', 10, 100100);
  EXPECT_EQ(b.symbol_ops(9).level_ops, 3u);
  EXPECT_EQ(b.symbol_ops(9).overflow_ops, 0u);
  EXPECT_EQ(b.best(9, 'B').price, 100000u);
  EXPECT_EQ(b.best(9, 'S').price, 100100u);
}

TEST(FastSymbolOps, AnOnGridCentreKeepsTheSamePricesInTheWindow) {
  lob::FastBook b;
  b.seed_window(9, 100000);
  b.add(9, 91, 'B', 10, 100000);
  b.add(9, 92, 'B', 10, 99900);
  b.add(9, 93, 'S', 10, 100100);
  EXPECT_EQ(b.symbol_ops(9).level_ops, 3u);
  EXPECT_EQ(b.symbol_ops(9).overflow_ops, 0u);
}
