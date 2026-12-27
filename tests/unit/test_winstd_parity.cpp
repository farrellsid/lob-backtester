// Follow-up pass (finding M4): the fourth arm. PREREG.md's E-P2 splits the C-base -> C-fast gap
// between two changes -- the level container and the order index -- but the registered work built only three of
// the four cells of that 2x2, so the level share was a residual rather than a measurement:
//
//        index:        std::unordered_map        OpenIndex
//   levels: std::map   C-base                    C-swap
//   levels: window     winstd  <-- NEW     C-fast
//
// `winstd` is lob::WinStdBook = FastBookT<detail::StdOrderIndex>: C-fast's flat price window with
// C-base's std::unordered_map order index. For the 2x2 to identify anything, the fourth cell must
// differ from C-fast in the index AND IN NOTHING ELSE, which is what the static_asserts below pin
// at compile time (one class template, two instantiations -- exactly as C-swap is one alias over
// MapBookT) and what the parity scenarios below pin at run time.
//
// The scenarios are the golden sequences' style (tests/unit/test_golden_sequences.cpp): byte-exact
// synthetic ITCH from tests/acceptance/itch_build.hpp, decoded and replayed through apply_msg, with
// the state hash and best() on both sides compared across all four configurations AFTER EVERY
// MESSAGE rather than at the end of a scenario -- a divergence that a later message happens to heal
// is still a divergence. Bytes never come from the real day (plan menu V2).
//
// The window-overflow cases are the ones that matter most here: the window book reaches a level
// through a flat array, an occupancy bitmap, or the overflow std::map, and best() has to merge the
// first and the last. Those paths are shared by `fast` and `winstd` by construction, so the
// scenarios below also assert that the two agree on level_ops/overflow_ops exactly -- if they ever
// did not, "only the index differs" would be false and the E-P2 shares would be measuring two
// changes at once.
#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <type_traits>
#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/itch.hpp"
#include "lob/open_index.hpp"
#include "lob/swap_book.hpp"
#include "lob/winstd_book.hpp"

namespace {

constexpr uint16_t kLocate = 1;
constexpr uint16_t kUnseededLocate = 2;
constexpr uint32_t kWindowCenter = 1000000;  // tick 100, 10 % = 1,000 ticks -> [900000, 1100000]

// The 2x2 at compile time. These are the whole point of the task: a second hand-written window book
// would make any accidental divergence between two copies part of the measured gap, with nothing in
// the record to say so.
static_assert(std::is_same<lob::FastBook, lob::FastBookT<lob::OpenIndex<uint32_t>>>::value,
              "C-fast must be FastBookT over the hand-written open-addressing index");
static_assert(std::is_same<lob::WinStdBook, lob::FastBookT<lob::detail::StdOrderIndex>>::value,
              "winstd must be the SAME window book over std::unordered_map");
static_assert(!std::is_same<lob::FastBook, lob::WinStdBook>::value,
              "the two arms must be distinct types");
static_assert(std::is_same<lob::BaseBook, lob::MapBookT<lob::detail::StdOrderIndex>>::value,
              "C-base's index must be the one winstd borrows");
static_assert(std::is_same<lob::SwapBook, lob::MapBookT<lob::OpenIndex<uint32_t>>>::value,
              "C-swap's index must be the one C-fast uses");

struct FourBooks {
  lob::BaseBook base;
  lob::FastBook fast;
  lob::SwapBook swap;
  lob::WinStdBook winstd;
  std::vector<uint16_t> watch{kLocate};

