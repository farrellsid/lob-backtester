#include <gtest/gtest.h>

#include <random>
#include <unordered_map>

#include "lob/open_index.hpp"

struct Ident { uint64_t operator()(uint64_t k) const { return k; } };

TEST(OpenIndex, BasicInsertFindErase) {
  lob::OpenIndex<int> ix(16);
  EXPECT_TRUE(ix.insert(5, 50));
  EXPECT_FALSE(ix.insert(5, 51));
  ASSERT_NE(ix.find(5), nullptr); EXPECT_EQ(*ix.find(5), 50);
  EXPECT_EQ(ix.find(6), nullptr);
  EXPECT_TRUE(ix.erase(5)); EXPECT_FALSE(ix.erase(5)); EXPECT_EQ(ix.size(), 0u);
}

TEST(OpenIndex, BackwardShiftKeepsClusterReachable) {
  lob::OpenIndex<int, Ident> ix(8);  // identity hash: 0, 8, 16 all home to slot 0
  ASSERT_TRUE(ix.insert(0, 1)); ASSERT_TRUE(ix.insert(8, 2)); ASSERT_TRUE(ix.insert(16, 3));
  EXPECT_EQ(ix.capacity(), 8u);
  ASSERT_TRUE(ix.erase(0));
  ASSERT_NE(ix.find(8), nullptr); EXPECT_EQ(*ix.find(8), 2);
  ASSERT_NE(ix.find(16), nullptr); EXPECT_EQ(*ix.find(16), 3);
}

TEST(OpenIndex, WrapAroundCluster) {
  lob::OpenIndex<int, Ident> ix(8);  // 7 and 15 home to slot 7; 15 wraps to slot 0
  ASSERT_TRUE(ix.insert(7, 1)); ASSERT_TRUE(ix.insert(15, 2)); ASSERT_TRUE(ix.insert(0, 3));
  ASSERT_TRUE(ix.erase(7));
  ASSERT_NE(ix.find(15), nullptr); EXPECT_EQ(*ix.find(15), 2);
  ASSERT_NE(ix.find(0), nullptr); EXPECT_EQ(*ix.find(0), 3);
}

TEST(OpenIndex, GrowsAtHalfLoad) {
  lob::OpenIndex<int> ix(8);
  for (int i = 0; i < 5; ++i) ix.insert(uint64_t(i) * 1000003, i);
  EXPECT_GE(ix.capacity(), 16u);
  for (int i = 0; i < 5; ++i) { ASSERT_NE(ix.find(uint64_t(i) * 1000003), nullptr); }
}

TEST(OpenIndex, RandomOpsMatchUnorderedMap) {
  lob::OpenIndex<uint64_t> ix(64);
  std::unordered_map<uint64_t, uint64_t> ref;
  std::mt19937_64 rng(42);
  for (int step = 0; step < 300000; ++step) {
    uint64_t k = rng() % 5000;
    switch (rng() % 3) {
      case 0: EXPECT_EQ(ix.insert(k, step), ref.emplace(k, step).second); break;
      case 1: EXPECT_EQ(ix.erase(k), ref.erase(k) > 0); break;
      default: {
        auto* v = ix.find(k); auto it = ref.find(k);
        ASSERT_EQ(v != nullptr, it != ref.end());
        if (v) { EXPECT_EQ(*v, it->second); }
      }
    }
  }
  EXPECT_EQ(ix.size(), ref.size());
}
