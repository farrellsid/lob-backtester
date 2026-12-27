#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/oracle.hpp"

// Follow-up pass (finding C1). The registered post-hoc "open" counter anchors to the symbol's
// FIRST H 'T' of the day. On an ITCH day every symbol's H messages arrive in the pre-market
// spin-up, hours before S 'Q', so "within 1 s of the first H 'T'" can never overlap the
// continuous-trading gate and the counter reads 0 by construction -- a vacuous zero that was
// reported as a finding (reviews-2026-07-12/lob-review-validator.md, C1).
//
// This file pins the fix, which is POST-HOC and additive. Nothing registered moves:
//   * post_hoc_open_cross   unclassified violations within 1 s after the locate's own opening
//                           cross (a 'Q' with cross type 'O'), the event that actually starts
//                           continuous trading for a Nasdaq-listed symbol;
//   * post_hoc_open_second  kept, with exactly its old meaning, so the two can be reported side
//                           by side and the old one labelled for what it is;
//   * by_minute             gated executions, O2 unclassified and O2 e3 per minute since
//                           09:30:00 ET, which is the histogram rule 5.1
//                           is decided on;
//   * gate                  an OPT-IN per-symbol gate. The default is the registered
//                           market-wide gate, unchanged.
//
// The gate matters because the registered gate is market-wide (S 'Q' plus the symbol's H 'T'),
// and a Nasdaq-listed symbol is not in continuous trading until its OWN opening cross has
// printed; executions checked before that are checked too early. `symbol_cross` is therefore a
// measurement of whether the open residue is a gating artefact, never a replacement for the
// registered gate.

namespace {

constexpr uint64_t kSec = 1000000000ULL;
constexpr uint64_t kMin = 60ULL * kSec;
constexpr uint64_t kPre = 14400ULL * kSec;        // 04:00:00 ET: where the day's H messages live
constexpr uint64_t kOpen = 34200ULL * kSec;       // 09:30:00 ET, minute bin 0
constexpr uint64_t kPrefixEnd = 36000ULL * kSec;  // 10:00:00 ET, PREREG.md's untimed prefix end
constexpr uint32_t kPrice = 1000000;              // the only level used here

constexpr int kO1 = 0, kO2 = 1;
constexpr int kE3 = 2, kUncl = 4;

struct OracleOpen : ::testing::Test {
  lob::BaseBook book;
  std::unique_ptr<lob::Oracle<lob::BaseBook>> o;

  // Each test picks its own gate, so the oracle is built per test rather than in SetUp.
  void start(lob::Gate g) {
    lob::OracleOptions opt;
    opt.gate = g;
    o = std::make_unique<lob::Oracle<lob::BaseBook>>(book, opt);
  }

  void feed(const itchb::Bytes& x) {
    lob::itch::Msg m;
    ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m));
    o->on_message(m);
  }

  // The real shape of the day: the symbol's trading state is set hours before the market-hours
  // system event, which is exactly why the first-H-'T' anchor cannot fire inside the gate.
  void session_open(uint64_t h_ts = kPre, uint64_t s_ts = kOpen) {
    feed(itchb::H(1, h_ts, "AAPL", 'T'));
    feed(itchb::S(s_ts, 'Q'));
  }

  // n bids at one price, oldest first, references first_ref .. first_ref + n - 1. Executing any
  // but the oldest live one is an O2 violation.
  void deep(uint64_t t, uint64_t first_ref, int n) {
    for (int i = 0; i < n; ++i) {
      feed(itchb::A(1, t + uint64_t(i), first_ref + uint64_t(i), 'B', 100, "AAPL", kPrice));
    }
  }

  const lob::OracleCounts& c() const { return o->counts(); }
  uint64_t cls(int check, int ex) const { return o->counts().cls[check][ex]; }
};

}  // namespace

// --- (a) the re-anchored open counter -------------------------------------------------------

TEST_F(OracleOpen, UnclassifiedWithinOneSecondAfterTheOpeningCrossIsCounted) {
  start(lob::Gate::kMarket);
  session_open();
  const uint64_t cross = kOpen + kSec / 10;
  feed(itchb::Q(1, cross, 1000, "AAPL", kPrice, 1, 'O'));
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, cross + kSec / 2, 2, 100, 2));  // skips ref 1, half a second after the cross

  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().post_hoc_open_cross[kO2], 1u);
  // The registered counter is anchored to the pre-market H 'T', hours earlier: 0 by construction.
  EXPECT_EQ(c().post_hoc_open_second[kO2], 0u);
  EXPECT_EQ(c().post_hoc_open_cross[kO1], 0u);
}