  explicit FourBooks(uint32_t center = kWindowCenter, uint16_t locate = kLocate) {
    if (center != 0) {
      fast.seed_window(locate, center);
      winstd.seed_window(locate, center);
    }
  }
};

void expect_parity_at(const FourBooks& bks, uint16_t locate) {
  const uint64_t h = bks.base.state_hash(locate);
  EXPECT_EQ(bks.fast.state_hash(locate), h) << "C-fast diverged from C-base at locate " << locate;
  EXPECT_EQ(bks.swap.state_hash(locate), h) << "C-swap diverged from C-base at locate " << locate;
  EXPECT_EQ(bks.winstd.state_hash(locate), h) << "winstd diverged from C-base at locate " << locate;
  for (const char side : {'B', 'S'}) {
    const lob::LevelView r = bks.base.best(locate, side);
    auto same = [&](const char* name, lob::LevelView v) {
      EXPECT_EQ(v.price, r.price) << name << " best price, locate " << locate << " side " << side;
      EXPECT_EQ(v.shares, r.shares) << name << " best shares, locate " << locate << " side " << side;
      EXPECT_EQ(v.count, r.count) << name << " best count, locate " << locate << " side " << side;
    };
    same("fast", bks.fast.best(locate, side));
    same("swap", bks.swap.best(locate, side));
    same("winstd", bks.winstd.best(locate, side));
  }
  EXPECT_EQ(bks.fast.order_count(), bks.base.order_count());
  EXPECT_EQ(bks.swap.order_count(), bks.base.order_count());
  EXPECT_EQ(bks.winstd.order_count(), bks.base.order_count());
  // Only the index differs: the two window arms must have touched the same levels the same way.
  EXPECT_EQ(bks.winstd.level_ops(), bks.fast.level_ops()) << "winstd/C-fast level_ops differ";
  EXPECT_EQ(bks.winstd.overflow_ops(), bks.fast.overflow_ops())
      << "winstd/C-fast overflow_ops differ";
  EXPECT_EQ(bks.winstd.window_slots(), bks.fast.window_slots());
}

void feed_all(FourBooks& bks, const itchb::Bytes& bytes) {
  lob::itch::Msg m;
  ASSERT_TRUE(lob::itch::decode(bytes.data(), bytes.size(), m));
  bks.base.apply(m);
  bks.fast.apply(m);
  bks.swap.apply(m);
  bks.winstd.apply(m);
  for (const uint16_t locate : bks.watch) expect_parity_at(bks, locate);
}

// An explicit expected touch, on all four, so the scenarios assert a value and not merely agreement.
void expect_best_all(const FourBooks& bks, uint16_t locate, char side, uint32_t price,
                     uint64_t shares, uint32_t count) {
  auto check = [&](const char* name, lob::LevelView lv) {
    EXPECT_EQ(lv.price, price) << name << " price";
    EXPECT_EQ(lv.shares, shares) << name << " shares";
    EXPECT_EQ(lv.count, count) << name << " count";
  };
  check("base", bks.base.best(locate, side));
  check("fast", bks.fast.best(locate, side));
  check("swap", bks.swap.best(locate, side));
  check("winstd", bks.winstd.best(locate, side));
}

}  // namespace

// --- the golden scenarios, with the fourth arm ------------------------------------------------

TEST(WinStdParity, PartialFills) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", kWindowCenter));
  feed_all(bks, itchb::A(kLocate, 2, 11, 'B', 50, "AAPL", kWindowCenter));
  feed_all(bks, itchb::E(kLocate, 3, 10, 40, 701));
  feed_all(bks, itchb::E(kLocate, 4, 11, 20, 702));
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 90, 2);
}

TEST(WinStdParity, ReplaceChain) {
  FourBooks bks;
  constexpr uint32_t kPrice = 1005000;
  feed_all(bks, itchb::A(kLocate, 1, 20, 'S', 100, "AAPL", kPrice));
  feed_all(bks, itchb::A(kLocate, 2, 21, 'S', 100, "AAPL", kPrice));
  feed_all(bks, itchb::U(kLocate, 3, 20, 22, 100, kPrice));
  feed_all(bks, itchb::U(kLocate, 4, 22, 23, 90, kPrice));
  feed_all(bks, itchb::U(kLocate, 5, 23, 24, 90, kPrice));
  // The replace chain must leave the same FIFO order in every arm: ref21 keeps the front.
  EXPECT_EQ(*bks.base.front(kLocate, 'S', kPrice), 21u);
  EXPECT_EQ(*bks.fast.front(kLocate, 'S', kPrice), 21u);
  EXPECT_EQ(*bks.swap.front(kLocate, 'S', kPrice), 21u);
  EXPECT_EQ(*bks.winstd.front(kLocate, 'S', kPrice), 21u);
  EXPECT_FALSE(bks.winstd.find(23).has_value());
  ASSERT_TRUE(bks.winstd.find(24).has_value());
  EXPECT_TRUE(bks.winstd.find(24)->uborn) << "the U-born bit must survive the index swap";
  expect_best_all(bks, kLocate, 'S', kPrice, 190, 2);
}

