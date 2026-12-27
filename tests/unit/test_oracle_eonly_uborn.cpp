#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/oracle.hpp"
#include "lob/swap_book.hpp"

// Follow-up pass (findings M2 and M5). Two post-hoc measurements, both additive: no registered
// count moves, and the default construction of every book and of the oracle is unchanged.
//
// M2. The e1 detector is a property of the MESSAGE TYPE: only a 'C' carries an execution price,
// so "displayed at one price but ranked at another" can only ever be seen on a 'C', and 110,163
// of the day's 115,371 O2 violations are e1 for that reason alone. The registered O2 rate is
// therefore not a rate of "the engine's queue disagreed with us" -- it mixes in a class the test
// is not defined for. So O2 is additionally counted on 'E' alone, with its own denominator
// (o2_e_checked: gated 'E' executions that reached the O2 test, i.e. at the best level) and its
// own class split. e1 CANNOT fire on an 'E': that is the point, and this file pins it.
//
// M5. OrderRec has a spare byte, so the provenance test first rejected on a
// "500 MB" cost is free: bit 0 of OrderRec::pad_ means "this order was born from a 'U' replace".
// Every book sets it on the add half of replace() -- one store into a cache line the add path has
// already pulled in -- and a plain add clears it, so a reused arena slot never inherits it. The
// bit is NEVER hashed: state_hash covers the displayed book (price, shares, count per level) and
// nothing about where an order came from, so O6 and every registered hash are untouched.
//
// The oracle then compares the U-born share among executed orders in unclassified O2 violations
// against its base rate over all checked executions (rule 5.2), and
// reports the U-born share of the SKIPPED front orders beside it -- the skipped order is the one
// whose ranking the violation is about.

namespace {

constexpr uint64_t kSec = 1000000000ULL;
constexpr uint64_t kMin = 60ULL * kSec;
constexpr uint64_t kPre = 14400ULL * kSec;   // 04:00:00 ET: where the day's H messages live
constexpr uint64_t kOpen = 34200ULL * kSec;  // 09:30:00 ET
constexpr uint32_t kPrice = 1000000;         // the level every order below rests at
constexpr uint32_t kBetter = 1000100;        // one cent better, for the away-from-touch case

constexpr int kO1 = 0, kO2 = 1;
constexpr int kE1 = 0, kE3 = 2, kUncl = 4;

struct OracleEOnly : ::testing::Test {
  lob::BaseBook book;
  std::unique_ptr<lob::Oracle<lob::BaseBook>> o;

  void SetUp() override { o = std::make_unique<lob::Oracle<lob::BaseBook>>(book); }

  void feed(const itchb::Bytes& x) {
    lob::itch::Msg m;
    ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m));
    o->on_message(m);
  }

  // The real shape of the day: the symbol's trading state is set hours before S 'Q'.
  void session_open() {
    feed(itchb::H(1, kPre, "AAPL", 'T'));
    feed(itchb::S(kOpen, 'Q'));
  }

  // n bids at kPrice, oldest first, references first_ref .. first_ref + n - 1.
  void deep(uint64_t t, uint64_t first_ref, int n) {
    for (int i = 0; i < n; ++i) {
      feed(itchb::A(1, t + uint64_t(i), first_ref + uint64_t(i), 'B', 100, "AAPL", kPrice));
    }
  }

  const lob::OracleCounts& c() const { return o->counts(); }
  uint64_t cls(int check, int ex) const { return o->counts().cls[check][ex]; }
};

}  // namespace

// --- (a) M2: what the 'E'-only denominator counts -------------------------------------------

TEST_F(OracleEOnly, AGatedEAtTheTouchIsInTheEOnlyDenominator) {
  session_open();
  deep(kOpen + kSec, 1, 1);
  feed(itchb::E(1, kOpen + 2 * kSec, 1, 100, 1));

  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2_e_checked, 1u);
  EXPECT_EQ(c().o2, 0u);
  for (int ei = 0; ei < lob::kExClasses; ++ei) EXPECT_EQ(c().o2_e_violations[ei], 0u);
}

// A 'C' is a checked execution and can be an O2 violation, but it is not what the 'E'-only rate
// is about: the whole point of M2 is that the registered rate mixes the two.
TEST_F(OracleEOnly, AGatedCAtTheTouchIsNotInTheEOnlyDenominator) {
  session_open();
  deep(kOpen + kSec, 1, 1);
  feed(itchb::C(1, kOpen + 2 * kSec, 1, 100, 1, 'Y', kPrice));

  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2_e_checked, 0u);
}

TEST_F(OracleEOnly, AnUngatedEIsInNeitherCount) {
  feed(itchb::H(1, kPre, "AAPL", 'T'));  // no S 'Q': the market gate is shut
  deep(kOpen + kSec, 1, 1);
  feed(itchb::E(1, kOpen + 2 * kSec, 1, 100, 1));

  EXPECT_EQ(c().checked_exec, 0u);
  EXPECT_EQ(c().o2_e_checked, 0u);
}

