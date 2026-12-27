// Unit tests for lob::FastBook. tests/acceptance/test_book_fast.cpp pins the shared
// typed cases, the overflow-counting rule, the 4,096-tick cap and cross-configuration state
// hashes on a random feed. These cover the parts of the window layout that a random feed over one
// seeded symbol does not reach: the best-price edge cases the task names (the best level emptied,
// the best coming from the overflow map), the window grid (sub-penny prices, boundaries, the
// sub-dollar tick), seeding edge cases, and the cost of the best-price descent.
#include <gtest/gtest.h>

#include <vector>

#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/swap_book.hpp"

namespace {

// Window for a $10.00 centre: tick 100, 10 % = 100 ticks, so [90000, 110000].
constexpr uint32_t kCenter = 100000;
constexpr uint32_t kLo = 90000;
constexpr uint32_t kHi = 110000;

}  // namespace

// --- best price: the level emptied ---------------------------------------------------------

TEST(FastBest, BestBidFallsToTheNextWindowLevelWhenTheTopEmpties) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 10, 100000);
  b.add(1, 2, 'B', 20, 99900);
  b.add(1, 3, 'B', 30, 99800);
  EXPECT_EQ(b.best(1, 'B').price, 100000u);
  ASSERT_TRUE(b.remove(1));
  EXPECT_EQ(b.best(1, 'B').price, 99900u);
  EXPECT_EQ(b.best(1, 'B').shares, 20u);
  ASSERT_TRUE(b.remove(2));
  EXPECT_EQ(b.best(1, 'B').price, 99800u);
  ASSERT_TRUE(b.remove(3));
  EXPECT_EQ(b.best(1, 'B').count, 0u);  // side empty: the summary bit went with the last level
}

TEST(FastBest, BestAskRisesWhenTheTopEmptiesAndComesBackWhenRefilled) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'S', 10, 100100);
  b.add(1, 2, 'S', 20, 100200);
  EXPECT_EQ(b.best(1, 'S').price, 100100u);
  ASSERT_TRUE(b.cancel(1, 10));  // cancel to zero: the order leaves and the level empties
  EXPECT_EQ(b.best(1, 'S').price, 100200u);
  b.add(1, 3, 'S', 5, 100100);
  EXPECT_EQ(b.best(1, 'S').price, 100100u);
  EXPECT_EQ(b.best(1, 'S').shares, 5u);
}

TEST(FastBest, PartialExecutionLeavesTheLevelAtTheTouch) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 100, 100000);
  ASSERT_TRUE(b.execute(1, 40));
  EXPECT_EQ(b.best(1, 'B').price, 100000u);
  EXPECT_EQ(b.best(1, 'B').shares, 60u);
  EXPECT_EQ(b.best(1, 'B').count, 1u);
}

// --- best price: the overflow map ------------------------------------------------------------

TEST(FastBest, OverflowBidAboveTheWindowBeatsEveryWindowLevel) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 10, kHi);          // top of the window
  b.add(1, 2, 'B', 20, kHi + 100);    // outside: overflow
  EXPECT_EQ(b.best(1, 'B').price, kHi + 100);
  EXPECT_EQ(b.best(1, 'B').shares, 20u);
  ASSERT_TRUE(b.remove(2));
  EXPECT_EQ(b.best(1, 'B').price, kHi);  // back to the window once the overflow level empties
}

TEST(FastBest, OverflowAskBelowTheWindowBeatsEveryWindowLevel) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'S', 10, kLo);
  b.add(1, 2, 'S', 20, kLo - 100);
  EXPECT_EQ(b.best(1, 'S').price, kLo - 100);
  ASSERT_TRUE(b.remove(2));
  EXPECT_EQ(b.best(1, 'S').price, kLo);
}

TEST(FastBest, UnseededLocateIsAllOverflowAndStillHasATouch) {
  lob::FastBook b;  // no seed_window at all
  b.add(7, 1, 'B', 10, 500000);
  b.add(7, 2, 'B', 20, 500100);
  b.add(7, 3, 'S', 30, 500300);
  EXPECT_EQ(b.best(7, 'B').price, 500100u);
  EXPECT_EQ(b.best(7, 'S').price, 500300u);
  EXPECT_EQ(b.overflow_ops(), b.level_ops());  // every operation overflowed
  EXPECT_EQ(b.level_ops(), 3u);
}

