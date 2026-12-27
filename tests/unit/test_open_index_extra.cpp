// Unit tests for lob::OpenIndex. tests/acceptance/test_index.cpp pins the contract
// (insert/find/erase, backward-shift reachability, wrap-around, growth past load 1/2, 300k random
// operations against std::unordered_map). These cover what it does not: the cases where the
// backward-shift loop has to decide NOT to move an entry, growth preserving a wrapped cluster,
// the zero key, and the invariant that the table is never more than half full.
#include <gtest/gtest.h>

#include <set>
#include <unordered_map>
#include <vector>

#include "lob/open_index.hpp"

namespace {

// Identity hash: lets a test place keys in exactly the slots it wants.
struct Ident {
  uint64_t operator()(uint64_t k) const { return k; }
};

}  // namespace

TEST(OpenIndexExtra, DefaultConstructibleForCSwapAlias) {
  // swap_book.hpp is `MapBookT<OpenIndex<uint32_t>>`, which default-constructs its index.
  lob::OpenIndex<uint32_t> ix;
  EXPECT_EQ(ix.size(), 0u);
  EXPECT_GE(ix.capacity(), 2u);
  EXPECT_TRUE(ix.insert(12345678901234ULL, 7u));
  ASSERT_NE(ix.find(12345678901234ULL), nullptr);
  EXPECT_EQ(*ix.find(12345678901234ULL), 7u);
}

TEST(OpenIndexExtra, CapacityIsPowerOfTwoAndAtLeastTheRequest) {
  EXPECT_EQ(lob::OpenIndex<int>(16).capacity(), 16u);
  EXPECT_EQ(lob::OpenIndex<int>(8).capacity(), 8u);
  EXPECT_EQ(lob::OpenIndex<int>(9).capacity(), 16u);
  EXPECT_EQ(lob::OpenIndex<int>(1).capacity(), 2u);
  EXPECT_EQ(lob::OpenIndex<int>(0).capacity(), 2u);
}

TEST(OpenIndexExtra, KeyZeroIsAStoredKeyNotAnEmptyMarker) {
  // The slot carries a `used` flag rather than reserving a key value, because an ITCH order
  // reference of 0 is legal and a reserved-key table would silently lose it.
  lob::OpenIndex<int> ix(16);
  EXPECT_TRUE(ix.insert(0, 42));
  ASSERT_NE(ix.find(0), nullptr);
  EXPECT_EQ(*ix.find(0), 42);
  EXPECT_EQ(ix.size(), 1u);
  EXPECT_TRUE(ix.erase(0));
  EXPECT_EQ(ix.find(0), nullptr);
}

TEST(OpenIndexExtra, BackwardShiftLeavesAnEntryThatIsAlreadyHome) {
  // Cluster 0,1,2 where the entry at slot 1 homes to slot 1: erasing slot 0 must NOT pull it
  // back, or it would sit before its own home slot and become unreachable. Slot 2 (home 0) may
  // then move into slot 0, and the walk must keep going past the entry it could not move.
  lob::OpenIndex<int, Ident> ix(8);
  ASSERT_TRUE(ix.insert(0, 10));   // slot 0
  ASSERT_TRUE(ix.insert(1, 11));   // slot 1, home 1
  ASSERT_TRUE(ix.insert(8, 12));   // home 0, probes to slot 2
  ASSERT_TRUE(ix.erase(0));
  ASSERT_NE(ix.find(1), nullptr);
  EXPECT_EQ(*ix.find(1), 11);
  ASSERT_NE(ix.find(8), nullptr);
  EXPECT_EQ(*ix.find(8), 12);
  EXPECT_EQ(ix.size(), 2u);
}

