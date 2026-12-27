#include <gtest/gtest.h>

#include "lob/window_seed.hpp"

// PREREG.md "Windows": cross beats mid beats add beats none, by precedence --
// not by which one a stream happens to report first -- and each is "first occurrence wins".

TEST(WindowSeed, DefaultIsNoneWithZeroCenter) {
  lob::WindowSeedTable t;
  EXPECT_EQ(t.at(5).source(), lob::SeedSource::kNone);
  EXPECT_EQ(t.at(5).center(), 0u);
  EXPECT_FALSE(t.at(5).seen);
}

TEST(WindowSeed, AddAloneGivesSourceAdd) {
  lob::WindowSeedTable t;
  t.note_add(7, 1234500);
  EXPECT_EQ(t.at(7).source(), lob::SeedSource::kAdd);
  EXPECT_EQ(t.at(7).center(), 1234500u);
}

TEST(WindowSeed, MidBeatsAddRegardlessOfCallOrder) {
  lob::WindowSeedTable t;
  t.note_add(3, 1000000);
  t.note_mid(3, 1000000, 1000200);
  EXPECT_EQ(t.at(3).source(), lob::SeedSource::kMid);
  EXPECT_EQ(t.at(3).center(), lob::seed_midpoint(1000000, 1000200));

  lob::WindowSeedTable t2;
  t2.note_mid(3, 1000000, 1000200);
  t2.note_add(3, 1000000);
  EXPECT_EQ(t2.at(3).source(), lob::SeedSource::kMid);
}

TEST(WindowSeed, CrossBeatsMidAndAddRegardlessOfCallOrder) {
  lob::WindowSeedTable t;
  t.note_add(9, 1000000);
  t.note_mid(9, 1000000, 1000200);
  t.note_cross(9, 999900);
  EXPECT_EQ(t.at(9).source(), lob::SeedSource::kCross);
  EXPECT_EQ(t.at(9).center(), 999900u);

  lob::WindowSeedTable t2;
  t2.note_cross(9, 999900);
  t2.note_mid(9, 1000000, 1000200);
  t2.note_add(9, 1000000);
  EXPECT_EQ(t2.at(9).source(), lob::SeedSource::kCross);
  EXPECT_EQ(t2.at(9).center(), 999900u);
}

TEST(WindowSeed, FirstOccurrenceWinsNotLatest) {
  lob::WindowSeedTable t;
  t.note_add(2, 500000);
  t.note_add(2, 600000);  // later add for the same locate: ignored
  EXPECT_EQ(t.at(2).center(), 500000u);

  t.note_mid(2, 500000, 500200);
  t.note_mid(2, 900000, 900200);  // later mid: ignored
  EXPECT_EQ(t.at(2).center(), lob::seed_midpoint(500000, 500200));

  t.note_cross(2, 450000);
  t.note_cross(2, 999999);  // later cross: ignored
  EXPECT_EQ(t.at(2).center(), 450000u);
}

TEST(WindowSeed, MidpointRoundsHalfUp) {
  EXPECT_EQ(lob::seed_midpoint(1000000, 1000200), 1000100u);  // exact
  EXPECT_EQ(lob::seed_midpoint(1000000, 1000001), 1000001u);  // odd sum rounds up
  EXPECT_EQ(lob::seed_midpoint(1000000, 1000000), 1000000u);  // equal
}

TEST(WindowSeed, SeenIsIndependentOfSource) {
  lob::WindowSeedTable t;
  t.mark_seen(4);
  EXPECT_TRUE(t.at(4).seen);
  EXPECT_EQ(t.at(4).source(), lob::SeedSource::kNone);
}

TEST(WindowSeed, GrowsSparselyWithoutLosingEarlierLocates) {
  lob::WindowSeedTable t;
  t.note_cross(1, 111);
  t.note_add(500, 222);  // sparse jump: forces geometric growth
  EXPECT_GE(t.capacity(), 501u);
  EXPECT_EQ(t.at(1).center(), 111u);
  EXPECT_EQ(t.at(500).center(), 222u);
}

TEST(WindowSeed, UntouchedLocateBelowCapacityStaysNone) {
  lob::WindowSeedTable t;
  t.note_add(500, 222);
  ASSERT_NE(t.find(250), nullptr);
  EXPECT_EQ(t.find(250)->source(), lob::SeedSource::kNone);
  EXPECT_FALSE(t.find(250)->seen);
}

// Zero-price cross regression: Nasdaq's zero-price "no cross" print must not count as a cross.
TEST(WindowSeed, ZeroPriceCrossIsIgnoredSoMidOrAddApplies) {
  lob::WindowSeedTable t;
  t.note_cross(4, 0);
  t.note_add(4, 1000000);
  t.note_mid(4, 1000000, 1000200);
  EXPECT_EQ(t.at(4).source(), lob::SeedSource::kMid);
  EXPECT_EQ(t.at(4).center(), lob::seed_midpoint(1000000, 1000200));

  lob::WindowSeedTable t2;
  t2.note_cross(4, 0);
  t2.note_add(4, 1234500);
  EXPECT_EQ(t2.at(4).source(), lob::SeedSource::kAdd);
  EXPECT_EQ(t2.at(4).center(), 1234500u);

  lob::WindowSeedTable t3;
  t3.note_cross(4, 0);
  EXPECT_EQ(t3.at(4).source(), lob::SeedSource::kNone);
}

TEST(WindowSeed, RealCrossAfterZeroPriceCrossStillWins) {
  lob::WindowSeedTable t;
  t.note_cross(6, 0);
  t.note_cross(6, 450000);
  EXPECT_EQ(t.at(6).source(), lob::SeedSource::kCross);
  EXPECT_EQ(t.at(6).center(), 450000u);
}