TEST(WinStdParity, ReplaceToNewPriceLevel) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 30, 'B', 50, "AAPL", 998000));
  feed_all(bks, itchb::A(kLocate, 2, 31, 'B', 50, "AAPL", 998000));
  feed_all(bks, itchb::U(kLocate, 3, 30, 32, 50, 997000));
  EXPECT_EQ(bks.winstd.level(kLocate, 'B', 998000).shares, 50u);
  EXPECT_EQ(bks.winstd.level(kLocate, 'B', 997000).count, 1u);
  expect_best_all(bks, kLocate, 'B', 998000, 50, 1);
}

TEST(WinStdParity, DeleteOfBestLevel) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 40, 'B', 100, "AAPL", 1002000));
  feed_all(bks, itchb::A(kLocate, 2, 41, 'B', 50, "AAPL", 1001000));
  expect_best_all(bks, kLocate, 'B', 1002000, 100, 1);
  feed_all(bks, itchb::D(kLocate, 3, 40));
  expect_best_all(bks, kLocate, 'B', 1001000, 50, 1);
}

TEST(WinStdParity, CrossedThenUncrossed) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 50, 'B', 100, "AAPL", 1010000));
  feed_all(bks, itchb::A(kLocate, 2, 51, 'S', 100, "AAPL", 1005000));
  EXPECT_GT(bks.winstd.best(kLocate, 'B').price, bks.winstd.best(kLocate, 'S').price)
      << "the crossed state is stored as-is in every arm";
  feed_all(bks, itchb::X(kLocate, 3, 50, 100));
  feed_all(bks, itchb::A(kLocate, 4, 52, 'B', 50, "AAPL", 1000000));
  EXPECT_LT(bks.winstd.best(kLocate, 'B').price, bks.winstd.best(kLocate, 'S').price);
  expect_best_all(bks, kLocate, 'B', 1000000, 50, 1);
  expect_best_all(bks, kLocate, 'S', 1005000, 100, 1);
}

TEST(WinStdParity, HaltAndResume) {
  FourBooks bks;
  feed_all(bks, itchb::S(0, 'Q'));
  feed_all(bks, itchb::H(kLocate, 1, "AAPL", 'T'));
  feed_all(bks, itchb::A(kLocate, 2, 60, 'B', 10, "AAPL", kWindowCenter));
  const uint64_t hash_before = bks.base.state_hash(kLocate);
  feed_all(bks, itchb::H(kLocate, 3, "AAPL", 'H'));
  EXPECT_EQ(bks.winstd.state_hash(kLocate), hash_before) << "a halt must change no order";
  EXPECT_FALSE(bks.winstd.session().continuous(kLocate));
  feed_all(bks, itchb::H(kLocate, 4, "AAPL", 'T'));
  EXPECT_TRUE(bks.winstd.session().continuous(kLocate));
  EXPECT_EQ(bks.winstd.session().state_since(kLocate), 4u);
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 10, 1);
}

