#include <gtest/gtest.h>

#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"

// tests/acceptance/book_cases.hpp pins the behaviour every configuration must share. These
// cover the choices B1 had to make that the locked cases leave open, so the later FastBook and
// SwapBook inherit a written-down contract rather than whatever BaseBook happens to do:
// over-cancel, duplicate references, what a replace carries over, which message types move
// nothing, and the halt tracking the oracle gates on.

namespace {

lob::itch::Msg dec(const itchb::Bytes& b) {
  lob::itch::Msg m;
  EXPECT_TRUE(lob::itch::decode(b.data(), b.size(), m));
  return m;
}

}  // namespace

// --- over-cancel and over-execute ---------------------------------------------------------

TEST(BaseBookExtra, OverCancelRemovesTheOrderAndLeavesTheLevelExact) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 40, 1000000);
  EXPECT_TRUE(b.cancel(10, 150));  // more than the order has left: clamped, order leaves
  EXPECT_FALSE(b.find(10).has_value());
  EXPECT_EQ(b.level(1, 'B', 1000000).shares, 40u);
  EXPECT_EQ(b.level(1, 'B', 1000000).count, 1u);
  EXPECT_EQ(*b.front(1, 'B', 1000000), 11u);
  EXPECT_EQ(b.order_count(), 1u);
}

TEST(BaseBookExtra, OverExecuteRemovesTheOrderAndLeavesTheLevelExact) {
  lob::BaseBook b;
  b.add(1, 10, 'S', 100, 1000100);
  EXPECT_TRUE(b.execute(10, 101));
  EXPECT_FALSE(b.find(10).has_value());
  EXPECT_EQ(b.best(1, 'S').count, 0u);
  EXPECT_EQ(b.order_count(), 0u);
}

TEST(BaseBookExtra, ExactCancelAndExactExecuteBothRemoveTheOrder) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  EXPECT_TRUE(b.cancel(10, 100));
  EXPECT_EQ(b.order_count(), 0u);
  b.add(1, 11, 'B', 100, 1000000);
  EXPECT_TRUE(b.execute(11, 100));
  EXPECT_EQ(b.order_count(), 0u);
  EXPECT_EQ(b.best(1, 'B').count, 0u);
}

TEST(BaseBookExtra, ZeroShareReductionKeepsTheOrder) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  EXPECT_TRUE(b.cancel(10, 0));
  EXPECT_EQ(b.find(10)->shares, 100u);
  EXPECT_EQ(b.level(1, 'B', 1000000).shares, 100u);
}

// --- duplicate references -------------------------------------------------------------------

TEST(BaseBookExtra, DuplicateAddIsRejectedAndChangesNothing) {
  lob::BaseBook b;
  ASSERT_TRUE(b.add(1, 10, 'B', 100, 1000000));
  uint64_t before = b.state_hash(1);
  EXPECT_FALSE(b.add(1, 10, 'S', 7, 2000000));  // same live reference
  EXPECT_EQ(b.state_hash(1), before);
  EXPECT_EQ(b.order_count(), 1u);
  EXPECT_EQ(b.find(10)->side, 'B');
  EXPECT_EQ(b.find(10)->shares, 100u);
}

TEST(BaseBookExtra, ReferenceIsReusableOnceTheOrderHasLeft) {
  lob::BaseBook b;
  ASSERT_TRUE(b.add(1, 10, 'B', 100, 1000000));
  ASSERT_TRUE(b.remove(10));
  EXPECT_TRUE(b.add(1, 10, 'S', 50, 1000100));  // ITCH does reuse references across the day
  EXPECT_EQ(b.find(10)->side, 'S');
}

// --- replace ---------------------------------------------------------------------------------

