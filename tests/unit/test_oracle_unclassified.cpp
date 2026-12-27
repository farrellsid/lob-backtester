#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/oracle.hpp"

// The full-day pass left 1,792 O2 violations outside the frozen classes e1-e4, and 947 of
// them turned out to be the FIRST message of a multi-message match event: a match message for the
// same symbol follows at the identical nanosecond, so by the feed's own clock the violation is
// inside the event that class e3 describes -- but e3's detector compares against the PREVIOUS
// match message and takes no lookahead (docs/DESIGN-DECISIONS.md, section 4), so the first message of such a
// burst can never be e3.
//
// These tests pin that shape, because it is now a published finding (results/oracle_report.md
// section 3.2) rather than an incidental property. A later session that gives e3 a one-message
// lookahead, or that reorders the detectors, has to change a test to do it -- which is the point:
// re-cutting a detector after seeing the data would be exactly the post-hoc substitution
// PREREG.md exists to stop, so it must be a deliberate act.
//
// They also pin the complement, which is what makes the readout's split honest: two violations in
// the same burst are e3 and unclassified respectively, while the same two violations spread over
// different nanoseconds are both unclassified. The difference between the 947 and the remaining
// 845 is exactly that one fact.

namespace {

constexpr uint64_t kOpen = 34200ULL * 1000000000ULL;  // 09:30:00 ET
constexpr uint32_t kPrice = 1000000;                  // $100.0000, the only level used here

struct OracleUnclassified : ::testing::Test {
  lob::BaseBook book;
  lob::Oracle<lob::BaseBook> o{book};
  std::vector<lob::Violation> seen;

  void SetUp() override {
    o.set_sink([this](const lob::Violation& v) { seen.push_back(v); });
    feed(itchb::S(kOpen, 'Q'));
    feed(itchb::H(1, kOpen, "AAPL", 'T'));
  }

  void feed(const itchb::Bytes& x) {
    lob::itch::Msg m;
    ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m));
    o.on_message(m);
  }

  // Three bids at one price, oldest first: refs 1, 2, 3. An execution of ref 2 or ref 3 is an
  // O2 violation, because ref 1 holds the time priority at that level.
  void three_deep(uint64_t t) {
    feed(itchb::A(1, t, 1, 'B', 100, "AAPL", kPrice));
    feed(itchb::A(1, t + 1, 2, 'B', 100, "AAPL", kPrice));
    feed(itchb::A(1, t + 2, 3, 'B', 100, "AAPL", kPrice));
  }

  uint64_t cls(int check, int ex) const { return o.counts().cls[check][ex]; }
};

constexpr int kO2 = 1;
constexpr int kE3 = 2, kUncl = 4;

}  // namespace

// The real pattern: two executions out of time priority, in one nanosecond. The first is
// unclassified only because nothing has yet happened for e3 to compare against.
TEST_F(OracleUnclassified, FirstMessageOfASameTimestampBurstCannotBeE3) {
  const uint64_t t = kOpen + 2000000000ULL;
  three_deep(t);
  const uint64_t burst = t + 10;
  feed(itchb::E(1, burst, 2, 100, 1));  // skips ref 1: O2, and nothing precedes it
  feed(itchb::E(1, burst, 3, 100, 2));  // skips ref 1 again, same nanosecond: O2, e3

  EXPECT_EQ(o.counts().o2, 2u);
  EXPECT_EQ(o.counts().o1, 0u);  // both executions are at the best level, so O1 is not touched
  EXPECT_EQ(cls(kO2, kUncl), 1u);
  EXPECT_EQ(cls(kO2, kE3), 1u);

  // ... and they are adjacent in the stream, which is what the full-day index samples show
  // (results/oracle.json: 10,458,208 unclassified followed by 10,458,209 and 10,458,210 as e3).
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[0].cls, lob::ExClass::kUnclassified);
  EXPECT_EQ(seen[1].cls, lob::ExClass::kE3);
  EXPECT_EQ(seen[1].index, seen[0].index + 1);
}

