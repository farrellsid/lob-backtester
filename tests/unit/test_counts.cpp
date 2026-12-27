#include <gtest/gtest.h>

#include "itch_build.hpp"
#include "lob/counts.hpp"
#include "lob/itch.hpp"

namespace {

lob::itch::Msg decode(const itchb::Bytes& body) {
  lob::itch::Msg m;
  EXPECT_TRUE(lob::itch::decode(body.data(), body.size(), m));
  return m;
}

}  // namespace

// --- is_odd_lot / clamp_exec_shares -----------------------------------------------------------

TEST(OddLot, BoundaryIsExclusiveOfZeroAndHundred) {
  EXPECT_FALSE(lob::is_odd_lot(0));
  EXPECT_TRUE(lob::is_odd_lot(1));
  EXPECT_TRUE(lob::is_odd_lot(99));
  EXPECT_FALSE(lob::is_odd_lot(100));
  EXPECT_FALSE(lob::is_odd_lot(101));
}

TEST(ClampExecShares, UnknownReferenceExecutesZero) {
  EXPECT_EQ(lob::clamp_exec_shares(200, false, 0), 0u);
}

TEST(ClampExecShares, MessageWithinOrderSizePassesThrough) {
  EXPECT_EQ(lob::clamp_exec_shares(50, true, 100), 50u);
}

TEST(ClampExecShares, OverExecuteClampsToWhatWasLeft) {
  EXPECT_EQ(lob::clamp_exec_shares(150, true, 100), 100u);
}

TEST(ClampExecShares, ExactMatchPassesThrough) {
  EXPECT_EQ(lob::clamp_exec_shares(100, true, 100), 100u);
}

// --- record_counts: Cancels (X, D, U) ----------------------------------------------------------

TEST(RecordCounts, XCountsCancelOnly) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::X(1, 100, 7, 50)), 0);
  EXPECT_EQ(t.msgs_X, 1u);
  EXPECT_EQ(t.msgs_D, 0u);
}

TEST(RecordCounts, DCountsDeleteOnly) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::D(1, 100, 7)), 0);
  EXPECT_EQ(t.msgs_D, 1u);
}

TEST(RecordCounts, UCountsReplaceAndAccumulatesNewShares) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::U(1, 100, 7, 8, 300, 1000000)), 0);
  lob::record_counts(t, decode(itchb::U(1, 200, 8, 9, 150, 1000000)), 0);
  EXPECT_EQ(t.msgs_U, 2u);
  EXPECT_EQ(t.shares_U_new, 450u);
}

// --- record_counts: OrderVol (A + F) ------------------------------------------------------------

TEST(RecordCounts, AAndFAccumulateSharesAF) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::A(1, 100, 1, 'B', 100, "AAPL", 1000000)), 0);
  lob::record_counts(t, decode(itchb::F(1, 200, 2, 'S', 250, "AAPL", 1000000, "ABCD")), 0);
  EXPECT_EQ(t.shares_AF, 350u);
  // Neither A nor F is a Cancels/Trades message.
  EXPECT_EQ(t.msgs_X, 0u);
  EXPECT_EQ(t.msgs_E, 0u);
}

// --- record_counts: E (no printable field; always lit) ------------------------------------------

TEST(RecordCounts, EAccumulatesExecShareAcrossAllTradeMappingsAndIsAlwaysLit) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::E(1, 100, 7, 40, 999)), 40);
  EXPECT_EQ(t.msgs_E, 1u);
  EXPECT_EQ(t.exec_shares_EC, 40u);
  EXPECT_EQ(t.exec_shares_ECP, 40u);
  EXPECT_EQ(t.exec_shares_ECPQ, 40u);
  EXPECT_EQ(t.oddlot_EC, 1u);
  EXPECT_EQ(t.oddlot_ECP, 1u);
  EXPECT_EQ(t.oddlot_ECPQ, 1u);
  EXPECT_EQ(t.oddlot_EC_printable, 1u);  // E has no printable flag: treated as always lit
}

TEST(RecordCounts, EUsesClampedExecSharesNotMessageShares) {
  lob::TickerCounts t;
  // Message claims 150 but the caller passes the clamped 100 (an over-execute, per O5).
  lob::record_counts(t, decode(itchb::E(1, 100, 7, 150, 999)), 100);
  EXPECT_EQ(t.exec_shares_EC, 100u);
  EXPECT_EQ(t.oddlot_EC, 0u);  // 100 is not an odd lot
}

// --- record_counts: C (printable flag on the message) -------------------------------------------