TEST(BaseBookExtra, ReplaceKeepsSideAndSymbolEvenAcrossTheSpread) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 20, 'S', 100, 1000100);
  // The new price is above the ask: a replace still cannot change the side ('U' carries no
  // side field), so this stays a bid and the book is left crossed for the oracle's O3 to count.
  ASSERT_TRUE(b.replace(10, 11, 100, 1000200));
  auto o = b.find(11);
  ASSERT_TRUE(o.has_value());
  EXPECT_EQ(o->side, 'B');
  EXPECT_EQ(o->locate, 1);
  EXPECT_EQ(b.best(1, 'B').price, 1000200u);
  EXPECT_EQ(b.best(1, 'S').price, 1000100u);
}

TEST(BaseBookExtra, ReplaceOntoALiveReferenceDropsTheOldOrderAndReports) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 100, 1000000);
  // The new reference is already live, so the add half fails. The cancel half has happened:
  // the book matches Nasdaq's "cancel then enter", and O5's reference-reuse counter reports it.
  EXPECT_FALSE(b.replace(10, 11, 50, 1000000));
  EXPECT_FALSE(b.find(10).has_value());
  EXPECT_EQ(b.order_count(), 1u);
  EXPECT_EQ(b.level(1, 'B', 1000000).shares, 100u);
}

TEST(BaseBookExtra, ReplaceToTheSameReferenceReentersAtTheBack) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 100, 1000000);
  ASSERT_TRUE(b.replace(10, 10, 60, 1000000));  // same reference, same price
  EXPECT_EQ(*b.front(1, 'B', 1000000), 11u);    // still loses priority
  EXPECT_EQ(b.find(10)->shares, 60u);
  EXPECT_EQ(b.level(1, 'B', 1000000).shares, 160u);
}

TEST(BaseBookExtra, ReplaceOfAnUnknownReferenceChangesNothing) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  uint64_t before = b.state_hash(1);
  EXPECT_FALSE(b.replace(99, 100, 10, 1000000));
  EXPECT_EQ(b.state_hash(1), before);
  EXPECT_EQ(b.order_count(), 1u);
}

// --- dispatch ----------------------------------------------------------------------------------

TEST(BaseBookExtra, NonOrderMessageTypesMoveNothing) {
  lob::BaseBook b;
  b.apply(dec(itchb::A(3, 1, 1, 'B', 100, "AAPL", 2080000)));
  uint64_t before = b.state_hash(3);
  b.apply(dec(itchb::P(3, 2, 0, 'B', 500, "AAPL", 2080000, 7)));  // hidden execution
  b.apply(dec(itchb::Q(3, 3, 5000, "AAPL", 2080000, 8, 'O')));    // opening cross print
  b.apply(dec(itchb::R(3, 4, "AAPL", 100)));                      // stock directory
  for (char t : {'I', 'L', 'Y', 'B', 'V', 'J'}) {
    auto raw = itchb::hdr(t, 3, 5);
    raw.resize(lob::itch::body_len(t), 0);
    b.apply(dec(raw));
  }
  EXPECT_EQ(b.state_hash(3), before);
  EXPECT_EQ(b.order_count(), 1u);
  EXPECT_EQ(b.level(3, 'B', 2080000).shares, 100u);
}

TEST(BaseBookExtra, CrossExecutionTakesSharesOutLikeAPlainExecution) {
  lob::BaseBook b;
  b.apply(dec(itchb::A(1, 1, 10, 'S', 100, "AAPL", 2080000)));
  // 'C' prints at its own price, but the shares leave the order's own level, not the print's.
  b.apply(dec(itchb::C(1, 2, 10, 40, 5, 'Y', 2070000)));
  EXPECT_EQ(b.level(1, 'S', 2080000).shares, 60u);
  EXPECT_EQ(b.level(1, 'S', 2070000).count, 0u);
  EXPECT_EQ(b.find(10)->price, 2080000u);
}

// --- halts and the session gate -----------------------------------------------------------------