// The same two violations one nanosecond apart are two unexplained violations, not one and an
// e3. This is the line between the 947 and the 845 in the readout.
TEST_F(OracleUnclassified, TheSameViolationsInDifferentNanosecondsAreBothUnclassified) {
  const uint64_t t = kOpen + 2000000000ULL;
  three_deep(t);
  feed(itchb::E(1, t + 10, 2, 100, 1));
  feed(itchb::E(1, t + 11, 3, 100, 2));  // one nanosecond later: not the same match event

  EXPECT_EQ(o.counts().o2, 2u);
  EXPECT_EQ(cls(kO2, kUncl), 2u);
  EXPECT_EQ(cls(kO2, kE3), 0u);
}

// e3 is per symbol: a second symbol trading in the same nanosecond is a coincidence, not one
// match event, so it must not rescue the violation. Pinned because a global timestamp comparison
// would have inflated the explained share of the 1,792 for free.
TEST_F(OracleUnclassified, AnotherSymbolInTheSameNanosecondDoesNotMakeItE3) {
  const uint64_t t = kOpen + 2000000000ULL;
  feed(itchb::H(2, kOpen, "AMD ", 'T'));
  three_deep(t);
  feed(itchb::A(2, t + 3, 11, 'B', 100, "AMD ", kPrice));
  feed(itchb::A(2, t + 4, 12, 'B', 100, "AMD ", kPrice));

  const uint64_t burst = t + 10;
  feed(itchb::E(2, burst, 11, 100, 1));  // locate 2, clean: it IS the oldest there
  feed(itchb::E(1, burst, 2, 100, 2));   // locate 1, same nanosecond, but a different symbol

  EXPECT_EQ(o.counts().o2, 1u);
  EXPECT_EQ(cls(kO2, kE3), 0u);
  EXPECT_EQ(cls(kO2, kUncl), 1u);
}

// A 'P' (non-displayed execution) is a match-carrying message, so it opens an event for e3 the
// same way an 'E' does. The full-day trace records 'P' as the next match message for some
// violations, so this is live behaviour, not a hypothetical.
TEST_F(OracleUnclassified, AHiddenExecutionCountsAsThePreviousMatchMessageForE3) {
  const uint64_t t = kOpen + 2000000000ULL;
  three_deep(t);
  const uint64_t burst = t + 10;
  feed(itchb::P(1, burst, 99, 'B', 100, "AAPL", kPrice, 7));
  feed(itchb::E(1, burst, 2, 100, 8));  // same nanosecond as the hidden print: e3

  EXPECT_EQ(o.counts().o2, 1u);
  EXPECT_EQ(cls(kO2, kE3), 1u);
  EXPECT_EQ(cls(kO2, kUncl), 0u);
}

// The violating message's order is always present at its own level: the property section 3.1 of
// the readout leans on when it rules out an engine bug. If the book had misfiled the order, O2
// would still fire but the order would not be walkable at the price it claims to rest at.
TEST_F(OracleUnclassified, TheExecutedOrderIsStillFoundAtItsOwnLevel) {
  const uint64_t t = kOpen + 2000000000ULL;
  three_deep(t);
  lob::itch::Msg m;
  const itchb::Bytes x = itchb::E(1, t + 10, 2, 100, 1);
  ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m));

  const std::optional<lob::OrderView> ov = book.find(m.ref);
  ASSERT_TRUE(ov.has_value());
  uint32_t pos = 0, count = 0;
  book.for_each_order(1, ov->side, ov->price, [&](uint64_t ref, uint32_t) {
    ++count;
    if (ref == m.ref && pos == 0) pos = count;
  });
  EXPECT_EQ(pos, 2u);     // not the front: that is the violation
  EXPECT_EQ(count, 3u);   // but present, at a well-defined position in a level of three

  o.on_message(m);
  EXPECT_EQ(o.counts().o2, 1u);
}