TEST_F(OracleOpen, UnclassifiedTwoSecondsAfterTheOpeningCrossIsNotCounted) {
  start(lob::Gate::kMarket);
  session_open();
  const uint64_t cross = kOpen + kSec / 10;
  feed(itchb::Q(1, cross, 1000, "AAPL", kPrice, 1, 'O'));
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, cross + 2 * kSec, 2, 100, 2));

  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().post_hoc_open_cross[kO2], 0u);
}

// The old counter keeps EXACTLY its old meaning: within 1 s of the symbol's first H 'T'. Pinned
// so the fix cannot quietly redefine a number that is already published as a zero.
TEST_F(OracleOpen, TheFirstHTAnchorKeepsItsOldMeaning) {
  start(lob::Gate::kMarket);
  session_open(kOpen, kOpen);  // an H 'T' that does land inside the gate
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, kOpen + kSec / 2, 2, 100, 1));

  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().post_hoc_open_second[kO2], 1u);
  EXPECT_EQ(c().post_hoc_open_cross[kO2], 0u);  // no 'Q' printed at all
}

TEST_F(OracleOpen, TheFirstHTAnchorStillDoesNotFireASecondLater) {
  start(lob::Gate::kMarket);
  session_open(kOpen, kOpen);
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, kOpen + 2 * kSec, 2, 100, 1));

  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().post_hoc_open_second[kO2], 0u);
}

// The zero-price fix guards the WINDOW SEED against a zero price; it says nothing about timing. A cross print
// with no shares and no price is still the event that opens the symbol.
TEST_F(OracleOpen, AZeroShareZeroPriceOpeningCrossStillMarksTheEvent) {
  start(lob::Gate::kMarket);
  session_open();
  const uint64_t cross = kOpen + kSec / 10;
  feed(itchb::Q(1, cross, 0, "AAPL", 0, 1, 'O'));
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, cross + kSec / 2, 2, 100, 2));

  EXPECT_EQ(c().post_hoc_open_cross[kO2], 1u);
}

TEST_F(OracleOpen, AClosingCrossDoesNotMarkTheOpen) {
  start(lob::Gate::kMarket);
  session_open();
  const uint64_t cross = kOpen + kSec / 10;
  feed(itchb::Q(1, cross, 1000, "AAPL", kPrice, 1, 'C'));
  deep(kOpen + kSec / 5, 1, 3);
  feed(itchb::E(1, cross + kSec / 2, 2, 100, 2));

  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().post_hoc_open_cross[kO2], 0u);
}

// --- (b) the opt-in per-symbol gate ---------------------------------------------------------

TEST_F(OracleOpen, SymbolCrossGateSkipsExecutionsBeforeTheSymbolsOwnCross) {
  start(lob::Gate::kSymbolCross);
  session_open();
  deep(kOpen + kSec / 10, 1, 3);

  feed(itchb::E(1, kOpen + kSec, 2, 100, 1));  // after S 'Q', before this locate's Q 'O'
  EXPECT_EQ(c().checked_exec, 0u);
  EXPECT_EQ(c().o2, 0u);

  feed(itchb::Q(1, kOpen + 2 * kSec, 1000, "AAPL", kPrice, 2, 'O'));
  feed(itchb::E(1, kOpen + 3 * kSec, 3, 100, 3));  // ref 1 still holds priority: O2
  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().symbol_cross_fallback_locates, 0u);
}

// The fallback. "No Q 'O'" cannot be decided while streaming, so it is decided at PREREG.md's
// prefix end (10:00:00 ET), by which time every opening cross of the day has printed: from then
// on a locate with no cross of its own is gated exactly as the market gate would gate it, and is
// counted once. This is what makes the two gates agree after 10:00 by construction, which is the
// sanity clause rule 5.1 checks.
TEST_F(OracleOpen, ALocateWithNoOpeningCrossFallsBackToTheMarketGateAfterThePrefix) {
  start(lob::Gate::kSymbolCross);
  session_open();
  deep(kOpen + kSec / 10, 1, 4);

  feed(itchb::E(1, kOpen + kSec, 2, 100, 1));  // before 10:00, no cross: still not checked
  EXPECT_EQ(c().checked_exec, 0u);
  EXPECT_EQ(c().symbol_cross_fallback_locates, 0u);

  feed(itchb::E(1, kPrefixEnd + kSec, 3, 100, 2));  // after 10:00: the market gate applies
  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(c().symbol_cross_fallback_locates, 1u);

  feed(itchb::E(1, kPrefixEnd + 2 * kSec, 4, 100, 3));  // counted per locate, not per message
  EXPECT_EQ(c().checked_exec, 2u);
  EXPECT_EQ(c().symbol_cross_fallback_locates, 1u);
}