TEST(BaseBookExtra, SessionAndHaltStateTrackTheGate) {
  lob::BaseBook b;
  EXPECT_EQ(b.session().event(), 0);
  EXPECT_EQ(b.session().stock_state(1), 0);
  EXPECT_FALSE(b.session().continuous(1));

  b.apply(dec(itchb::S(100, 'O')));  // start of messages
  EXPECT_FALSE(b.session().continuous(1));
  b.apply(dec(itchb::H(1, 200, "AAPL", 'T')));
  EXPECT_FALSE(b.session().continuous(1));  // symbol trading, market not open yet

  b.apply(dec(itchb::S(300, 'Q')));
  EXPECT_TRUE(b.session().continuous(1));
  EXPECT_FALSE(b.session().continuous(2));  // another symbol has had no 'H' yet

  b.apply(dec(itchb::H(1, 400, "AAPL", 'H')));  // halted
  EXPECT_FALSE(b.session().continuous(1));
  EXPECT_EQ(b.session().state_since(1), 400u);

  b.apply(dec(itchb::H(1, 500, "AAPL", 'T')));  // resumed: e4's one-second window starts here
  EXPECT_TRUE(b.session().continuous(1));
  EXPECT_EQ(b.session().state_since(1), 500u);

  b.apply(dec(itchb::H(1, 600, "AAPL", 'T')));  // repeated state is not a new transition
  EXPECT_EQ(b.session().state_since(1), 500u);

  b.apply(dec(itchb::S(700, 'M')));  // end of market hours
  EXPECT_FALSE(b.session().continuous(1));
}

TEST(BaseBookExtra, HaltsDoNotChangeTheBook) {
  lob::BaseBook b;
  b.apply(dec(itchb::S(1, 'Q')));
  b.apply(dec(itchb::H(1, 2, "AAPL", 'T')));
  b.apply(dec(itchb::A(1, 3, 10, 'B', 100, "AAPL", 1000000)));
  uint64_t before = b.state_hash(1);
  b.apply(dec(itchb::H(1, 4, "AAPL", 'H')));
  // A halt leaves resting orders in place: Nasdaq does not purge the book, and cancels during
  // the halt arrive as ordinary 'D'/'X' messages.
  EXPECT_EQ(b.state_hash(1), before);
  EXPECT_EQ(b.order_count(), 1u);
  b.apply(dec(itchb::D(1, 5, 10)));
  EXPECT_EQ(b.order_count(), 0u);
}

// --- symbols and memory ----------------------------------------------------------------------

TEST(BaseBookExtra, SymbolsAreIndependentAndSparseLocatesWork) {
  lob::BaseBook b;
  b.add(9000, 1, 'B', 100, 1000000);
  b.add(1, 2, 'B', 200, 1000000);
  EXPECT_EQ(b.best(9000, 'B').shares, 100u);
  EXPECT_EQ(b.best(1, 'B').shares, 200u);
  EXPECT_EQ(b.best(8999, 'B').count, 0u);
  EXPECT_EQ(b.state_hash(8999), b.state_hash(5000));  // both empty
  EXPECT_NE(b.state_hash(9000), b.state_hash(1));     // different shares
}

TEST(BaseBookExtra, ArenaSlotsAreBoundedByPeakLiveOrdersNotTotalOrders) {
  lob::BaseBook b;
  for (uint64_t i = 0; i < 5000; ++i) {
    ASSERT_TRUE(b.add(1, i, 'B', 10, 1000000));
    ASSERT_TRUE(b.remove(i));
  }
  EXPECT_EQ(b.order_count(), 0u);
  EXPECT_EQ(b.order_slots(), 1u);  // one slot, reused 5000 times
}

TEST(BaseBookExtra, EmptyLevelsAreErasedSoBestIsAlwaysTheTouch) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000100);
  b.add(1, 11, 'B', 100, 1000000);
  ASSERT_TRUE(b.remove(10));
  EXPECT_EQ(b.best(1, 'B').price, 1000000u);
  EXPECT_EQ(b.level(1, 'B', 1000100).count, 0u);
  // The erased level must not survive in the hash either.
  lob::BaseBook c;
  c.add(1, 11, 'B', 100, 1000000);
  EXPECT_EQ(b.state_hash(1), c.state_hash(1));
}