// o2_e_checked is the O2 denominator, not the execution denominator: an execution away from the
// touch is already an O1 violation and never reaches the O2 test (the locked test_oracle pins
// that an away-from-touch execution leaves o2 at 0).
TEST_F(OracleEOnly, AnEAwayFromTheTouchIsAnO1AndNotInTheEOnlyDenominator) {
  session_open();
  deep(kOpen + kSec, 1, 1);
  feed(itchb::A(1, kOpen + 2 * kSec, 9, 'B', 100, "AAPL", kBetter));
  feed(itchb::E(1, kOpen + 3 * kSec, 1, 100, 1));  // executes the worse-priced bid

  EXPECT_EQ(c().o1, 1u);
  EXPECT_EQ(c().o2, 0u);
  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().o2_e_checked, 0u);
  EXPECT_EQ(cls(kO1, kUncl), 1u);
}

// --- (b) M2: the class split, and e1's impossibility on an 'E' -------------------------------

TEST_F(OracleEOnly, AnEThatSkipsTheFrontIsAnUnclassifiedEOnlyViolation) {
  session_open();
  deep(kOpen + kSec, 1, 3);
  feed(itchb::E(1, kOpen + 2 * kSec, 2, 100, 1));  // skips ref 1

  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(c().o2_e_checked, 1u);
  EXPECT_EQ(c().o2_e_violations[kUncl], 1u);
  EXPECT_EQ(c().o2_e_violations[kE1], 0u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
}

// e1's detector is "a 'C' whose execution price differs from the resting order's display price".
// It fires here, and it contributes NOTHING to the 'E'-only counters -- which is the measurement
// M2 asks for: the registered O2 count is dominated by a class that cannot apply to an 'E'.
TEST_F(OracleEOnly, ACAwayFromItsDisplayPriceIsE1AndNeverEntersTheEOnlyCounts) {
  session_open();
  deep(kOpen + kSec, 1, 3);
  feed(itchb::C(1, kOpen + 2 * kSec, 2, 100, 1, 'Y', kBetter));  // skips ref 1, price differs

  EXPECT_EQ(c().o2, 1u);
  EXPECT_EQ(cls(kO2, kE1), 1u);
  EXPECT_EQ(c().o2_e_checked, 0u);
  for (int ei = 0; ei < lob::kExClasses; ++ei) EXPECT_EQ(c().o2_e_violations[ei], 0u);
}

TEST_F(OracleEOnly, AnEInsideASameNanosecondMatchEventIsAnE3EOnlyViolation) {
  session_open();
  deep(kOpen + kSec, 1, 4);
  const uint64_t t5 = kOpen + 5 * kMin;
  feed(itchb::E(1, t5, 3, 100, 1));  // skips ref 1; nothing precedes it at this instant
  feed(itchb::E(1, t5, 4, 100, 2));  // same nanosecond, skips ref 1 again: e3

  EXPECT_EQ(c().o2, 2u);
  EXPECT_EQ(c().o2_e_checked, 2u);
  EXPECT_EQ(c().o2_e_violations[kUncl], 1u);
  EXPECT_EQ(c().o2_e_violations[kE3], 1u);
  EXPECT_EQ(c().o2_e_violations[kE1], 0u);
}

// --- (c) M5: the U-born bit, in every configuration ------------------------------------------

namespace {

// The bit lives in OrderRec, which is shared by every configuration (book_types.hpp), and is set
// by each book's own replace(). Running the same three assertions over all three books is what
// makes "in BaseBook, FastBook and SwapBook alike" a test rather than a claim.
template <class Book>
void replace_sets_the_bit(Book& b) {
  ASSERT_TRUE(b.add(1, 1, 'B', 100, kPrice));
  ASSERT_TRUE(b.find(1).has_value());
  EXPECT_FALSE(b.find(1)->uborn);

  ASSERT_TRUE(b.replace(1, 2, 200, kPrice));
  EXPECT_FALSE(b.find(1).has_value());
  ASSERT_TRUE(b.find(2).has_value());
  EXPECT_TRUE(b.find(2)->uborn);
}

// The arena reuses a freed slot for the next add (OrderArena::alloc pops the free list), so a
// plain add lands on the very slot the U-born order left behind. The bit must not be inherited.
template <class Book>
void a_plain_add_clears_the_bit(Book& b) {
  ASSERT_TRUE(b.add(1, 1, 'B', 100, kPrice));
  ASSERT_TRUE(b.replace(1, 2, 100, kPrice));
  EXPECT_TRUE(b.find(2)->uborn);
  ASSERT_TRUE(b.remove(2));
  ASSERT_TRUE(b.add(1, 3, 'B', 100, kPrice));

  ASSERT_TRUE(b.find(3).has_value());
  EXPECT_FALSE(b.find(3)->uborn);
  // One slot ever allocated: the add above really did reuse the released one, so the clear is
  // being exercised rather than a fresh zeroed record being handed out.
  EXPECT_EQ(b.order_slots(), 1u);
}

// Two books reaching the same displayed level, one through a replace and one through plain adds.
// state_hash covers price, shares and count per level, and nothing about provenance, so the two
// must be byte-identical -- O6 and every registered state hash are untouched by the new bit.
template <class Book>
void the_bit_is_never_hashed() {
  Book plain;
  ASSERT_TRUE(plain.add(1, 1, 'B', 100, kPrice));
  ASSERT_TRUE(plain.add(1, 2, 'B', 200, kPrice));

  Book replaced;
  ASSERT_TRUE(replaced.add(1, 1, 'B', 100, kPrice));
  ASSERT_TRUE(replaced.add(1, 9, 'B', 50, kPrice));
  ASSERT_TRUE(replaced.replace(9, 2, 200, kPrice));

  EXPECT_FALSE(plain.find(2)->uborn);
  EXPECT_TRUE(replaced.find(2)->uborn);
  EXPECT_EQ(plain.state_hash(1), replaced.state_hash(1));
}

}  // namespace

TEST(UBornBit, OrderRecStaysHalfACacheLine) {
  EXPECT_EQ(sizeof(lob::OrderRec), 32u);
}

TEST(UBornBit, BaseBookReplaceSetsTheBit) {
  lob::BaseBook b;
  replace_sets_the_bit(b);
}

TEST(UBornBit, FastBookReplaceSetsTheBit) {
  lob::FastBook b;
  b.seed_window(1, kPrice);
  replace_sets_the_bit(b);
}

TEST(UBornBit, FastBookReplaceSetsTheBitInTheOverflowMapToo) {
  lob::FastBook b;  // never seeded: every price goes to the overflow map
  replace_sets_the_bit(b);
}

TEST(UBornBit, SwapBookReplaceSetsTheBit) {
  lob::SwapBook b;
  replace_sets_the_bit(b);
}

TEST(UBornBit, BaseBookPlainAddClearsTheBit) {
  lob::BaseBook b;
  a_plain_add_clears_the_bit(b);
}

TEST(UBornBit, FastBookPlainAddClearsTheBit) {
  lob::FastBook b;
  b.seed_window(1, kPrice);
  a_plain_add_clears_the_bit(b);
}

TEST(UBornBit, SwapBookPlainAddClearsTheBit) {
  lob::SwapBook b;
  a_plain_add_clears_the_bit(b);
}

TEST(UBornBit, BaseBookStateHashIgnoresTheBit) { the_bit_is_never_hashed<lob::BaseBook>(); }
TEST(UBornBit, SwapBookStateHashIgnoresTheBit) { the_bit_is_never_hashed<lob::SwapBook>(); }
TEST(UBornBit, FastBookStateHashIgnoresTheBit) { the_bit_is_never_hashed<lob::FastBook>(); }

// All three configurations must also agree with each other on the hash of that state, which is
// what O6 asserts on the real day: the bit cannot shift one layout's bytes and not another's.
TEST(UBornBit, EveryConfigurationHashesTheSameStateAfterAReplace) {
  lob::BaseBook base;
  lob::FastBook fast;
  fast.seed_window(1, kPrice);
  lob::SwapBook swap;

  const auto run = [](auto& b) {
    b.add(1, 1, 'B', 100, kPrice);
    b.add(1, 9, 'B', 50, kPrice);
    b.replace(9, 2, 200, kPrice);
  };
  run(base);
  run(fast);
  run(swap);

  EXPECT_EQ(base.state_hash(1), fast.state_hash(1));
  EXPECT_EQ(base.state_hash(1), swap.state_hash(1));
  EXPECT_TRUE(base.find(2)->uborn);
  EXPECT_TRUE(fast.find(2)->uborn);
  EXPECT_TRUE(swap.find(2)->uborn);
}

// --- (d) M5: the oracle's U-born counters ------------------------------------------------------

// The base rate B: U-born executed orders over ALL checked executions. The denominator is
// checked_exec itself, so the two are reported as a share of one another.
TEST_F(OracleEOnly, UBornExecutedOrdersAreCountedAgainstAllCheckedExecutions) {
  session_open();
  feed(itchb::A(1, kOpen + kSec, 1, 'B', 100, "AAPL", kPrice));
  feed(itchb::A(1, kOpen + 2 * kSec, 9, 'B', 50, "AAPL", kPrice));
  feed(itchb::U(1, kOpen + 3 * kSec, 9, 2, 200, kPrice));  // ref 2 is born from the replace

  feed(itchb::E(1, kOpen + 4 * kSec, 1, 100, 1));  // the plain front order: clean, not U-born
  EXPECT_EQ(c().checked_exec, 1u);
  EXPECT_EQ(c().uborn_checked_exec, 0u);

  feed(itchb::E(1, kOpen + 5 * kSec, 2, 200, 2));  // now the front order, and U-born
  EXPECT_EQ(c().checked_exec, 2u);
  EXPECT_EQ(c().uborn_checked_exec, 1u);
  EXPECT_EQ(c().o2, 0u);
}

// V's numerator: the executed order in an unclassified O2 violation was itself U-born.
TEST_F(OracleEOnly, UBornExecutedOrdersInUnclassifiedViolationsAreCounted) {
  session_open();
  feed(itchb::A(1, kOpen + kSec, 1, 'B', 100, "AAPL", kPrice));       // plain, holds priority
  feed(itchb::A(1, kOpen + 2 * kSec, 9, 'B', 50, "AAPL", kPrice));
  feed(itchb::U(1, kOpen + 3 * kSec, 9, 2, 200, kPrice));             // U-born, behind ref 1
  feed(itchb::E(1, kOpen + 4 * kSec, 2, 200, 1));                     // skips ref 1

  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().uborn_unclassified_exec, 1u);
  EXPECT_EQ(c().uborn_checked_exec, 1u);
  // The skipped front order was a plain add, so it is in the denominator and not the numerator.
  EXPECT_EQ(c().uborn_skipped_front_denom, 1u);
  EXPECT_EQ(c().uborn_skipped_front, 0u);
}

