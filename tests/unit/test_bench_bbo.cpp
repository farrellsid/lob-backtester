// Follow-up pass (finding M3): the top-of-book read the timed loop never did.
//
// WHY THIS FILE EXISTS. apps/lob_bench.cpp timed `itch::decode` plus `book.apply` and nothing else,
// and fast_book.hpp's own header says best() "is off the replay path entirely". So the registered
// 2.60x is the UPDATE path only: it never pays for finding the touch, which is the one read every
// consumer of a book actually makes. `lob_bench --bbo` adds that read inside the timed region of
// both modes, and include/lob/bench_touch.hpp is the read itself, lifted out of the app so it can
// be pinned here without a 4 GB input file.
//
// WHAT HAS TO BE TRUE FOR THE RE-RUN TO MEAN ANYTHING (rule 5.3):
//   1. every arm does the SAME work -- so the sink after a sequence must be identical for C-base,
//      C-fast, C-swap and winstd, or the arms are being timed on different reads;
//   2. the read happens after each A F E C X D U and NOWHERE else -- a read after an 'S' or a 'Q'
//      would be work no consumer does, and it would land unevenly across arms (an unseeded or
//      never-seen locate is the cheapest possible best() on C-fast and the cheapest on C-base too);
//   3. the sink must actually depend on price, shares AND count, or a layout could return a wrong
//      touch and still agree;
//   4. an empty side must fold a fixed marker rather than silently folding a zero level, so
//      "no bid" and "a bid of 0 shares at price 0" are not the same checksum.
//
// Nothing here prints a price: the sink is a 64-bit fold, the scenarios are synthetic bytes from
// tests/acceptance/itch_build.hpp, and the real run writes the sink only under data/processed/.
#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/bench_touch.hpp"
#include "lob/fast_book.hpp"
#include "lob/itch.hpp"
#include "lob/swap_book.hpp"
#include "lob/winstd_book.hpp"

namespace {

constexpr uint16_t kLocate = 1;
constexpr uint16_t kUnseededLocate = 2;
constexpr uint16_t kNeverSeenLocate = 9;
constexpr uint32_t kWindowCenter = 1000000;  // tick 100, 10 % -> [900000, 1100000]

// The four arms of E-P2's 2x2, fed one decoded message at a time exactly as the timed loop in
// apps/lob_bench.cpp feeds them: apply, then -- only for a book-mutating type -- read the touch of
// that message's locate into the arm's own sink.
struct FourArms {
  lob::BaseBook base;
  lob::FastBook fast;
  lob::SwapBook swap;
  lob::WinStdBook winstd;
  uint64_t base_sink = 0, fast_sink = 0, swap_sink = 0, winstd_sink = 0;
  uint64_t reads = 0;

  explicit FourArms(uint32_t center = kWindowCenter, uint16_t locate = kLocate) {
    if (center != 0) {
      fast.seed_window(locate, center);
      winstd.seed_window(locate, center);
    }
  }
};

void feed(FourArms& a, const itchb::Bytes& bytes) {
  lob::itch::Msg m;
  ASSERT_TRUE(lob::itch::decode(bytes.data(), bytes.size(), m));
  a.base.apply(m);
  a.fast.apply(m);
  a.swap.apply(m);
  a.winstd.apply(m);
  if (!lob::bench::is_touch_msg(m.type)) return;
  lob::bench::read_touch(a.base, m.locate, a.base_sink);
  lob::bench::read_touch(a.fast, m.locate, a.fast_sink);
  lob::bench::read_touch(a.swap, m.locate, a.swap_sink);
  lob::bench::read_touch(a.winstd, m.locate, a.winstd_sink);
  ++a.reads;
}

void expect_sinks_agree(const FourArms& a) {
  EXPECT_EQ(a.fast_sink, a.base_sink) << "C-fast read a different touch from C-base";
  EXPECT_EQ(a.swap_sink, a.base_sink) << "C-swap read a different touch from C-base";
  EXPECT_EQ(a.winstd_sink, a.base_sink) << "winstd read a different touch from C-base";
}

// One book, fed without the arm comparison, for the single-arm folding tests.
lob::BaseBook one_book_with(const std::vector<itchb::Bytes>& msgs) {
  lob::BaseBook b;
  lob::itch::Msg m;
  for (const itchb::Bytes& bytes : msgs) {
    if (lob::itch::decode(bytes.data(), bytes.size(), m)) b.apply(m);
  }
  return b;
}

uint64_t fold_of(std::initializer_list<lob::LevelView> levels) {
  uint64_t s = 0;
  for (const lob::LevelView& l : levels) lob::bench::fold_level(s, l);
  return s;
}

}  // namespace

// --- the gate -----------------------------------------------------------------------------------