TEST(BaseBookExtra, ForEachOrderWalksTheQueueOldestFirstAndMatchesTheCache) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 40, 1000000);
  b.add(1, 12, 'B', 7, 1000000);
  ASSERT_TRUE(b.execute(10, 30));  // partial fill keeps its place at the head
  ASSERT_TRUE(b.remove(11));
  std::vector<uint64_t> refs;
  uint64_t shares = 0;
  b.for_each_order(1, 'B', 1000000, [&](uint64_t ref, uint32_t sh) {
    refs.push_back(ref);
    shares += sh;
  });
  EXPECT_EQ(refs, (std::vector<uint64_t>{10, 12}));
  EXPECT_EQ(shares, b.level(1, 'B', 1000000).shares);  // O5's level-cache check
  EXPECT_EQ(shares, 77u);

  std::vector<uint64_t> none;
  b.for_each_order(1, 'S', 1000000, [&](uint64_t ref, uint32_t) { none.push_back(ref); });
  b.for_each_order(9, 'B', 1000000, [&](uint64_t ref, uint32_t) { none.push_back(ref); });
  EXPECT_TRUE(none.empty());
}

TEST(BaseBookExtra, FrontAndFindOnUnknownThings) {
  lob::BaseBook b;
  EXPECT_FALSE(b.front(1, 'B', 1000000).has_value());
  EXPECT_FALSE(b.find(1).has_value());
  b.add(1, 10, 'B', 100, 1000000);
  EXPECT_FALSE(b.front(1, 'S', 1000000).has_value());
  EXPECT_FALSE(b.front(1, 'B', 999999).has_value());
  EXPECT_FALSE(b.front(2, 'B', 1000000).has_value());
}

// --- top_levels (the private replay's ladder) -------------------------------------------

TEST(BaseBookExtra, TopLevelsOrdersBidsDescendingAndAsksAscending) {
  lob::BaseBook b;
  b.add(1, 10, 'B', 100, 999000);
  b.add(1, 11, 'B', 50, 1001000);
  b.add(1, 12, 'B', 10, 1000000);
  b.add(1, 20, 'S', 30, 1002000);
  b.add(1, 21, 'S', 70, 1001500);

  const std::vector<lob::LevelView> bids = b.top_levels(1, 'B', 10);
  ASSERT_EQ(bids.size(), 3u);
  EXPECT_EQ(bids[0].price, 1001000u);
  EXPECT_EQ(bids[1].price, 1000000u);
  EXPECT_EQ(bids[2].price, 999000u);

  const std::vector<lob::LevelView> asks = b.top_levels(1, 'S', 10);
  ASSERT_EQ(asks.size(), 2u);
  EXPECT_EQ(asks[0].price, 1001500u);
  EXPECT_EQ(asks[0].shares, 70u);
  EXPECT_EQ(asks[1].price, 1002000u);
}

TEST(BaseBookExtra, TopLevelsIsTruncatedToN) {
  lob::BaseBook b;
  for (int i = 0; i < 5; ++i) {
    b.add(1, uint64_t(i + 1), 'B', 10, uint32_t(1000000 - i * 100));
  }
  const std::vector<lob::LevelView> top2 = b.top_levels(1, 'B', 2);
  ASSERT_EQ(top2.size(), 2u);
  EXPECT_EQ(top2[0].price, 1000000u);
  EXPECT_EQ(top2[1].price, 999900u);
}

TEST(BaseBookExtra, TopLevelsOnAnEmptyOrUnknownSymbolIsEmpty) {
  lob::BaseBook b;
  EXPECT_TRUE(b.top_levels(1, 'B', 10).empty());
  b.add(1, 10, 'B', 100, 1000000);
  EXPECT_TRUE(b.top_levels(1, 'S', 10).empty());
  EXPECT_TRUE(b.top_levels(2, 'B', 10).empty());
}
