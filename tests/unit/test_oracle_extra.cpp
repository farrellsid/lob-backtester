#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/oracle.hpp"

// tests/acceptance/test_oracle.cpp pins the gate and that each check fires at all. These pin
// the part V1 had to decide: how an O1/O2/O3 violation is classified into the frozen exception
// classes e1-e4 (oracle/exceptions.md), what is deliberately NOT a class (the day's first H 'T',
// i.e. the open, which is reported post-hoc instead), how O3 episodes are counted, and the O5
// breakdown. Every detector here is a judgement call that a later session must be able to
// change deliberately rather than by accident.

namespace {

// 09:30:00 ET in nanoseconds since midnight, so that "within 1 s of" tests mean something and a
// control case can sit well outside any one-second window.
constexpr uint64_t kOpen = 34200ULL * 1000000000ULL;
constexpr uint64_t kSec = 1000000000ULL;

struct OracleExtra : ::testing::Test {
  lob::BaseBook book;
  lob::Oracle<lob::BaseBook> o{book};
  std::vector<lob::Violation> seen;

  void SetUp() override {
    o.set_sink([this](const lob::Violation& v) { seen.push_back(v); });
  }

  void feed(const itchb::Bytes& x) {
    lob::itch::Msg m;
    ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m));
    o.on_message(m);
  }

  // Market open with locate 1 trading: the gate O1/O2/O3 need.
  void open_at(uint64_t ts) {
    feed(itchb::S(ts, 'Q'));
    feed(itchb::H(1, ts, "AAPL", 'T'));
  }

  uint64_t cls(int check, int ex) const { return o.counts().cls[check][ex]; }
};

constexpr int kO1 = 0, kO2 = 1, kO3 = 2;
constexpr int kE1 = 0, kE2 = 1, kE3 = 2, kE4 = 3, kUncl = 4;

}  // namespace

// --- a well-formed stream must produce nothing ---------------------------------------------

TEST_F(OracleExtra, CleanSessionRaisesNothing) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, t + 1, 2, 'B', 100, "AAPL", 1000000));   // behind ref 1 at the same price
  feed(itchb::A(1, t + 2, 3, 'S', 100, "AAPL", 1000100));
  feed(itchb::E(1, t + 3, 1, 40, 1));                       // touch, oldest
  feed(itchb::E(1, t + 4, 1, 60, 2));                       // the rest of it
  feed(itchb::E(1, t + 5, 2, 100, 3));                      // now the oldest
  feed(itchb::X(1, t + 6, 3, 50));
  feed(itchb::U(1, t + 7, 3, 4, 50, 1000100));
  feed(itchb::D(1, t + 8, 4));
  const lob::OracleCounts& c = o.counts();
  EXPECT_EQ(c.o1, 0u);
  EXPECT_EQ(c.o2, 0u);
  EXPECT_EQ(c.o3, 0u);
  EXPECT_EQ(c.o5_unknown_ref, 0u);
  EXPECT_EQ(c.o5_ref_reuse, 0u);
  EXPECT_EQ(c.o5_over_cancel, 0u);
  EXPECT_EQ(c.checked_exec, 3u);
  EXPECT_TRUE(seen.empty());
  EXPECT_EQ(book.order_count(), 0u);
}

// --- e1: displayed at one price, ranked (and executed) at another --------------------------

TEST_F(OracleExtra, ExecutedAwayFromTouchAtADifferentPriceIsE1) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'S', 100, "AAPL", 1000200));
  feed(itchb::A(1, t + 1, 2, 'S', 100, "AAPL", 1000100));  // the touch is now 1000100
  // ref 1 is displayed at 1000200 but trades at 1000100: an O1 violation whose own message
  // says the order was ranked somewhere other than where it was displayed.
  feed(itchb::C(1, t + 2, 1, 10, 1, 'Y', 1000100));
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE1), 1u);
  EXPECT_EQ(cls(kO1, kUncl), 0u);
}