// Exactly book_types.hpp's apply_msg dispatch: the types that move an order. Anything else is a
// message the book either records (S, H) or ignores, and reading the touch after one of those would
// be work the measured consumer does not do.
TEST(BenchBbo, TouchTypesAreExactlyTheBookMutatingTypes) {
  for (const char t : {'A', 'F', 'E', 'C', 'X', 'D', 'U'}) {
    EXPECT_TRUE(lob::bench::is_touch_msg(t)) << "type " << t << " moves an order";
  }
  for (const char t : {'S', 'H', 'P', 'Q', 'R', 'I', 'L', 'V', 'Y', 'J', 'B', 'K', 'N', 'W', '\0'}) {
    EXPECT_FALSE(lob::bench::is_touch_msg(t)) << "type " << t << " moves no order";
  }
}

TEST(BenchBbo, NonBookMessagesMakeNoRead) {
  FourArms a;
  feed(a, itchb::S(1, 'Q'));
  feed(a, itchb::H(kLocate, 2, "AAPL", 'T'));
  feed(a, itchb::R(kLocate, 3, "AAPL", 100));
  EXPECT_EQ(a.reads, 0u);
  EXPECT_EQ(a.base_sink, 0u) << "no book message has arrived, so nothing may have been folded";

  feed(a, itchb::A(kLocate, 4, 10, 'B', 100, "AAPL", kWindowCenter));
  EXPECT_EQ(a.reads, 1u);
  const uint64_t after_add = a.base_sink;
  EXPECT_NE(after_add, 0u);

  // A hidden execution ('P') and a cross print ('Q') change no order, so they must change no sink.
  feed(a, itchb::P(kLocate, 5, 999, 'B', 5, "AAPL", kWindowCenter, 11));
  feed(a, itchb::Q(kLocate, 6, 500, "AAPL", kWindowCenter, 12, 'O'));
  EXPECT_EQ(a.reads, 1u);
  EXPECT_EQ(a.base_sink, after_add);
  expect_sinks_agree(a);
}

// --- what the fold covers -------------------------------------------------------------------

TEST(BenchBbo, ReadTouchFoldsBothSidesInBidThenAskOrder) {
  const lob::BaseBook b = one_book_with({itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", 999000),
                                         itchb::A(kLocate, 2, 11, 'S', 70, "AAPL", 1001000)});
  uint64_t sink = 0;
  lob::bench::read_touch(b, kLocate, sink);
  EXPECT_EQ(sink, fold_of({b.best(kLocate, 'B'), b.best(kLocate, 'S')}));
  EXPECT_NE(sink, fold_of({b.best(kLocate, 'S'), b.best(kLocate, 'B')}))
      << "the fold must be order-sensitive, or a bid/ask swap would checksum the same";
}

