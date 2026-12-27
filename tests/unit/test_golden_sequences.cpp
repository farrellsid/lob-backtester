// Golden synthetic sequences, each a hand-built byte-exact ITCH message stream
// (tests/acceptance/itch_build.hpp) decoded and replayed, via apply_msg, into all three book
// configurations (C-base, C-fast, C-swap). Every scenario asserts the book state hash agrees
// across all three (the O6 property, tests/acceptance/test_book_fast.cpp's CrossConfig test,
// here on hand-picked sequences rather than a random feed) and that best() on each touched side
// matches an explicit expected value on every configuration, not just agreement between them.
//
// Bytes come only from itch_build.hpp, never from the real day (plan menu V2, "golden sequences
// are SYNTHETIC"). lob::FastBook is seeded with the same window centre (1,000,000 -> tick 100,
// 10% = 1,000 ticks, so [900000, 1100000]) in every scenario so C-fast's window/overflow split is
// actually exercised rather than degenerating to all-overflow.
#include <gtest/gtest.h>

#include <cstdint>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/itch.hpp"
#include "lob/swap_book.hpp"

namespace {

constexpr uint16_t kLocate = 1;
constexpr uint32_t kWindowCenter = 1000000;  // seeds FastBook to [900000, 1100000]

struct ThreeBooks {
  lob::BaseBook base;
  lob::FastBook fast;
  lob::SwapBook swap;

  ThreeBooks() { fast.seed_window(kLocate, kWindowCenter); }
};

void feed_all(ThreeBooks& bks, const itchb::Bytes& bytes) {
  lob::itch::Msg m;
  ASSERT_TRUE(lob::itch::decode(bytes.data(), bytes.size(), m));
  bks.base.apply(m);
  bks.fast.apply(m);
  bks.swap.apply(m);
}

void expect_hash_parity(const ThreeBooks& bks, uint16_t locate) {
  const uint64_t ref = bks.base.state_hash(locate);
  EXPECT_EQ(bks.fast.state_hash(locate), ref) << "C-fast diverged from C-base";
  EXPECT_EQ(bks.swap.state_hash(locate), ref) << "C-swap diverged from C-base";
}

void expect_best_all(const ThreeBooks& bks, uint16_t locate, char side, uint32_t price,
                      uint64_t shares, uint32_t count) {
  auto check = [&](const char* name, lob::LevelView lv) {
    EXPECT_EQ(lv.price, price) << name << " price";
    EXPECT_EQ(lv.shares, shares) << name << " shares";
    EXPECT_EQ(lv.count, count) << name << " count";
  };
  check("base", bks.base.best(locate, side));
  check("fast", bks.fast.best(locate, side));
  check("swap", bks.swap.best(locate, side));
}

}  // namespace

// --- 1. partial fills ------------------------------------------------------------------------

TEST(Golden, PartialFills) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", kWindowCenter));
  feed_all(bks, itchb::A(kLocate, 2, 11, 'B', 50, "AAPL", kWindowCenter));
  feed_all(bks, itchb::E(kLocate, 3, 10, 40, 701));  // ref10: 100 -> 60
  feed_all(bks, itchb::E(kLocate, 4, 11, 20, 702));  // ref11: 50 -> 30
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 90, 2);
  expect_hash_parity(bks, kLocate);
}

// --- 2. replace chains -----------------------------------------------------------------------

TEST(Golden, ReplaceChain) {
  ThreeBooks bks;
  constexpr uint32_t kPrice = 1005000;
  feed_all(bks, itchb::A(kLocate, 1, 20, 'S', 100, "AAPL", kPrice));
  feed_all(bks, itchb::A(kLocate, 2, 21, 'S', 100, "AAPL", kPrice));
  feed_all(bks, itchb::U(kLocate, 3, 20, 22, 100, kPrice));  // same price: loses priority only
  feed_all(bks, itchb::U(kLocate, 4, 22, 23, 90, kPrice));   // chain continues, shares shrink
  feed_all(bks, itchb::U(kLocate, 5, 23, 24, 90, kPrice));   // chain continues again, unchanged
  // ref20/22/23 are all gone; only ref21 (100) and ref24 (90) remain, in that time order.
  EXPECT_EQ(*bks.base.front(kLocate, 'S', kPrice), 21u);
  EXPECT_FALSE(bks.base.find(20).has_value());
  EXPECT_FALSE(bks.base.find(22).has_value());
  EXPECT_FALSE(bks.base.find(23).has_value());
  ASSERT_TRUE(bks.base.find(24).has_value());
  expect_best_all(bks, kLocate, 'S', kPrice, 190, 2);
  expect_hash_parity(bks, kLocate);
}

// --- 3. replace to a new price level ----------------------------------------------------------

TEST(Golden, ReplaceToNewPriceLevel) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 30, 'B', 50, "AAPL", 998000));
  feed_all(bks, itchb::A(kLocate, 2, 31, 'B', 50, "AAPL", 998000));
  // ref30 moves from 998000 to a brand new level at 997000; ref31 stays behind.
  feed_all(bks, itchb::U(kLocate, 3, 30, 32, 50, 997000));
  EXPECT_EQ(bks.base.level(kLocate, 'B', 998000).shares, 50u);
  EXPECT_EQ(bks.base.level(kLocate, 'B', 998000).count, 1u);
  EXPECT_EQ(bks.base.level(kLocate, 'B', 997000).shares, 50u);
  EXPECT_EQ(bks.base.level(kLocate, 'B', 997000).count, 1u);
  // The best bid is still the higher, now-smaller level: 998000 beats the new 997000 level.
  expect_best_all(bks, kLocate, 'B', 998000, 50, 1);
  expect_hash_parity(bks, kLocate);
}