TEST_F(OracleExtra, ExecutedAwayFromTouchAtItsOwnPriceIsNotE1) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'S', 100, "AAPL", 1000200));
  feed(itchb::A(1, t + 1, 2, 'S', 100, "AAPL", 1000100));
  feed(itchb::C(1, t + 2, 1, 10, 1, 'Y', 1000200));  // trades at its displayed price
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE1), 0u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
}

// --- e3: shares a timestamp with the previous match message ---------------------------------

TEST_F(OracleExtra, SecondExecutionOfOneMatchEventIsE3) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, t + 1, 2, 'B', 100, "AAPL", 1000100));
  const uint64_t match_ts = kOpen + 3 * kSec;
  feed(itchb::E(1, match_ts, 2, 10, 7));  // at the touch: no violation, but a match message
  feed(itchb::E(1, match_ts, 1, 10, 7));  // same nanosecond, away from the touch
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE3), 1u);
}

TEST_F(OracleExtra, FirstExecutionOfABurstIsNotE3) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, t + 1, 2, 'B', 100, "AAPL", 1000100));
  feed(itchb::E(1, kOpen + 3 * kSec, 1, 10, 7));  // no earlier match message at this timestamp
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE3), 0u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
}

// --- e2: a reserve slice re-enters at the back of a level that just traded ------------------

TEST_F(OracleExtra, ViolationAtAJustReplenishedLevelIsE2AndBeatsE3) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'S', 100, "AAPL", 1000100));
  const uint64_t match_ts = kOpen + 3 * kSec;
  feed(itchb::E(1, match_ts, 1, 100, 7));  // the displayed slice trades out entirely
  // Same nanosecond, same side and price: the refill.
  feed(itchb::A(1, match_ts, 2, 'S', 60, "AAPL", 1000100));
  feed(itchb::A(1, match_ts, 3, 'S', 60, "AAPL", 1000100));
  feed(itchb::E(1, match_ts, 3, 10, 7));  // not the oldest at the touch: O2
  EXPECT_EQ(o.counts().o2, 1u);
  EXPECT_EQ(cls(kO2, kE2), 1u);   // the more specific same-timestamp signature wins
  EXPECT_EQ(cls(kO2, kE3), 0u);
}

TEST_F(OracleExtra, AnAddAtADifferentPriceIsNotAReplenishment) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'S', 100, "AAPL", 1000100));
  const uint64_t match_ts = kOpen + 3 * kSec;
  feed(itchb::E(1, match_ts, 1, 100, 7));
  feed(itchb::A(1, match_ts, 2, 'S', 60, "AAPL", 1000300));  // different level
  feed(itchb::A(1, match_ts, 3, 'S', 60, "AAPL", 1000300));
  feed(itchb::E(1, match_ts, 3, 10, 7));  // O2 at 1000300, which was never replenished
  EXPECT_EQ(o.counts().o2, 1u);
  EXPECT_EQ(cls(kO2, kE2), 0u);
  EXPECT_EQ(cls(kO2, kE3), 1u);
}

// --- e4: the first second after a halt RESUMES, and not the day's first 'T' ------------------

TEST_F(OracleExtra, FirstSecondAfterAHaltResumesIsE4) {
  open_at(kOpen);
  feed(itchb::H(1, kOpen + 10 * kSec, "AAPL", 'H'));  // halted
  const uint64_t resume = kOpen + 20 * kSec;
  feed(itchb::H(1, resume, "AAPL", 'T'));             // resumed
  feed(itchb::A(1, resume + 1, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, resume + 2, 2, 'B', 100, "AAPL", 1000100));
  feed(itchb::E(1, resume + kSec / 2, 1, 10, 1));     // inside the first second
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE4), 1u);
  feed(itchb::E(1, resume + 2 * kSec, 1, 10, 2));     // outside it
  EXPECT_EQ(o.counts().o1, 2u);
  EXPECT_EQ(cls(kO1, kE4), 1u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
  EXPECT_EQ(o.counts().post_hoc_open_second[kO1], 0u);
}