TEST(BenchBbo, PriceSharesAndCountAllEnterTheSink) {
  // Three books that differ in exactly one field of the best bid.
  const lob::BaseBook px = one_book_with({itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", 999000)});
  const lob::BaseBook px2 = one_book_with({itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", 999100)});
  const lob::BaseBook sh = one_book_with({itchb::A(kLocate, 1, 10, 'B', 101, "AAPL", 999000)});
  const lob::BaseBook ct = one_book_with({itchb::A(kLocate, 1, 10, 'B', 50, "AAPL", 999000),
                                          itchb::A(kLocate, 2, 11, 'B', 50, "AAPL", 999000)});
  uint64_t s_px = 0, s_px2 = 0, s_sh = 0, s_ct = 0;
  lob::bench::read_touch(px, kLocate, s_px);
  lob::bench::read_touch(px2, kLocate, s_px2);
  lob::bench::read_touch(sh, kLocate, s_sh);
  lob::bench::read_touch(ct, kLocate, s_ct);
  EXPECT_NE(s_px, s_px2) << "price must enter the sink";
  EXPECT_NE(s_px, s_sh) << "shares must enter the sink";
  // `ct` has the same total shares (100) at the same price as `px`, and differs only in count.
  EXPECT_EQ(ct.best(kLocate, 'B').shares, px.best(kLocate, 'B').shares);
  EXPECT_NE(ct.best(kLocate, 'B').count, px.best(kLocate, 'B').count);
  EXPECT_NE(s_px, s_ct) << "order count must enter the sink";
}

TEST(BenchBbo, AnEmptySideFoldsTheFixedMarker) {
  const lob::BaseBook b = one_book_with({itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", 999000)});
  uint64_t one_sided = 0;
  lob::bench::read_touch(b, kLocate, one_sided);
  uint64_t expect_one_sided = 0;
  lob::bench::fold_level(expect_one_sided, b.best(kLocate, 'B'));
  lob::bench::fold(expect_one_sided, lob::bench::kEmptySide);
  EXPECT_EQ(one_sided, expect_one_sided) << "the empty ask must fold the marker";

  // A symbol the book has never seen folds the marker on both sides.
  uint64_t never_seen = 0;
  lob::bench::read_touch(b, kNeverSeenLocate, never_seen);
  uint64_t two_markers = 0;
  lob::bench::fold(two_markers, lob::bench::kEmptySide);
  lob::bench::fold(two_markers, lob::bench::kEmptySide);
  EXPECT_EQ(never_seen, two_markers);
  EXPECT_NE(never_seen, 0u) << "an empty touch must still change the sink";

  // "no level" and "a level of zero shares at price zero" must not checksum the same.
  uint64_t zero_level = 0;
  lob::bench::fold_level(zero_level, lob::LevelView{0, 0, 1});
  uint64_t marker = 0;
  lob::bench::fold(marker, lob::bench::kEmptySide);
  EXPECT_NE(zero_level, marker);
}

// A sink is a running fold over every read, not a hash of the final state: two histories that end
// in the same book must still be told apart, because a layout that returns the wrong touch halfway
// through and the right one at the end is exactly the bug this guards against.
TEST(BenchBbo, TheSinkDependsOnTheWholeHistoryNotTheFinalState) {
  FourArms a;
  feed(a, itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", 999000));
  feed(a, itchb::A(kLocate, 2, 11, 'B', 50, "AAPL", 998000));
  feed(a, itchb::D(kLocate, 3, 10));

  FourArms c;
  feed(c, itchb::A(kLocate, 1, 11, 'B', 50, "AAPL", 998000));
  EXPECT_EQ(c.base.state_hash(kLocate), a.base.state_hash(kLocate))
      << "the two histories must end in the same book for this test to say anything";
  EXPECT_NE(c.base_sink, a.base_sink);
  expect_sinks_agree(a);
  expect_sinks_agree(c);
}

TEST(BenchBbo, ReadingTheTouchChangesNoBook) {
  FourArms a;
  feed(a, itchb::A(kLocate, 1, 10, 'B', 100, "AAPL", kWindowCenter));
  const uint64_t h = a.base.state_hash(kLocate);
  const size_t orders = a.base.order_count();
  uint64_t throwaway = 0;
  for (int i = 0; i < 50; ++i) {
    lob::bench::read_touch(a.base, kLocate, throwaway);
    lob::bench::read_touch(a.fast, kLocate, throwaway);
    lob::bench::read_touch(a.swap, kLocate, throwaway);
    lob::bench::read_touch(a.winstd, kLocate, throwaway);
  }
  EXPECT_EQ(a.base.state_hash(kLocate), h);
  EXPECT_EQ(a.fast.state_hash(kLocate), h);
  EXPECT_EQ(a.winstd.state_hash(kLocate), h);
  EXPECT_EQ(a.base.order_count(), orders);
  EXPECT_EQ(a.fast.order_count(), orders);
  // m3 (follow-up pass): best() bumps C-fast's own mutable counters, so with --bbo they now run inside
  // the timed loop. They stay, because the locked tests/acceptance/test_book_fast.cpp pins them --
  // they bias AGAINST C-fast, which makes the measured speedup conservative.
  EXPECT_GT(a.fast.best_queries(), 100u) << "two sides x 50 reads x (the one feed call) at least";
  EXPECT_GT(a.winstd.best_queries(), 100u);
}

// --- the four arms agree ------------------------------------------------------------------------

TEST(BenchBbo, SinkAgreesAcrossTheFourConfigurations) {
  FourArms a;
  feed(a, itchb::S(1, 'Q'));
  feed(a, itchb::H(kLocate, 2, "AAPL", 'T'));
  feed(a, itchb::A(kLocate, 3, 10, 'B', 100, "AAPL", kWindowCenter));
  feed(a, itchb::A(kLocate, 4, 11, 'B', 50, "AAPL", 1001000));   // a better bid, in the window
  feed(a, itchb::A(kLocate, 5, 12, 'S', 70, "AAPL", 1005000));
  feed(a, itchb::F(kLocate, 6, 13, 'S', 30, "AAPL", 1005000, "MPID"));
  feed(a, itchb::E(kLocate, 7, 11, 20, 901));                    // partial fill of the touch
  feed(a, itchb::X(kLocate, 8, 11, 999));                        // over-cancel: clamped, order goes
  feed(a, itchb::U(kLocate, 9, 12, 14, 70, 1004000));            // replace to a better ask
  feed(a, itchb::C(kLocate, 10, 14, 10, 902, 'Y', 1004000));
  feed(a, itchb::D(kLocate, 11, 14));
  EXPECT_EQ(a.reads, 9u);
  EXPECT_NE(a.base_sink, 0u);
  expect_sinks_agree(a);
}

// The paths that can only differ between the window arms and the std::map arms: a touch that lives
// in the overflow map, a touch off the penny grid inside the window, and a touch on a locate that
// never got a window at all.
TEST(BenchBbo, SinkAgreesAcrossTheOverflowAndOffGridPaths) {
  FourArms a;
  feed(a, itchb::A(kLocate, 1, 20, 'B', 50, "AAPL", kWindowCenter));
  feed(a, itchb::A(kLocate, 2, 21, 'B', 20, "AAPL", 1200000));   // above the window: best, overflow
  feed(a, itchb::A(kLocate, 3, 22, 'B', 10, "AAPL", 1000050));   // inside, off the grid: overflow
  feed(a, itchb::A(kLocate, 4, 23, 'S', 10, "AAPL", 700000));    // below the window: best ask
  feed(a, itchb::D(kLocate, 5, 21));                             // the overflow best bid leaves
  feed(a, itchb::D(kLocate, 6, 22));
  feed(a, itchb::A(kLocate, 7, 24, 'B', 10, "AAPL", 900000));    // the low edge: still in window
  feed(a, itchb::A(kLocate, 8, 25, 'B', 10, "AAPL", 899900));    // one tick below: overflow
  EXPECT_GT(a.fast.overflow_ops(), 0u) << "the scenario must have used the overflow map";
  EXPECT_EQ(a.winstd.overflow_ops(), a.fast.overflow_ops());
  expect_sinks_agree(a);
}

TEST(BenchBbo, SinkAgreesOnALocateWithNoWindow) {
  FourArms a;  // kUnseededLocate is never seeded in either window arm
  feed(a, itchb::A(kUnseededLocate, 1, 30, 'B', 10, "AMD", kWindowCenter));
  feed(a, itchb::A(kUnseededLocate, 2, 31, 'S', 20, "AMD", 1001000));
  feed(a, itchb::U(kUnseededLocate, 3, 30, 32, 10, 1000500));
  feed(a, itchb::D(kUnseededLocate, 4, 31));
  EXPECT_EQ(a.fast.unseeded_ops(), a.fast.level_ops());
  expect_sinks_agree(a);
}

TEST(BenchBbo, SinkAgreesWhenNoArmHasAWindow) {
  FourArms a(0);  // neither window arm is seeded at all
  feed(a, itchb::A(kLocate, 1, 40, 'B', 10, "AAPL", 1000000));
  feed(a, itchb::A(kLocate, 2, 41, 'S', 10, "AAPL", 1001000));
  feed(a, itchb::E(kLocate, 3, 40, 4, 900));
  feed(a, itchb::X(kLocate, 4, 41, 10));
  EXPECT_EQ(a.fast.window_slots(), 0u);
  expect_sinks_agree(a);
}

// The run-time counterpart of the scenarios: 40,000 mixed messages over one seeded and one unseeded
// locate, with the touch read after every book-mutating message, as the timed slice does.
TEST(BenchBbo, SinkAgreesOverALongMixedFeed) {
  FourArms a;
  std::mt19937_64 rng(20261224);
  std::vector<std::pair<uint64_t, uint16_t>> live;
  uint64_t next = 1;
  for (int i = 0; i < 40000; ++i) {
    const uint16_t loc = (rng() % 8 == 0) ? kUnseededLocate : kLocate;
    if (live.size() < 40 || rng() % 3 != 0) {
      const uint32_t px = 880000 + uint32_t(rng() % 4801) * 50;  // in, out and off the grid
      const char side = (rng() & 1) ? 'B' : 'S';
      feed(a, itchb::A(loc, uint64_t(i), next, side, uint32_t(1 + rng() % 900), "AAPL", px));
      live.emplace_back(next, loc);
      ++next;
    } else {
      const size_t k = size_t(rng() % live.size());
      const uint64_t ref = live[k].first;
      const uint16_t rloc = live[k].second;
      const uint64_t roll = rng() % 4;
      if (roll == 0) {
        feed(a, itchb::D(rloc, uint64_t(i), ref));
        live[k] = live.back();
        live.pop_back();
      } else if (roll == 1) {
        feed(a, itchb::X(rloc, uint64_t(i), ref, uint32_t(1 + rng() % 200)));
      } else if (roll == 2) {
        feed(a, itchb::E(rloc, uint64_t(i), ref, uint32_t(1 + rng() % 200), uint64_t(i)));
      } else {
        const uint32_t px = 880000 + uint32_t(rng() % 4801) * 50;
        feed(a, itchb::U(rloc, uint64_t(i), ref, next, uint32_t(1 + rng() % 900), px));
        live[k].first = next;
        ++next;
      }
    }
    if (i % 997 == 0) expect_sinks_agree(a);
  }
  EXPECT_EQ(a.reads, 40000u);
  expect_sinks_agree(a);
  EXPECT_GT(a.fast.overflow_ops(), 0u);
  EXPECT_LT(a.fast.overflow_ops(), a.fast.level_ops());
}