TEST(FastBest, EmptyAndUnknownSymbolsReportNoLevel) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  EXPECT_EQ(b.best(1, 'B').count, 0u);
  EXPECT_EQ(b.best(1, 'S').count, 0u);
  EXPECT_EQ(b.best(999, 'B').count, 0u);  // never seen: no symbol record at all
}

// --- the window grid ----------------------------------------------------------------------

TEST(FastWindowGrid, SubPennyPriceInsideTheWindowGoesToOverflow) {
  // Prices are price4, so a price inside [lo, hi] can still be off the window's one-cent grid.
  // There is no array slot for it, and pretending there is would round a real price.
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 10, 95000);  // on grid
  EXPECT_EQ(b.overflow_ops(), 0u);
  b.add(1, 2, 'B', 20, 95050);  // half a cent: off grid
  EXPECT_EQ(b.overflow_ops(), 1u);
  EXPECT_EQ(b.level(1, 'B', 95050).shares, 20u);
  EXPECT_EQ(b.level(1, 'B', 95000).shares, 10u);
  EXPECT_EQ(b.best(1, 'B').price, 95050u);  // and it is still correctly the better bid
}

TEST(FastWindowGrid, WindowBoundariesAreInclusive) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 1, kLo);
  b.add(1, 2, 'B', 1, kHi);
  EXPECT_EQ(b.overflow_ops(), 0u);
  b.add(1, 3, 'B', 1, kLo - 100);
  b.add(1, 4, 'B', 1, kHi + 100);
  EXPECT_EQ(b.overflow_ops(), 2u);
  EXPECT_EQ(b.level_ops(), 4u);
}

TEST(FastWindowGrid, SubDollarCentreUsesAOneUnitTick) {
  // PREREG.md: "tick 100 in price4 at >= $1.00, else 1". A $0.50 centre therefore covers
  // [4500, 5500] in single price4 units, so nothing inside it can be off grid.
  lob::FastBook b;
  b.seed_window(1, 5000);
  b.add(1, 1, 'B', 10, 4999);
  b.add(1, 2, 'B', 10, 4500);
  b.add(1, 3, 'B', 10, 5500);
  EXPECT_EQ(b.overflow_ops(), 0u);
  b.add(1, 4, 'B', 10, 4499);
  EXPECT_EQ(b.overflow_ops(), 1u);
  EXPECT_EQ(b.best(1, 'B').price, 5500u);
}

TEST(FastWindowGrid, SeedingIsIgnoredForACentreOfZeroAndForASecondCall) {
  // window_seeds.csv leaves the centre blank for a locate with no seed; a second seed would have
  // to move every level already in the array, which is plan item E6 and out of LEAN-40.
  lob::FastBook b;
  b.seed_window(1, 0);
  EXPECT_EQ(b.seeded_symbols(), 0u);
  b.add(1, 1, 'B', 10, kCenter);
  EXPECT_EQ(b.overflow_ops(), 1u);  // still unseeded

  b.seed_window(2, kCenter);
  b.seed_window(2, 5000000);  // ignored
  b.add(2, 2, 'B', 10, kHi);
  EXPECT_EQ(b.overflow_ops(), 1u);  // still inside the FIRST window
  EXPECT_EQ(b.seeded_symbols(), 1u);
}

TEST(FastWindowGrid, VeryCheapCentreDoesNotWrapBelowZero) {
  lob::FastBook b;
  b.seed_window(1, 5);  // 10 % of 5 is 0 ticks: a one-slot window
  b.add(1, 1, 'B', 10, 5);
  EXPECT_EQ(b.overflow_ops(), 0u);
  b.add(1, 2, 'B', 10, 6);
  EXPECT_EQ(b.overflow_ops(), 1u);
  EXPECT_EQ(b.best(1, 'B').price, 6u);
  EXPECT_EQ(b.window_slots(), 2u);  // one slot per side, not a wrapped 4-billion-slot window
}