TEST(WinStdParity, RefReuseAfterDelete) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 80, 'B', 40, "AAPL", 999000));
  feed_all(bks, itchb::D(kLocate, 2, 80));
  EXPECT_FALSE(bks.winstd.find(80).has_value());
  feed_all(bks, itchb::A(kLocate, 3, 80, 'B', 77, "AAPL", 999500));
  ASSERT_TRUE(bks.winstd.find(80).has_value());
  EXPECT_EQ(bks.winstd.find(80)->shares, 77u);
  EXPECT_FALSE(bks.winstd.find(80)->uborn) << "a reused arena slot must clear the U-born bit";
  expect_best_all(bks, kLocate, 'B', 999500, 77, 1);
}

// --- the window/overflow paths ------------------------------------------------------------------

TEST(WinStdParity, OverflowOrderBecomesBest) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 70, 'B', 50, "AAPL", kWindowCenter));
  feed_all(bks, itchb::A(kLocate, 2, 71, 'B', 20, "AAPL", 800000));  // below the window
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 50, 1);
  EXPECT_EQ(bks.winstd.overflow_ops(), 1u);
  feed_all(bks, itchb::D(kLocate, 3, 70));  // the window's only order on this side leaves
  expect_best_all(bks, kLocate, 'B', 800000, 20, 1);
}

TEST(WinStdParity, OverflowAboveTheWindowBecomesBest) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 90, 'B', 50, "AAPL", kWindowCenter));
  // Above the window: it is the BEST bid, so best() has to prefer the overflow map over an
  // occupied window slot rather than merely falling through to it when the window is empty.
  feed_all(bks, itchb::A(kLocate, 2, 91, 'B', 30, "AAPL", 1200000));
  expect_best_all(bks, kLocate, 'B', 1200000, 30, 1);
  feed_all(bks, itchb::A(kLocate, 3, 92, 'S', 30, "AAPL", 700000));  // below the window, best ask
  expect_best_all(bks, kLocate, 'S', 700000, 30, 1);
  EXPECT_EQ(bks.winstd.overflow_ops(), 2u);
  feed_all(bks, itchb::D(kLocate, 4, 91));
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 50, 1);
}

TEST(WinStdParity, SubPennyPriceInsideTheWindowGoesToOverflow) {
  FourBooks bks;
  // On the grid: a window slot. Half a cent above it: inside [900000, 1100000] but off the tick
  // grid, so it has no slot and lands in the overflow map -- and it is the better bid, which is
  // the case that forces the merge inside best() and inside state_hash().
  feed_all(bks, itchb::A(kLocate, 1, 100, 'B', 10, "AAPL", 1000000));
  feed_all(bks, itchb::A(kLocate, 2, 101, 'B', 10, "AAPL", 1000050));
  EXPECT_EQ(bks.winstd.overflow_ops(), 1u);
  expect_best_all(bks, kLocate, 'B', 1000050, 10, 1);
  feed_all(bks, itchb::A(kLocate, 3, 102, 'B', 10, "AAPL", 999950));  // off-grid, between slots
  expect_best_all(bks, kLocate, 'B', 1000050, 10, 1);
  feed_all(bks, itchb::D(kLocate, 4, 101));
  expect_best_all(bks, kLocate, 'B', 1000000, 10, 1);
  feed_all(bks, itchb::D(kLocate, 5, 100));
  expect_best_all(bks, kLocate, 'B', 999950, 10, 1);
}

TEST(WinStdParity, WindowEdgesAreInsideTheWindow) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 110, 'B', 10, "AAPL", 900000));   // low edge: inside
  feed_all(bks, itchb::A(kLocate, 2, 111, 'S', 10, "AAPL", 1100000));  // high edge: inside
  EXPECT_EQ(bks.winstd.overflow_ops(), 0u) << "both edges must have a window slot";
  feed_all(bks, itchb::A(kLocate, 3, 112, 'B', 10, "AAPL", 899900));   // one tick below: overflow
  feed_all(bks, itchb::A(kLocate, 4, 113, 'S', 10, "AAPL", 1100100));  // one tick above: overflow
  EXPECT_EQ(bks.winstd.overflow_ops(), 2u);
  expect_best_all(bks, kLocate, 'B', 900000, 10, 1);
  expect_best_all(bks, kLocate, 'S', 1100000, 10, 1);
}