TEST(RecordCounts, CPrintableYCountsTowardCPrintableAndLitOddLot) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::C(1, 100, 7, 30, 999, 'Y', 1000000)), 30);
  EXPECT_EQ(t.msgs_C, 1u);
  EXPECT_EQ(t.msgs_C_printable, 1u);
  EXPECT_EQ(t.exec_shares_EC, 30u);
  EXPECT_EQ(t.oddlot_EC, 1u);
  EXPECT_EQ(t.oddlot_EC_printable, 1u);
}

TEST(RecordCounts, CPrintableNDoesNotCountTowardCPrintableOrLitOddLot) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::C(1, 100, 7, 30, 999, 'N', 1000000)), 30);
  EXPECT_EQ(t.msgs_C, 1u);
  EXPECT_EQ(t.msgs_C_printable, 0u);
  EXPECT_EQ(t.exec_shares_EC, 30u);   // still a trade, just not lit
  EXPECT_EQ(t.oddlot_EC, 1u);
  EXPECT_EQ(t.oddlot_EC_printable, 0u);
}

// --- record_counts: P (hidden/non-displayed trade) -----------------------------------------------

TEST(RecordCounts, PCountsHiddenAndAddsToECPButNotEC) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::P(1, 100, 7, 'B', 60, "AAPL", 1000000, 999)), 0);
  EXPECT_EQ(t.msgs_P, 1u);
  EXPECT_EQ(t.exec_shares_EC, 0u);
  EXPECT_EQ(t.exec_shares_ECP, 60u);
  EXPECT_EQ(t.exec_shares_ECPQ, 60u);
  EXPECT_EQ(t.oddlot_EC, 0u);
  EXPECT_EQ(t.oddlot_ECP, 1u);
}

// --- record_counts: Q (cross) ----------------------------------------------------------------

TEST(RecordCounts, QWithZeroSharesIsNotCounted) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::Q(1, 100, 0, "AAPL", 1000000, 999, 'O')), 0);
  EXPECT_EQ(t.msgs_Q_shares_gt0, 0u);
  EXPECT_EQ(t.exec_shares_ECPQ, 0u);
}

TEST(RecordCounts, QWithSharesCountsAndAddsOnlyToECPQ) {
  lob::TickerCounts t;
  lob::record_counts(t, decode(itchb::Q(1, 100, 45, "AAPL", 1000000, 999, 'O')), 0);
  EXPECT_EQ(t.msgs_Q_shares_gt0, 1u);
  EXPECT_EQ(t.exec_shares_ECP, 0u);
  EXPECT_EQ(t.exec_shares_ECPQ, 45u);
  EXPECT_EQ(t.oddlot_ECP, 0u);
  EXPECT_EQ(t.oddlot_ECPQ, 1u);
}

// --- StripTable ---------------------------------------------------------------------------------

TEST(StripTable, BucketsBySecondFromStart) {
  lob::StripTable s(1000000000ULL, 4000000000ULL);  // 3 one-second buckets
  ASSERT_EQ(s.size(), 3u);
  s.record(1000000000ULL, decode(itchb::D(1, 1000000000ULL, 7)), 0);       // bucket 0
  s.record(1999999999ULL, decode(itchb::D(1, 1999999999ULL, 8)), 0);      // bucket 0
  s.record(2000000000ULL, decode(itchb::D(1, 2000000000ULL, 9)), 0);      // bucket 1
  EXPECT_EQ(s.at(0).msgs_D, 2u);
  EXPECT_EQ(s.at(1).msgs_D, 1u);
  EXPECT_EQ(s.at(2).msgs_D, 0u);
}

TEST(StripTable, OutOfRangeMessagesAreDropped) {
  lob::StripTable s(1000000000ULL, 2000000000ULL);  // 1 bucket
  s.record(999999999ULL, decode(itchb::D(1, 999999999ULL, 1)), 0);   // before start
  s.record(2000000000ULL, decode(itchb::D(1, 2000000000ULL, 2)), 0); // at/after end
  EXPECT_EQ(s.at(0).msgs_D, 0u);
}

TEST(StripTable, ExecutedVolumeSumsEAndCClampedPlusP) {
  lob::StripTable s(0, 1000000000ULL);
  s.record(0, decode(itchb::E(1, 0, 1, 40, 1)), 40);
  s.record(0, decode(itchb::C(1, 0, 2, 20, 2, 'Y', 1000000)), 20);
  s.record(0, decode(itchb::P(1, 0, 3, 'B', 10, "AAPL", 1000000, 3)), 0);
  EXPECT_EQ(s.at(0).msgs_E, 1u);
  EXPECT_EQ(s.at(0).msgs_C, 1u);
  EXPECT_EQ(s.at(0).msgs_P, 1u);
  EXPECT_EQ(s.at(0).exec_shares_ECP, 70u);
}

TEST(StripTable, EmptyRangeHasNoBuckets) {
  lob::StripTable s(5000000000ULL, 5000000000ULL);
  EXPECT_EQ(s.size(), 0u);
}