TEST(FastWindowGrid, CentreNearTheTopOfThePriceRangeDoesNotWrapAbove) {
  // 0x7FFFFFFF is the "market price" sentinel an ITCH feed can carry; a centre anywhere near the
  // top of the price4 range must clamp rather than wrap into a span of four billion slots.
  lob::FastBook b;
  b.seed_window(1, 0xFFFFFF00u);
  EXPECT_LE(b.window_slots(), 2u * 8193u);
  // 0xFFFFFF00 is not a whole cent; since the tick-grid fix the centre snaps to 4294967000, so use that grid.
  b.add(1, 1, 'B', 10, 4294967000u);
  EXPECT_EQ(b.overflow_ops(), 0u);
  EXPECT_EQ(b.best(1, 'B').price, 4294967000u);
}

// --- the cost of the best-price descent ------------------------------------------------------

TEST(FastBestCost, DescentIsBoundedByTheSummaryNotTheWindowWidth) {
  // At the 4,096-tick cap a side spans 8,193 slots = 129 occupancy words. The two-level bitmap
  // reaches the touch in at most 3 summary words + 1 occupancy word whichever end it sits at;
  // a flat scan of the array would be up to 129 word loads (and 8,193 level reads).
  lob::FastBook b;
  b.seed_window(1, 100000000);  // $10,000.00 -> capped window
  b.add(1, 1, 'B', 10, 100000000 - 4096 * 100);  // the very bottom slot: worst case for a bid
  EXPECT_EQ(b.best_queries(), 0u);               // adds never ask for the touch
  EXPECT_EQ(b.best(1, 'B').price, uint32_t(100000000 - 4096 * 100));
  EXPECT_EQ(b.best_queries(), 1u);
  EXPECT_EQ(b.best_window_queries(), 1u);
  EXPECT_LE(b.best_scan_words_max(), 4u);
  EXPECT_LE(b.best_scan_words(), 4u);

  b.add(1, 2, 'S', 10, 100000000 + 4096 * 100);  // the very top slot: worst case for an ask
  EXPECT_EQ(b.best(1, 'S').price, uint32_t(100000000 + 4096 * 100));
  EXPECT_LE(b.best_scan_words_max(), 4u);
}

// --- queue reads over both containers --------------------------------------------------------

TEST(FastQueue, FrontAndForEachOrderWorkInTheWindowAndInOverflow) {
  // The oracle's O2 uses front() and its O5 level-cache audit uses for_each_order(); both have to
  // work whichever container the level landed in.
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 10, 'B', 100, 95000);          // window
  b.add(1, 11, 'B', 50, 95000);
  b.add(1, 20, 'B', 70, kHi + 1000);      // overflow
  b.add(1, 21, 'B', 30, kHi + 1000);
  EXPECT_EQ(*b.front(1, 'B', 95000), 10u);
  EXPECT_EQ(*b.front(1, 'B', kHi + 1000), 20u);
  for (uint32_t price : {uint32_t(95000), uint32_t(kHi + 1000)}) {
    uint64_t walked = 0;
    uint32_t count = 0;
    std::vector<uint64_t> order;
    b.for_each_order(1, 'B', price, [&](uint64_t ref, uint32_t shares) {
      walked += shares;
      ++count;
      order.push_back(ref);
    });
    const lob::LevelView lv = b.level(1, 'B', price);
    EXPECT_EQ(walked, lv.shares) << price;
    EXPECT_EQ(count, lv.count) << price;
    ASSERT_EQ(order.size(), 2u);
    EXPECT_LT(order[0], order[1]) << "oldest first at " << price;
  }
  EXPECT_FALSE(b.front(1, 'B', 95100).has_value());  // empty window slot
  EXPECT_FALSE(b.front(1, 'S', 95000).has_value());  // wrong side
}

// --- state hash parity with C-base -------------------------------------------------------------