TEST(WinStdParity, UnseededLocateIsAllOverflow) {
  FourBooks bks;
  bks.watch.push_back(kUnseededLocate);
  feed_all(bks, itchb::A(kUnseededLocate, 1, 120, 'B', 10, "AMD", kWindowCenter));
  feed_all(bks, itchb::A(kUnseededLocate, 2, 121, 'B', 20, "AMD", 1001000));
  EXPECT_EQ(bks.winstd.overflow_ops(), 2u);
  EXPECT_EQ(bks.winstd.unseeded_ops(), 2u);
  expect_best_all(bks, kUnseededLocate, 'B', 1001000, 20, 1);
  feed_all(bks, itchb::U(kUnseededLocate, 3, 121, 122, 20, 1003000));
  expect_best_all(bks, kUnseededLocate, 'B', 1003000, 20, 1);
  feed_all(bks, itchb::D(kUnseededLocate, 4, 122));
  expect_best_all(bks, kUnseededLocate, 'B', kWindowCenter, 10, 1);
  // The seeded locate in the same books is untouched by any of it.
  expect_best_all(bks, kLocate, 'B', 0, 0, 0);
}

TEST(WinStdParity, NoWindowAtAllStillAgrees) {
  FourBooks bks(0);  // neither window book is seeded: every price goes to the overflow map
  feed_all(bks, itchb::A(kLocate, 1, 130, 'B', 10, "AAPL", 1000000));
  feed_all(bks, itchb::A(kLocate, 2, 131, 'S', 10, "AAPL", 1001000));
  feed_all(bks, itchb::E(kLocate, 3, 130, 4, 900));
  feed_all(bks, itchb::X(kLocate, 4, 131, 10));
  EXPECT_EQ(bks.winstd.window_slots(), 0u);
  EXPECT_EQ(bks.winstd.overflow_ops(), bks.winstd.level_ops());
  expect_best_all(bks, kLocate, 'B', 1000000, 6, 1);
  expect_best_all(bks, kLocate, 'S', 0, 0, 0);
}

TEST(WinStdParity, ExecutionsAndCancelsAcrossBothStores) {
  FourBooks bks;
  feed_all(bks, itchb::A(kLocate, 1, 140, 'S', 100, "AAPL", 1050000));   // in window
  feed_all(bks, itchb::A(kLocate, 2, 141, 'S', 100, "AAPL", 1150000));   // overflow
  feed_all(bks, itchb::F(kLocate, 3, 142, 'S', 50, "AAPL", 1050000, "MPID"));
  feed_all(bks, itchb::E(kLocate, 4, 140, 40, 801));                     // partial, in window
  feed_all(bks, itchb::C(kLocate, 5, 141, 30, 802, 'Y', 1150000));       // partial, overflow
  feed_all(bks, itchb::X(kLocate, 6, 142, 25));                          // partial cancel
  expect_best_all(bks, kLocate, 'S', 1050000, 85, 2);
  feed_all(bks, itchb::E(kLocate, 7, 140, 999, 803));  // over-execution: clamped, order leaves
  expect_best_all(bks, kLocate, 'S', 1050000, 25, 1);
  feed_all(bks, itchb::D(kLocate, 8, 142));
  expect_best_all(bks, kLocate, 'S', 1150000, 70, 1);
}

TEST(WinStdParity, NonBookMessagesMoveNothing) {
  FourBooks bks;
  feed_all(bks, itchb::R(kLocate, 1, "AAPL", 100));
  feed_all(bks, itchb::A(kLocate, 2, 150, 'B', 10, "AAPL", kWindowCenter));
  const uint64_t h = bks.base.state_hash(kLocate);
  feed_all(bks, itchb::P(kLocate, 3, 999, 'B', 5, "AAPL", kWindowCenter, 11));  // hidden execution
  feed_all(bks, itchb::Q(kLocate, 4, 500, "AAPL", kWindowCenter, 12, 'O'));     // cross print
  EXPECT_EQ(bks.winstd.state_hash(kLocate), h);
  EXPECT_EQ(bks.winstd.level_ops(), bks.fast.level_ops());
  expect_best_all(bks, kLocate, 'B', kWindowCenter, 10, 1);
}

