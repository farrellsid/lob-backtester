#include "book_cases.hpp"
#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/swap_book.hpp"
using FastTypes = ::testing::Types<lob::FastBook, lob::SwapBook>;
INSTANTIATE_TYPED_TEST_SUITE_P(Fast, BookCases, FastTypes);

// Window rule (plan §2, "Windows"): seed_window(locate, center) covers center +/- 10 %,
// capped at 4,096 ticks per side; tick = 100 (one cent) when center >= 10000 ($1.00), else 1.
// A level operation is one touch of a level aggregate: add, execute, cancel, delete = 1 each,
// replace = 2. It is an overflow operation when the price lies outside the window or the
// locate was never seeded.
TEST(FastWindow, OverflowCounting) {
  lob::FastBook b;
  b.seed_window(1, 100000);           // $10.00 -> window [90000, 110000]
  b.add(1, 1, 'B', 10, 95000);        // in window
  b.add(1, 2, 'B', 10, 120000);       // overflow
  b.add(2, 3, 'S', 10, 100000);       // locate 2 never seeded -> overflow
  EXPECT_EQ(b.level_ops(), 3u);
  EXPECT_EQ(b.overflow_ops(), 2u);
  b.replace(1, 4, 10, 89000);         // remove in-window + add outside = 2 ops, 1 overflow
  EXPECT_EQ(b.level_ops(), 5u);
  EXPECT_EQ(b.overflow_ops(), 3u);
  EXPECT_EQ(b.best(1, 'B').price, 120000u);
}

TEST(FastWindow, CapAt4096Ticks) {
  lob::FastBook b;
  b.seed_window(1, 100000000);        // $10,000.00: 10 % = 100,000 ticks, capped at 4,096
  b.add(1, 1, 'B', 1, 100000000 - 4096 * 100);   // edge: inside
  b.add(1, 2, 'B', 1, 100000000 - 4097 * 100);   // outside
  EXPECT_EQ(b.overflow_ops(), 1u);
}

TEST(CrossConfig, SameStateHashOnRandomFeed) {
  lob::BaseBook a; lob::FastBook f; lob::SwapBook s;
  f.seed_window(1, 1000000);
  std::mt19937_64 rng(11);
  std::vector<uint64_t> live; uint64_t next = 1;
  for (int i = 0; i < 50000; ++i) {
    if (live.size() < 50 || rng() % 3 == 0) {
      uint32_t px = 900000 + uint32_t(rng() % 3000) * 100;  // some outside the window
      char side = (rng() & 1) ? 'B' : 'S'; uint32_t sh = uint32_t(1 + rng() % 900);
      a.add(1, next, side, sh, px); f.add(1, next, side, sh, px); s.add(1, next, side, sh, px);
      live.push_back(next++);
    } else {
      size_t k = size_t(rng() % live.size()); uint64_t r = live[k];
      a.remove(r); f.remove(r); s.remove(r);
      live[k] = live.back(); live.pop_back();
    }
    if (i % 997 == 0) { ASSERT_EQ(a.state_hash(1), f.state_hash(1)); ASSERT_EQ(a.state_hash(1), s.state_hash(1)); }
  }
  EXPECT_EQ(a.state_hash(1), f.state_hash(1));
}
