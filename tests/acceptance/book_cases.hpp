#pragma once
// Typed test body shared by every book configuration. Prices are ITCH price4
// (1000000 = $100.00). All three configurations must behave identically on these cases.
#include <gtest/gtest.h>

#include <cstdint>
#include <random>

#include "itch_build.hpp"
#include "lob/itch.hpp"

inline uint64_t fnv_levels(std::initializer_list<std::tuple<char, uint32_t, uint64_t, uint32_t>> lv) {
  // Spec of state_hash: FNV-1a 64 over, for each non-empty level (bids by descending price,
  // then asks by ascending price): side byte, price (4 bytes LE), shares (8 bytes LE), count (4 bytes LE).
  uint64_t h = 14695981039346656037ULL;
  auto mix = [&](uint8_t b) { h ^= b; h *= 1099511628211ULL; };
  for (auto& [s, p, sh, c] : lv) {
    mix(uint8_t(s));
    for (int i = 0; i < 4; ++i) mix(uint8_t(p >> (8 * i)));
    for (int i = 0; i < 8; ++i) mix(uint8_t(sh >> (8 * i)));
    for (int i = 0; i < 4; ++i) mix(uint8_t(c >> (8 * i)));
  }
  return h;
}

template <class B>
class BookCases : public ::testing::Test {};
TYPED_TEST_SUITE_P(BookCases);

TYPED_TEST_P(BookCases, AddBuildsLevelsAndBest) {
  TypeParam b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 50, 1000000);
  b.add(1, 12, 'B', 70, 999900);
  b.add(1, 20, 'S', 30, 1000100);
  auto bb = b.best(1, 'B'); EXPECT_EQ(bb.price, 1000000u); EXPECT_EQ(bb.shares, 150u); EXPECT_EQ(bb.count, 2u);
  auto ba = b.best(1, 'S'); EXPECT_EQ(ba.price, 1000100u); EXPECT_EQ(ba.shares, 30u);
  EXPECT_EQ(b.level(1, 'B', 999900).shares, 70u);
  EXPECT_EQ(b.level(1, 'B', 999800).count, 0u);
  EXPECT_EQ(b.best(2, 'B').count, 0u);  // other symbol untouched
  EXPECT_EQ(b.order_count(), 4u);
  EXPECT_EQ(*b.front(1, 'B', 1000000), 10u);
}

TYPED_TEST_P(BookCases, ExecuteCancelDeleteAndPriority) {
  TypeParam b;
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 50, 1000000);
  EXPECT_TRUE(b.execute(10, 40));
  EXPECT_EQ(b.find(10)->shares, 60u);
  EXPECT_EQ(b.best(1, 'B').shares, 110u);
  EXPECT_TRUE(b.cancel(10, 60));           // cancels to zero -> order leaves the book
  EXPECT_FALSE(b.find(10).has_value());
  EXPECT_EQ(*b.front(1, 'B', 1000000), 11u);
  EXPECT_TRUE(b.remove(11));
  EXPECT_EQ(b.best(1, 'B').count, 0u);
  EXPECT_FALSE(b.remove(11));
  EXPECT_FALSE(b.execute(99, 1));
  EXPECT_EQ(b.order_count(), 0u);
}

TYPED_TEST_P(BookCases, ReplaceLosesPriorityKeepsSide) {
  TypeParam b;
  b.add(1, 10, 'S', 100, 1000500);
  b.add(1, 11, 'S', 100, 1000500);
  EXPECT_TRUE(b.replace(10, 12, 80, 1000500));  // same price, new ref goes to the back
  EXPECT_EQ(*b.front(1, 'S', 1000500), 11u);
  auto o = b.find(12); ASSERT_TRUE(o.has_value());
  EXPECT_EQ(o->side, 'S'); EXPECT_EQ(o->shares, 80u); EXPECT_EQ(o->locate, 1);
  EXPECT_FALSE(b.find(10).has_value());
  EXPECT_TRUE(b.replace(12, 13, 80, 1000400));
  EXPECT_EQ(b.best(1, 'S').price, 1000400u);
  EXPECT_FALSE(b.replace(10, 14, 1, 1));
}