TEST(FastHash, OverflowAndWindowLevelsAreMergedInPriceOrder) {
  // An off-grid overflow price sits BETWEEN two window prices, so the two containers have to be
  // merged rather than concatenated. C-base is the reference: it has one ordered map per side.
  lob::BaseBook a;
  lob::FastBook f;
  lob::SwapBook s;
  f.seed_window(1, 1000000);
  const struct {
    uint64_t ref;
    char side;
    uint32_t shares;
    uint32_t price;
  } feed[] = {
      {1, 'B', 100, 995000},   // window
      {2, 'B', 50, 995050},    // off grid -> overflow, between two window levels
      {3, 'B', 25, 995100},    // window
      {4, 'B', 10, 800000},    // below the window -> overflow
      {5, 'S', 70, 1005000},   // window
      {6, 'S', 15, 1005050},   // off grid -> overflow
      {7, 'S', 20, 1300000},   // above the window -> overflow
  };
  for (const auto& e : feed) {
    a.add(1, e.ref, e.side, e.shares, e.price);
    f.add(1, e.ref, e.side, e.shares, e.price);
    s.add(1, e.ref, e.side, e.shares, e.price);
  }
  EXPECT_EQ(f.state_hash(1), a.state_hash(1));
  EXPECT_EQ(s.state_hash(1), a.state_hash(1));
}

TEST(FastHash, ALevelThatEmptiedHashesLikeItNeverExisted) {
  // C-base erases an empty level outright, so C-fast must not hash a window slot whose count
  // fell to zero -- otherwise O6 would fail on every refilled level and look like a layout bug.
  lob::BaseBook a;
  lob::FastBook f;
  f.seed_window(1, 1000000);
  a.add(1, 1, 'B', 10, 1000000);
  f.add(1, 1, 'B', 10, 1000000);
  a.add(1, 2, 'B', 20, 999900);
  f.add(1, 2, 'B', 20, 999900);
  ASSERT_TRUE(a.remove(2));
  ASSERT_TRUE(f.remove(2));

  lob::BaseBook fresh_a;
  lob::FastBook fresh_f;
  fresh_f.seed_window(1, 1000000);
  fresh_a.add(1, 1, 'B', 10, 1000000);
  fresh_f.add(1, 1, 'B', 10, 1000000);
  EXPECT_EQ(f.state_hash(1), fresh_f.state_hash(1));
  EXPECT_EQ(f.state_hash(1), fresh_a.state_hash(1));
}

TEST(FastHash, ReplaceAcrossTheWindowBoundaryKeepsAllThreeConfigurationsInStep) {
  lob::BaseBook a;
  lob::FastBook f;
  lob::SwapBook s;
  f.seed_window(1, 1000000);  // [900000, 1100000]
  for (int i = 0; i < 3; ++i) {
    const uint64_t ref = uint64_t(i) + 1;
    a.add(1, ref, 'B', 10, 1000000);
    f.add(1, ref, 'B', 10, 1000000);
    s.add(1, ref, 'B', 10, 1000000);
  }
  // Window -> outside, that same order back inside, and a same-price replace.
  const struct {
    uint64_t old_ref;
    uint64_t new_ref;
    uint32_t price;
  } moves[3] = {{1, 100, 1200000}, {100, 200, 1000000}, {2, 101, 1000000}};
  for (int i = 0; i < 3; ++i) {
    a.replace(moves[i].old_ref, moves[i].new_ref, 10, moves[i].price);
    f.replace(moves[i].old_ref, moves[i].new_ref, 10, moves[i].price);
    s.replace(moves[i].old_ref, moves[i].new_ref, 10, moves[i].price);
    ASSERT_EQ(f.state_hash(1), a.state_hash(1)) << "after replace " << i;
    ASSERT_EQ(s.state_hash(1), a.state_hash(1)) << "after replace " << i;
  }
  EXPECT_EQ(f.level_ops(), 3u + 6u);  // 3 adds + 3 replaces at 2 level operations each
  EXPECT_EQ(f.overflow_ops(), 2u);    // the add outside the window and the removal of it
}