TEST(OpenIndexExtra, EraseFromTheMiddleOfALongCluster) {
  // 120M of this day's messages are deletes, so an erase from the middle of a cluster is the
  // dominant operation: every remaining key must stay findable.
  lob::OpenIndex<int, Ident> ix(32);  // keys 0,32,64,... all home to slot 0
  std::vector<uint64_t> keys;
  for (int i = 0; i < 8; ++i) keys.push_back(uint64_t(i) * 32);
  for (size_t i = 0; i < keys.size(); ++i) ASSERT_TRUE(ix.insert(keys[i], int(i)));
  EXPECT_EQ(ix.capacity(), 32u);  // 8 of 32 is below the half-load growth point
  ASSERT_TRUE(ix.erase(keys[3]));
  ASSERT_TRUE(ix.erase(keys[0]));
  ASSERT_TRUE(ix.erase(keys[6]));
  for (size_t i = 0; i < keys.size(); ++i) {
    const bool gone = (i == 0 || i == 3 || i == 6);
    const int* v = ix.find(keys[i]);
    ASSERT_EQ(v == nullptr, gone) << "key index " << i;
    if (v != nullptr) {
      EXPECT_EQ(*v, int(i));
    }
  }
  EXPECT_EQ(ix.size(), 5u);
}

TEST(OpenIndexExtra, GrowthRehashesAWrappedCluster) {
  // A cluster that wraps past the end of the array must survive a doubling: the rehash re-probes
  // from each key's new home, so nothing depends on the old slot order.
  lob::OpenIndex<int, Ident> ix(8);
  ASSERT_TRUE(ix.insert(7, 1));
  ASSERT_TRUE(ix.insert(15, 2));
  ASSERT_TRUE(ix.insert(23, 3));
  ASSERT_TRUE(ix.insert(31, 4));
  EXPECT_EQ(ix.capacity(), 8u);
  ASSERT_TRUE(ix.insert(39, 5));  // fifth of eight slots -> grows
  EXPECT_EQ(ix.capacity(), 16u);
  const uint64_t keys[5] = {7, 15, 23, 31, 39};
  for (int i = 0; i < 5; ++i) {
    ASSERT_NE(ix.find(keys[i]), nullptr) << keys[i];
    EXPECT_EQ(*ix.find(keys[i]), i + 1);
  }
  EXPECT_EQ(ix.size(), 5u);
}

TEST(OpenIndexExtra, NeverMoreThanHalfFull) {
  lob::OpenIndex<uint64_t> ix(8);
  for (uint64_t k = 1; k <= 5000; ++k) {
    ASSERT_TRUE(ix.insert(k, k));
    ASSERT_LE(ix.size() * 2, ix.capacity()) << "load above 1/2 after inserting " << k;
  }
}

TEST(OpenIndexExtra, ErasedCapacityDoesNotShrinkSoSlotsAreReused) {
  // The table is sized by PEAK live orders, like the order arena: a day that opens 124M orders
  // but never holds more than a few million live must not keep growing.
  lob::OpenIndex<uint64_t> ix(8);
  for (uint64_t round = 0; round < 50; ++round) {
    for (uint64_t k = 0; k < 100; ++k) ASSERT_TRUE(ix.insert(round * 1000 + k, k));
    for (uint64_t k = 0; k < 100; ++k) ASSERT_TRUE(ix.erase(round * 1000 + k));
    EXPECT_EQ(ix.size(), 0u);
  }
  EXPECT_LE(ix.capacity(), 512u);
}

TEST(OpenIndexExtra, IdentityHashAgreesWithUnorderedMapUnderChurn) {
  // The acceptance test runs the same comparison with the default Mix64 hash; an identity hash is
  // the adversarial case for linear probing (every key in one arithmetic progression collides),
  // so the backward-shift invariant is exercised far harder here.
  lob::OpenIndex<uint64_t, Ident> ix(64);
  std::unordered_map<uint64_t, uint64_t> ref;
  uint64_t state = 12345;
  auto next = [&state]() {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return state >> 33;
  };
  for (int step = 0; step < 100000; ++step) {
    const uint64_t k = (next() % 500) * 64;  // all home to slot 0 at any capacity up to 64
    switch (next() % 3) {
      case 0:
        EXPECT_EQ(ix.insert(k, uint64_t(step)), ref.emplace(k, uint64_t(step)).second);
        break;
      case 1:
        EXPECT_EQ(ix.erase(k), ref.erase(k) > 0);
        break;
      default: {
        const uint64_t* v = ix.find(k);
        const auto it = ref.find(k);
        ASSERT_EQ(v != nullptr, it != ref.end());
        if (v != nullptr) {
          EXPECT_EQ(*v, it->second);
        }
      }
    }
  }
  EXPECT_EQ(ix.size(), ref.size());
}