TYPED_TEST_P(BookCases, ApplyDispatchesItchMessages) {
  TypeParam b;
  lob::itch::Msg m;
  auto feed = [&](const itchb::Bytes& x) { ASSERT_TRUE(lob::itch::decode(x.data(), x.size(), m)); b.apply(m); };
  feed(itchb::A(3, 1, 1, 'B', 100, "AAPL", 2080000));
  feed(itchb::F(3, 2, 2, 'B', 200, "AAPL", 2080000, "GSCO"));
  feed(itchb::E(3, 3, 1, 100, 7));
  feed(itchb::C(3, 4, 2, 50, 8, 'Y', 2080000));
  feed(itchb::X(3, 5, 2, 50));
  feed(itchb::U(3, 6, 2, 5, 300, 2079900));
  feed(itchb::P(3, 7, 0, 'B', 10, "AAPL", 2080100, 9));   // hidden trade: no book change
  EXPECT_EQ(b.best(3, 'B').price, 2079900u);
  EXPECT_EQ(b.best(3, 'B').shares, 300u);
  feed(itchb::D(3, 8, 5));
  EXPECT_EQ(b.order_count(), 0u);
}

TYPED_TEST_P(BookCases, StateHashFollowsSpec) {
  TypeParam b;
  EXPECT_EQ(b.state_hash(1), fnv_levels({}));
  b.add(1, 10, 'B', 100, 1000000);
  b.add(1, 11, 'B', 50, 999900);
  b.add(1, 12, 'B', 25, 1000000);
  b.add(1, 20, 'S', 30, 1000200);
  b.add(2, 30, 'S', 99, 5);  // other locate must not affect locate 1
  EXPECT_EQ(b.state_hash(1), fnv_levels({{'B', 1000000, 125, 2}, {'B', 999900, 50, 1}, {'S', 1000200, 30, 1}}));
}

TYPED_TEST_P(BookCases, RandomSequenceAgreesWithItself) {
  // Determinism and conservation: total displayed shares equals the sum over live orders.
  TypeParam b;
  std::mt19937_64 rng(7);
  std::vector<uint64_t> live;
  uint64_t next = 1;
  for (int i = 0; i < 20000; ++i) {
    int op = int(rng() % 4);
    if (live.empty() || op == 0) {
      uint32_t px = 1000000 + uint32_t(rng() % 20) * 100;
      char side = (rng() & 1) ? 'B' : 'S';
      b.add(1, next, side, uint32_t(1 + rng() % 500), px); live.push_back(next++);
    } else {
      size_t k = size_t(rng() % live.size()); uint64_t r = live[k];
      bool gone = false;
      if (op == 1) { b.remove(r); gone = true; }
      else if (op == 2) { uint32_t s = b.find(r)->shares; uint32_t c = uint32_t(1 + rng() % 600); b.cancel(r, c); gone = c >= s; }
      else { b.replace(r, next, uint32_t(1 + rng() % 500), 1000000 + uint32_t(rng() % 20) * 100); live.push_back(next++); gone = true; }
      if (gone) { live[k] = live.back(); live.pop_back(); }
    }
  }
  uint64_t sum = 0;
  for (auto r : live) sum += b.find(r)->shares;
  uint64_t lv = 0;
  for (uint32_t px = 1000000; px < 1002000; px += 100) lv += b.level(1, 'B', px).shares + b.level(1, 'S', px).shares;
  EXPECT_EQ(sum, lv);
  EXPECT_EQ(b.order_count(), live.size());
}

REGISTER_TYPED_TEST_SUITE_P(BookCases, AddBuildsLevelsAndBest, ExecuteCancelDeleteAndPriority,
                            ReplaceLosesPriorityKeepsSide, ApplyDispatchesItchMessages,
                            StateHashFollowsSpec, RandomSequenceAgreesWithItself);