// --- a long mixed feed ---------------------------------------------------------------------------

// The run-time counterpart of the static_asserts: 60,000 adds, replaces and removals mixing
// in-window, off-grid and out-of-window prices across two locates (one seeded, one not), with the
// four state hashes compared often. The index is the only thing that differs, so the only way this
// can fail is an index bug that the acceptance tests' own random feed (two arms) cannot see.
TEST(WinStdParity, LongMixedFeedAgreesOnEveryHash) {
  FourBooks bks;
  bks.watch.push_back(kUnseededLocate);
  std::mt19937_64 rng(20261224);
  std::vector<std::pair<uint64_t, uint16_t>> live;
  uint64_t next = 1;
  lob::itch::Msg m;
  auto apply = [&](const itchb::Bytes& bytes) {
    ASSERT_TRUE(lob::itch::decode(bytes.data(), bytes.size(), m));
    bks.base.apply(m);
    bks.fast.apply(m);
    bks.swap.apply(m);
    bks.winstd.apply(m);
  };
  for (int i = 0; i < 60000; ++i) {
    const uint16_t loc = (rng() % 8 == 0) ? kUnseededLocate : kLocate;
    if (live.size() < 40 || rng() % 3 != 0) {
      // Spread over [880000, 1120000] in half-cent steps: inside the window, outside it on both
      // sides, and off the penny grid.
      const uint32_t px = 880000 + uint32_t(rng() % 4801) * 50;
      const char side = (rng() & 1) ? 'B' : 'S';
      const uint32_t sh = uint32_t(1 + rng() % 900);
      apply(itchb::A(loc, uint64_t(i), next, side, sh, "AAPL", px));
      live.emplace_back(next, loc);
      ++next;
    } else {
      const size_t k = size_t(rng() % live.size());
      const uint64_t ref = live[k].first;
      const uint16_t rloc = live[k].second;
      const uint64_t roll = rng() % 4;
      if (roll == 0) {
        apply(itchb::D(rloc, uint64_t(i), ref));
        live[k] = live.back();
        live.pop_back();
      } else if (roll == 1) {
        apply(itchb::X(rloc, uint64_t(i), ref, uint32_t(1 + rng() % 200)));
      } else if (roll == 2) {
        apply(itchb::E(rloc, uint64_t(i), ref, uint32_t(1 + rng() % 200), uint64_t(i)));
      } else {
        const uint32_t px = 880000 + uint32_t(rng() % 4801) * 50;
        apply(itchb::U(rloc, uint64_t(i), ref, next, uint32_t(1 + rng() % 900), px));
        live[k].first = next;
        ++next;
      }
    }
    if (i % 499 == 0) {
      ASSERT_EQ(bks.fast.state_hash(kLocate), bks.base.state_hash(kLocate)) << "at i=" << i;
      ASSERT_EQ(bks.swap.state_hash(kLocate), bks.base.state_hash(kLocate)) << "at i=" << i;
      ASSERT_EQ(bks.winstd.state_hash(kLocate), bks.base.state_hash(kLocate)) << "at i=" << i;
      ASSERT_EQ(bks.winstd.state_hash(kUnseededLocate), bks.base.state_hash(kUnseededLocate))
          << "at i=" << i;
    }
  }
  for (const uint16_t loc : bks.watch) expect_parity_at(bks, loc);
  // The feed has to have exercised both stores, or the scenario proves nothing about the merge.
  EXPECT_GT(bks.winstd.overflow_ops(), 0u);
  EXPECT_LT(bks.winstd.overflow_ops(), bks.winstd.level_ops());
  EXPECT_GT(bks.winstd.order_count(), 0u);
}