// The decision this test exists to pin: the day's FIRST H 'T' for a symbol is the open, not a
// halt resume, so it is not e4. It is reported post-hoc instead. On 2019-07-30 there are 8,869
// H messages for 8,849 symbols, so folding the open into e4 would absorb the busiest second of
// the day into a class frozen for halt resumes.
TEST_F(OracleExtra, FirstSecondOfTheDaysFirstTradingStateIsPostHocNotE4) {
  open_at(kOpen);
  feed(itchb::A(1, kOpen + 1, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, kOpen + 2, 2, 'B', 100, "AAPL", 1000100));
  feed(itchb::E(1, kOpen + 3, 1, 10, 1));
  EXPECT_EQ(o.counts().o1, 1u);
  EXPECT_EQ(cls(kO1, kE4), 0u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
  EXPECT_EQ(o.counts().post_hoc_open_second[kO1], 1u);
}

TEST_F(OracleExtra, ARepeatedTradingStateIsNotAResume) {
  open_at(kOpen);
  feed(itchb::H(1, kOpen + 10 * kSec, "AAPL", 'T'));  // same state again: no transition
  feed(itchb::A(1, kOpen + 10 * kSec + 1, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, kOpen + 10 * kSec + 2, 2, 'B', 100, "AAPL", 1000100));
  feed(itchb::E(1, kOpen + 10 * kSec + 3, 1, 10, 1));
  EXPECT_EQ(cls(kO1, kE4), 0u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
}

// --- O3: episodes, not messages --------------------------------------------------------------

TEST_F(OracleExtra, CrossedBookCountsOneEpisodeWithItsDurationAndMessages) {
  open_at(kOpen);
  const uint64_t t = kOpen + 2 * kSec;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1050000));
  feed(itchb::A(1, t + 1000, 2, 'S', 100, "AAPL", 1040000));  // crossed from here
  feed(itchb::A(1, t + 2000, 3, 'S', 100, "AAPL", 1030000));  // still crossed
  const lob::OracleCounts& c = o.counts();
  EXPECT_EQ(c.o3, 1u);
  EXPECT_EQ(c.o3_crossed, 1u);
  EXPECT_EQ(c.o3_locked, 0u);
  EXPECT_EQ(c.o3_messages_while_crossed, 2u);
  feed(itchb::D(1, t + 6000, 1));  // the bid leaves: the episode closes
  EXPECT_EQ(c.o3_crossed_ns_total, 5000u);
  EXPECT_EQ(c.o3_crossed_ns_max, 5000u);
  // A locked book is a new episode.
  feed(itchb::A(1, t + 7000, 4, 'B', 100, "AAPL", 1030000));
  EXPECT_EQ(c.o3, 2u);
  EXPECT_EQ(c.o3_locked, 1u);
  // Neither episode has a frozen-class signature: an add that crosses the book carries no
  // execution price to compare, no replenishment and no match timestamp.
  EXPECT_EQ(cls(kO3, kUncl), 2u);
}

TEST_F(OracleExtra, OneSidedBookIsNeitherCrossedNorLocked) {
  open_at(kOpen);
  feed(itchb::A(1, kOpen + kSec, 1, 'B', 100, "AAPL", 1050000));
  feed(itchb::A(1, kOpen + kSec + 1, 2, 'B', 100, "AAPL", 1060000));
  EXPECT_EQ(o.counts().o3, 0u);
  EXPECT_GT(o.counts().checked_cross, 0u);
}

// --- O5: the breakdown and what is not applied -----------------------------------------------