// --- (c) the per-minute histogram ------------------------------------------------------------

TEST_F(OracleOpen, MinuteBinsHoldGatedExecutionsUnclassifiedAndE3) {
  start(lob::Gate::kMarket);
  session_open();
  deep(kOpen + kSec, 1, 4);

  feed(itchb::E(1, kOpen + 2 * kSec, 1, 100, 1));  // minute 0, the front order: clean
  EXPECT_EQ(c().by_minute_gated_exec[0], 1u);
  EXPECT_EQ(c().by_minute_o2_unclassified[0], 0u);

  const uint64_t t5 = kOpen + 5 * kMin;
  feed(itchb::E(1, t5, 3, 100, 2));  // skips ref 2: O2, nothing precedes it at this instant
  feed(itchb::E(1, t5, 4, 100, 3));  // same nanosecond, skips ref 2 again: O2, e3

  EXPECT_EQ(c().by_minute_gated_exec[5], 2u);
  EXPECT_EQ(c().by_minute_o2_unclassified[5], 1u);
  EXPECT_EQ(c().by_minute_o2_e3[5], 1u);
  EXPECT_EQ(c().by_minute_o2_unclassified[0], 0u);
  EXPECT_EQ(c().by_minute_o2_e3[0], 0u);
  EXPECT_EQ(c().by_minute_outside_gated_exec, 0u);
}

// Bin 0 starts at 09:30:00 and bin 389 ends at 16:00:00. Anything outside is counted apart
// rather than folded into an end bin, so the histogram's total can be reconciled against
// checked_exec instead of being quietly lossy.
TEST_F(OracleOpen, MinuteBinsCoverTheRegularSessionAndCountTheRestApart) {
  start(lob::Gate::kMarket);
  feed(itchb::H(1, kPre, "AAPL", 'T'));
  feed(itchb::S(kOpen - 10 * kSec, 'Q'));  // gated before 09:30, which the real day never is
  deep(kOpen - 9 * kSec, 1, 4);

  feed(itchb::E(1, kOpen - 5 * kSec, 1, 100, 1));                   // before bin 0
  feed(itchb::E(1, kOpen, 2, 100, 2));                              // first instant of bin 0
  feed(itchb::E(1, kOpen + 389 * kMin + 59 * kSec, 3, 100, 3));     // last second of bin 389
  feed(itchb::E(1, kOpen + 390 * kMin, 4, 100, 4));                 // 16:00:00: past the last bin

  EXPECT_EQ(c().checked_exec, 4u);
  EXPECT_EQ(c().by_minute_gated_exec[0], 1u);
  EXPECT_EQ(c().by_minute_gated_exec[389], 1u);
  EXPECT_EQ(c().by_minute_outside_gated_exec, 2u);
  EXPECT_EQ(c().o2, 0u);  // each execution took the front order of the level
}

// --- (d) the default gate is the registered one -----------------------------------------------

TEST_F(OracleOpen, TheDefaultGateIsTheRegisteredMarketGate) {
  EXPECT_EQ(lob::OracleOptions{}.gate, lob::Gate::kMarket);
  EXPECT_STREQ(lob::gate_name(lob::Gate::kMarket), "market");
  EXPECT_STREQ(lob::gate_name(lob::Gate::kSymbolCross), "symbol_cross");

  lob::BaseBook plain_book;
  lob::Oracle<lob::BaseBook> plain{plain_book};  // the locked test_oracle's construction
  EXPECT_EQ(plain.options().gate, lob::Gate::kMarket);
}

// ... and it behaves as the registered gate did: an execution after S 'Q' and the symbol's H 'T'
// is checked whether or not the symbol's own cross has printed.
TEST_F(OracleOpen, TheDefaultGateChecksExecutionsBeforeTheSymbolsCross) {
  start(lob::Gate::kMarket);
  session_open();
  deep(kOpen + kSec / 10, 1, 3);
  feed(itchb::E(1, kOpen + kSec, 2, 100, 1));

  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(c().symbol_cross_fallback_locates, 0u);
}