// --- 4. delete of the best level --------------------------------------------------------------

TEST(Golden, DeleteOfBestLevel) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 40, 'B', 100, "AAPL", 1002000));
  feed_all(bks, itchb::A(kLocate, 2, 41, 'B', 50, "AAPL", 1001000));
  expect_best_all(bks, kLocate, 'B', 1002000, 100, 1);
  feed_all(bks, itchb::D(kLocate, 3, 40));  // the only order at the best level leaves
  // The best level is erased outright (book_types.hpp), so best() falls straight to 1001000.
  expect_best_all(bks, kLocate, 'B', 1001000, 50, 1);
  expect_hash_parity(bks, kLocate);
}

// --- 5. crossed then uncrossed ------------------------------------------------------------------

TEST(Golden, CrossedThenUncrossed) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 50, 'B', 100, "AAPL", 1010000));
  feed_all(bks, itchb::A(kLocate, 2, 51, 'S', 100, "AAPL", 1005000));
  // The book stores the crossed state as-is (design rule: "a real crossed book is a finding,
  // not something the engine should paper over"); nothing in the book's own logic prevents it.
  {
    const auto bb = bks.base.best(kLocate, 'B');
    const auto ba = bks.base.best(kLocate, 'S');
    EXPECT_GT(bb.price, ba.price) << "book should be crossed";
    EXPECT_EQ(bks.fast.best(kLocate, 'B').price, bb.price);
    EXPECT_EQ(bks.swap.best(kLocate, 'B').price, bb.price);
  }
  expect_hash_parity(bks, kLocate);

  feed_all(bks, itchb::X(kLocate, 3, 50, 100));              // cancel the crossing bid to zero
  feed_all(bks, itchb::A(kLocate, 4, 52, 'B', 50, "AAPL", 1000000));  // a sane bid below the ask
  {
    const auto bb = bks.base.best(kLocate, 'B');
    const auto ba = bks.base.best(kLocate, 'S');
    EXPECT_LT(bb.price, ba.price) << "book should be uncrossed";
  }
  expect_best_all(bks, kLocate, 'B', 1000000, 50, 1);
  expect_best_all(bks, kLocate, 'S', 1005000, 100, 1);
  expect_hash_parity(bks, kLocate);
}

// --- 6. halt and resume -----------------------------------------------------------------------

TEST(Golden, HaltAndResume) {
  ThreeBooks bks;
  feed_all(bks, itchb::S(0, 'Q'));                         // start of regular trading hours
  feed_all(bks, itchb::H(kLocate, 1, "AAPL", 'T'));        // the day's first H: the open
  feed_all(bks, itchb::A(kLocate, 2, 60, 'B', 10, "AAPL", kWindowCenter));
  const uint64_t hash_before = bks.base.state_hash(kLocate);
  expect_hash_parity(bks, kLocate);

  feed_all(bks, itchb::H(kLocate, 3, "AAPL", 'H'));        // halted: resting orders stay put
  EXPECT_EQ(bks.base.state_hash(kLocate), hash_before) << "a halt must change no order";
  EXPECT_EQ(bks.fast.state_hash(kLocate), hash_before);
  EXPECT_EQ(bks.swap.state_hash(kLocate), hash_before);
  EXPECT_FALSE(bks.base.session().continuous(kLocate));

  feed_all(bks, itchb::H(kLocate, 4, "AAPL", 'T'));        // resumed
  EXPECT_EQ(bks.base.state_hash(kLocate), hash_before) << "resume must change no order either";
  EXPECT_TRUE(bks.base.session().continuous(kLocate));
  EXPECT_EQ(bks.base.session().state_since(kLocate), 4u);
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 10, 1);
  expect_hash_parity(bks, kLocate);
}

// --- 7. an overflow-window order becoming best --------------------------------------------------

TEST(Golden, OverflowOrderBecomesBest) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 70, 'B', 50, "AAPL", kWindowCenter));  // inside [900000,1100000]
  feed_all(bks, itchb::A(kLocate, 2, 71, 'B', 20, "AAPL", 800000));         // below the window: overflow
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 50, 1);                // the window order still wins
  feed_all(bks, itchb::D(kLocate, 3, 70));  // the window's only order leaves
  // Nothing is left in the window on this side; the resting overflow order -- worse in absolute
  // price, but the only one left -- becomes the best. This is the case FastBook's best() has to
  // fall through to the overflow map for; C-base/C-swap reach the same answer trivially via their
  // one ordered map, which is exactly what the cross-config hash/best parity below confirms.
  expect_best_all(bks, kLocate, 'B', 800000, 20, 1);
  expect_hash_parity(bks, kLocate);
}

// --- 8. reference reuse after delete ------------------------------------------------------------

TEST(Golden, RefReuseAfterDelete) {
  ThreeBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 80, 'B', 40, "AAPL", 999000));
  feed_all(bks, itchb::D(kLocate, 2, 80));  // ref80 retired; ITCH may reuse it later in the day
  EXPECT_FALSE(bks.base.find(80).has_value());
  feed_all(bks, itchb::A(kLocate, 3, 80, 'B', 77, "AAPL", 999500));  // same ref, now a new order
  ASSERT_TRUE(bks.base.find(80).has_value());
  EXPECT_EQ(bks.base.find(80)->shares, 77u);
  EXPECT_EQ(bks.base.find(80)->price, 999500u);
  EXPECT_EQ(bks.base.order_count(), 1u);
  EXPECT_EQ(bks.fast.order_count(), 1u);
  EXPECT_EQ(bks.swap.order_count(), 1u);
  // The old level (999000) is gone; the new order's level (999500) is now the only, best, level.
  expect_best_all(bks, kLocate, 'B', 999500, 77, 1);
  expect_hash_parity(bks, kLocate);
}