TEST(FastHash, OtherLocatesDoNotLeakIntoASymbolsHash) {
  lob::BaseBook a;
  lob::FastBook f;
  f.seed_window(1, 1000000);
  f.seed_window(2, 1000000);
  a.add(1, 1, 'B', 10, 1000000);
  f.add(1, 1, 'B', 10, 1000000);
  a.add(2, 2, 'B', 99, 1000000);
  f.add(2, 2, 'B', 99, 1000000);
  EXPECT_EQ(f.state_hash(1), a.state_hash(1));
  EXPECT_NE(f.state_hash(1), f.state_hash(2));
}

// --- level-operation accounting ----------------------------------------------------------------

TEST(FastOps, CountsOneOperationPerLevelTouchAndTwoForAReplace) {
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 100, 95000);
  EXPECT_EQ(b.level_ops(), 1u);
  b.execute(1, 40);  // partial: the level is touched, the order stays
  EXPECT_EQ(b.level_ops(), 2u);
  b.cancel(1, 10);
  EXPECT_EQ(b.level_ops(), 3u);
  b.execute(1, 50);  // to zero: the order leaves. Still ONE level touch, not two
  EXPECT_EQ(b.level_ops(), 4u);
  b.add(1, 2, 'B', 10, 95000);
  b.remove(2);
  EXPECT_EQ(b.level_ops(), 6u);
  b.add(1, 3, 'B', 10, 95000);
  b.replace(3, 4, 10, 95100);
  EXPECT_EQ(b.level_ops(), 9u);
  EXPECT_EQ(b.overflow_ops(), 0u);
  // A message naming an unknown reference touches no level at all.
  EXPECT_FALSE(b.execute(999, 1));
  EXPECT_FALSE(b.remove(999));
  EXPECT_FALSE(b.replace(999, 1000, 1, 95000));
  EXPECT_EQ(b.level_ops(), 9u);
}

TEST(FastOps, UnseededOperationsAreSeparableFromRealWindowOverflow) {
  // E-P4 is about whether the WINDOW is wide enough, so an operation on a symbol that has no
  // window at all has to be tellable from one whose price fell outside a real window.
  lob::FastBook b;
  b.seed_window(1, kCenter);
  b.add(1, 1, 'B', 10, 95000);        // in window
  b.add(1, 2, 'B', 10, kHi + 100);    // real overflow
  b.add(5, 3, 'B', 10, 95000);        // no window for locate 5
  EXPECT_EQ(b.level_ops(), 3u);
  EXPECT_EQ(b.overflow_ops(), 2u);
  EXPECT_EQ(b.unseeded_ops(), 1u);
}

TEST(FastOps, MemoryReportingFollowsTheSeededWindows) {
  lob::FastBook b;
  EXPECT_EQ(b.window_slots(), 0u);
  b.seed_window(1, kCenter);  // 201 slots per side
  EXPECT_EQ(b.window_slots(), 2u * 201u);
  EXPECT_GE(b.window_bytes(), 2u * 201u * sizeof(lob::LevelAgg));
  b.seed_window(2, 100000000);  // capped: 8,193 slots per side
  EXPECT_EQ(b.window_slots(), 2u * 201u + 2u * 8193u);
  EXPECT_EQ(b.seeded_symbols(), 2u);
  b.add(1, 1, 'B', 10, kHi + 100);
  EXPECT_EQ(b.overflow_levels(), 1u);
  ASSERT_TRUE(b.remove(1));
  EXPECT_EQ(b.overflow_levels(), 0u);  // emptied overflow levels are erased, as in C-base
}

// Tick-grid regression: a half-cent centre (a bid/ask midpoint) must still give a window on
// the whole-cent grid, so whole-cent prices inside it take array slots, not the overflow map.
TEST(FastWindowGrid, HalfCentCenterIsSnappedToTheCentGrid) {
  lob::FastBook b;
  b.seed_window(1, 100050);  // $10.005, between two cents
  b.add(1, 1, 'B', 10, 100000);
  b.add(1, 2, 'S', 10, 100100);
  b.add(1, 3, 'B', 10, 95000);
  EXPECT_EQ(b.overflow_ops(), 0u);
  EXPECT_EQ(b.best(1, 'B').price, 100000u);
  EXPECT_EQ(b.best(1, 'S').price, 100100u);
}