// The other half of the same question, and the one the tail-position test could not answer
// (finding M5): was the SKIPPED order the one that had been replaced?
TEST_F(OracleEOnly, AUBornSkippedFrontOrderIsCounted) {
  session_open();
  feed(itchb::A(1, kOpen + kSec, 9, 'B', 50, "AAPL", kPrice));
  feed(itchb::U(1, kOpen + 2 * kSec, 9, 1, 100, kPrice));             // ref 1: U-born, at the front
  feed(itchb::A(1, kOpen + 3 * kSec, 2, 'B', 200, "AAPL", kPrice));   // plain, behind it
  feed(itchb::E(1, kOpen + 4 * kSec, 2, 200, 1));                     // skips the U-born front

  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(c().uborn_skipped_front, 1u);
  EXPECT_EQ(c().uborn_skipped_front_denom, 1u);
  EXPECT_EQ(c().uborn_unclassified_exec, 0u);  // the executed order was a plain add
  EXPECT_EQ(c().uborn_checked_exec, 0u);
}

// The U-born counters are taken for UNCLASSIFIED O2 only: a violation a frozen class explains is
// not part of the residue rule 5.2 is about, so folding it in would dilute V with e3.
TEST_F(OracleEOnly, AClassifiedViolationDoesNotEnterTheUnclassifiedUBornCounts) {
  session_open();
  feed(itchb::A(1, kOpen + kSec, 1, 'B', 100, "AAPL", kPrice));
  feed(itchb::A(1, kOpen + 2 * kSec, 8, 'B', 50, "AAPL", kPrice));
  feed(itchb::U(1, kOpen + 3 * kSec, 8, 2, 200, kPrice));  // U-born
  feed(itchb::A(1, kOpen + 4 * kSec, 9, 'B', 50, "AAPL", kPrice));
  feed(itchb::U(1, kOpen + 5 * kSec, 9, 3, 300, kPrice));  // U-born

  const uint64_t t = kOpen + 6 * kSec;
  feed(itchb::E(1, t, 2, 200, 1));  // skips ref 1: unclassified
  feed(itchb::E(1, t, 3, 300, 2));  // same nanosecond: e3

  EXPECT_EQ(c().o2, 2u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(cls(kO2, kE3), 1u);
  EXPECT_EQ(c().uborn_checked_exec, 2u);        // both executed orders were U-born
  EXPECT_EQ(c().uborn_unclassified_exec, 1u);   // only the unclassified one counts
  EXPECT_EQ(c().uborn_skipped_front_denom, 1u);
}

// Every new counter is zero on a run that checks nothing, so a vacuous pass cannot be read as a
// clean one (the same reason the coverage block exists).
TEST_F(OracleEOnly, TheNewCountersStartAtZero) {
  EXPECT_EQ(c().o2_e_checked, 0u);
  EXPECT_EQ(c().uborn_checked_exec, 0u);
  EXPECT_EQ(c().uborn_unclassified_exec, 0u);
  EXPECT_EQ(c().uborn_skipped_front, 0u);
  EXPECT_EQ(c().uborn_skipped_front_denom, 0u);
  for (int ei = 0; ei < lob::kExClasses; ++ei) EXPECT_EQ(c().o2_e_violations[ei], 0u);
}
