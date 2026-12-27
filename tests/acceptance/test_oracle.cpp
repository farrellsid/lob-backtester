#include <gtest/gtest.h>

#include "itch_build.hpp"
#include "lob/base_book.hpp"
#include "lob/oracle.hpp"

// Oracle contract (plan §2 "Oracle checks"): on_message(m) checks m against the CURRENT book,
// then applies it. O1/O2/O3 are counted only in continuous trading: after S 'Q' (start of
// market hours) and before S 'M', for a locate whose last H state is 'T'. O5 is always on.
// A message whose ref is unknown is counted and NOT applied.
struct OracleTest : ::testing::Test {
  lob::BaseBook book;
  lob::Oracle<lob::BaseBook> o{book};
  void feed(const itchb::Bytes& x) { lob::itch::Msg m; ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m)); o.on_message(m); }
  void open() { feed(itchb::S(1, 'Q')); feed(itchb::H(1, 1, "AAPL", 'T')); }
};

TEST_F(OracleTest, ExecutionAwayFromTouchIsO1) {
  open();
  feed(itchb::A(1, 2, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, 3, 2, 'B', 100, "AAPL", 1010000));
  feed(itchb::E(1, 4, 1, 10, 1));     // ref 1 is not at the best bid
  EXPECT_EQ(o.counts().checked_exec, 1u);
  EXPECT_EQ(o.counts().o1, 1u);
  feed(itchb::E(1, 5, 2, 10, 2));     // at the touch and oldest
  EXPECT_EQ(o.counts().o1, 1u); EXPECT_EQ(o.counts().o2, 0u);
}

TEST_F(OracleTest, NewerOrderFilledFirstIsO2) {
  open();
  feed(itchb::A(1, 2, 3, 'S', 100, "AAPL", 1000100));
  feed(itchb::A(1, 3, 4, 'S', 100, "AAPL", 1000100));
  feed(itchb::C(1, 4, 4, 10, 3, 'Y', 1000100));
  EXPECT_EQ(o.counts().o1, 0u);
  EXPECT_EQ(o.counts().o2, 1u);
}

TEST_F(OracleTest, CrossedBookIsO3) {
  open();
  feed(itchb::A(1, 2, 5, 'B', 100, "AAPL", 1050000));
  feed(itchb::A(1, 3, 6, 'S', 100, "AAPL", 1040000));
  EXPECT_GE(o.counts().o3, 1u);
}

TEST_F(OracleTest, ReferentialChecksAlwaysOn) {
  feed(itchb::D(1, 1, 99));                       // before market hours: O5 still counts
  EXPECT_EQ(o.counts().o5_unknown_ref, 1u);
  feed(itchb::A(1, 2, 7, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, 3, 7, 'B', 100, "AAPL", 1000000));
  EXPECT_EQ(o.counts().o5_ref_reuse, 1u);
  EXPECT_EQ(book.level(1, 'B', 1000000).shares, 100u);   // the reused add was not applied
  feed(itchb::X(1, 4, 7, 150));
  EXPECT_EQ(o.counts().o5_over_cancel, 1u);
}

TEST_F(OracleTest, NotCountedOutsideContinuousTrading) {
  feed(itchb::A(1, 2, 1, 'B', 100, "AAPL", 1000000));
  feed(itchb::A(1, 3, 2, 'B', 100, "AAPL", 1010000));
  feed(itchb::E(1, 4, 1, 10, 1));                  // pre-market
  EXPECT_EQ(o.counts().checked_exec, 0u);
  feed(itchb::S(5, 'Q'));
  feed(itchb::E(1, 6, 1, 10, 2));                  // market open, but no H 'T' for locate 1 yet
  EXPECT_EQ(o.counts().checked_exec, 0u);
  feed(itchb::H(1, 7, "AAPL", 'T'));
  feed(itchb::E(1, 8, 1, 10, 3));
  EXPECT_EQ(o.counts().checked_exec, 1u);
  feed(itchb::H(1, 9, "AAPL", 'H'));               // halted
  feed(itchb::E(1, 10, 1, 10, 4));
  EXPECT_EQ(o.counts().checked_exec, 1u);
}