TEST_F(OracleExtra, UnknownReferencesAreSplitByMessageType) {
  const uint64_t t = kOpen;
  feed(itchb::E(1, t, 10, 5, 1));
  feed(itchb::C(1, t + 1, 11, 5, 2, 'Y', 1000000));
  feed(itchb::X(1, t + 2, 12, 5));
  feed(itchb::D(1, t + 3, 13));
  feed(itchb::U(1, t + 4, 14, 15, 5, 1000000));
  const lob::OracleCounts& c = o.counts();
  EXPECT_EQ(c.o5_unknown_ref, 5u);
  EXPECT_EQ(c.o5_unknown_by_type[lob::unknown_slot('E')], 1u);
  EXPECT_EQ(c.o5_unknown_by_type[lob::unknown_slot('C')], 1u);
  EXPECT_EQ(c.o5_unknown_by_type[lob::unknown_slot('X')], 1u);
  EXPECT_EQ(c.o5_unknown_by_type[lob::unknown_slot('D')], 1u);
  EXPECT_EQ(c.o5_unknown_by_type[lob::unknown_slot('U')], 1u);
  EXPECT_EQ(book.order_count(), 0u);  // nothing was applied
  // Referential violations carry no exception class: the frozen classes are for O1/O2/O3.
  for (const lob::Violation& v : seen) EXPECT_EQ(v.cls, lob::ExClass::kNotClassified);
}

TEST_F(OracleExtra, ReplaceOntoALiveReferenceIsReuseAndIsNotApplied) {
  const uint64_t t = kOpen;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, t + 1, 2, 'B', 50, "AAPL", 1000000));
  feed(itchb::U(1, t + 2, 1, 2, 70, 1000000));  // new reference 2 is already live
  EXPECT_EQ(o.counts().o5_ref_reuse, 1u);
  EXPECT_TRUE(book.find(1).has_value());        // the replace did not happen at all
  EXPECT_EQ(book.level(1, 'B', 1000000).shares, 150u);
}

TEST_F(OracleExtra, OverCancelRecordsTheExcessShares) {
  const uint64_t t = kOpen;
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::X(1, t + 1, 1, 130));
  EXPECT_EQ(o.counts().o5_over_cancel, 1u);
  EXPECT_EQ(o.counts().o5_over_cancel_shares, 30u);
  EXPECT_FALSE(book.find(1).has_value());  // clamped, but applied: Nasdaq removed that order
}

TEST_F(OracleExtra, ReferentialChecksRunOutsideContinuousTradingAndO1DoesNot) {
  const uint64_t t = kOpen;  // no S 'Q', no H 'T'
  feed(itchb::A(1, t, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, t + 1, 2, 'B', 100, "AAPL", 1000100));
  feed(itchb::E(1, t + 2, 1, 10, 1));  // away from the touch, but not in continuous trading
  feed(itchb::D(1, t + 3, 99));
  const lob::OracleCounts& c = o.counts();
  EXPECT_EQ(c.checked_exec, 0u);
  EXPECT_EQ(c.o1, 0u);
  EXPECT_EQ(c.continuous_messages, 0u);
  EXPECT_EQ(c.o5_unknown_ref, 1u);
}

// --- the sink the app samples violating indices through ---------------------------------------

TEST_F(OracleExtra, SinkReportsTheMessageIndexCheckAndClass) {
  open_at(kOpen);                                                   // messages 1, 2
  feed(itchb::A(1, kOpen + 2 * kSec, 1, 'B', 100, "AAPL", 1000000));  // 3
  feed(itchb::A(1, kOpen + 2 * kSec + 1, 2, 'B', 100, "AAPL", 1000100));  // 4
  feed(itchb::E(1, kOpen + 2 * kSec + 2, 1, 10, 1));                 // 5: O1
  ASSERT_EQ(seen.size(), 1u);
  EXPECT_EQ(seen[0].index, 5u);
  EXPECT_EQ(seen[0].check, lob::Check::kO1);
  EXPECT_EQ(seen[0].cls, lob::ExClass::kUnclassified);
  EXPECT_EQ(seen[0].type, 'E');
  EXPECT_EQ(seen[0].locate, 1u);
  EXPECT_EQ(o.counts().messages, 5u);
}
