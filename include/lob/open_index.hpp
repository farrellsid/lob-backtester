#pragma once
// B2/IX: the hand-written order index. PREREG.md "Configurations" defines C-fast's index as
// "open addressing, linear probing, backward-shift deletion", and C-swap (IX) as C-base with
// ONLY this class swapped in for std::unordered_map. It is therefore the single component whose
// cost PREREG's E-P2 attributes the bulk of the C-base -> C-fast gap to, so it is kept as plain
// as the technique allows: one flat array of slots, no buckets, no nodes, no tombstones.
//
// WHY BACKWARD-SHIFT AND NOT TOMBSTONES. 119,999,061 of this day's 282M messages are deletes, so
// erase is the dominant operation. Tombstones would leave the table's probe sequences as long as
// the total number of orders ever inserted rather than the number live, and would need periodic
// rehash-to-compact; backward-shift deletion restores the "no gap inside a cluster" invariant on
// every erase, so a probe sequence is only ever as long as the live cluster it walks and a find
// can stop at the first empty slot. The cost is the shift loop, which walks the rest of the
// erased key's cluster -- bounded, at load <= 1/2, by a short expected run.
//
// INVARIANT: after every insert the table is at most half full, so there is always at least one
// empty slot and every probe loop terminates at one. That is also the load factor the acceptance
// test pins ("grows past load 1/2", tests/acceptance/test_index.cpp::GrowsAtHalfLoad).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

// Default hash: the SplitMix64 finalizer. ITCH order references are near-sequential integers
// (1 .. ~124M across the day), which an identity hash would map to near-consecutive slots -- good
// locality, but it makes the live set's position in the table depend on the reference numbering,
// so one long-lived order can sit in the middle of a cluster the whole day. The finalizer costs
// two multiplies and three shifts and removes that dependence. Identity is left as a template
// parameter (the acceptance test uses one) so the trade can be measured rather than argued.
struct Mix64 {
  uint64_t operator()(uint64_t k) const {
    k ^= k >> 30;
    k *= 0xBF58476D1CE4E5B9ULL;
    k ^= k >> 27;
    k *= 0x94D049BB133111EBULL;
    k ^= k >> 31;
    return k;
  }
};

// Open-addressing map from a 64-bit key to V. Capacity is always a power of two, so the home
// slot is a mask rather than a modulo.
template <class V, class H = Mix64>
class OpenIndex {
 public:
  // The default capacity exists so C-swap can be a plain alias
  // (`MapBookT<OpenIndex<uint32_t>>`, see swap_book.hpp) rather than a book that has to be
  // constructed with a size. 64 slots is one page's worth and doubles away quickly.
  explicit OpenIndex(size_t capacity = 64) : slots_(round_up_pow2(capacity < 2 ? 2 : capacity)) {}

  // False (and no change) if the key is already present, matching
  // std::unordered_map::emplace().second, which the acceptance test compares against directly.
  bool insert(uint64_t key, V value) {
    const size_t mask = slots_.size() - 1;
    size_t i = hash_(key) & mask;
    while (slots_[i].used != 0) {
      if (slots_[i].key == key) return false;
      i = (i + 1) & mask;
    }
    slots_[i].key = key;
    slots_[i].value = value;
    slots_[i].used = 1;
    ++size_;
    // Grown AFTER the insert, so the "at most half full" invariant holds on entry to every
    // probe loop and no loop can run off the end of a full table.
    if (size_ * 2 > slots_.size()) grow();
    return true;
  }

  // Pointer to the stored value, or nullptr. Stable until the next insert that grows the table
  // or any erase that shifts the key's cluster -- the same contract the book relies on, which is
  // why the book stores an arena slot index here and never a pointer into the arena.
  V* find(uint64_t key) {
    const size_t mask = slots_.size() - 1;
    size_t i = hash_(key) & mask;
    while (slots_[i].used != 0) {
      if (slots_[i].key == key) return &slots_[i].value;
      i = (i + 1) & mask;
    }
    return nullptr;
  }

  const V* find(uint64_t key) const {
    const size_t mask = slots_.size() - 1;
    size_t i = hash_(key) & mask;
    while (slots_[i].used != 0) {
      if (slots_[i].key == key) return &slots_[i].value;
      i = (i + 1) & mask;
    }
    return nullptr;
  }

  bool erase(uint64_t key) {
    const size_t mask = slots_.size() - 1;
    size_t i = hash_(key) & mask;
    while (slots_[i].used != 0) {
      if (slots_[i].key == key) {
        backward_shift(i);
        --size_;
        return true;
      }
      i = (i + 1) & mask;
    }
    return false;
  }

  size_t size() const { return size_; }
  size_t capacity() const { return slots_.size(); }

  // Bytes per capacity unit, for the benchmark's memory block (follow-up pass, m1: peak RSS cannot tell
  // the arms apart, so each arm reports capacity x slot bytes instead). Here a capacity unit is one
  // array slot and the figure is exact; std::unordered_map's unit is a bucket, so its slot_bytes()
  // is one pointer and its per-order nodes are counted separately (base_book.hpp).
  static constexpr size_t slot_bytes() { return sizeof(Slot); }

 private:
  struct Slot {
    uint64_t key = 0;
    V value{};
    uint8_t used = 0;  // a flag, not a reserved key value: key 0 is a legal reference
  };

  static size_t round_up_pow2(size_t n) {
    size_t c = 1;
    while (c < n) c <<= 1;
    return c;
  }

  // Robin-Hood-free backward-shift deletion (Knuth 6.4 algorithm R). Having emptied slot i, walk
  // forward through the cluster: an entry at j may be moved back into i only when its HOME slot
  // does not lie cyclically in (i, j], because moving it otherwise would put it before its own
  // home and make it unreachable. The walk stops at the first empty slot, which is what keeps
  // the "no gap inside a cluster" invariant that lets find() stop early.
  void backward_shift(size_t i) {
    const size_t mask = slots_.size() - 1;
    slots_[i].used = 0;
    size_t j = i;
    for (;;) {
      j = (j + 1) & mask;
      if (slots_[j].used == 0) break;
      const size_t k = hash_(slots_[j].key) & mask;
      const bool blocked = (i <= j) ? (i < k && k <= j) : (i < k || k <= j);
      if (blocked) continue;
      slots_[i] = slots_[j];
      slots_[j].used = 0;
      i = j;
    }
  }

  // Doubling rehash. No tombstones exist, so this is a straight re-probe of the live entries
  // into a fresh array; nothing has to be compacted first.
  void grow() {
    std::vector<Slot> old;
    old.swap(slots_);
    slots_.assign(old.size() * 2, Slot{});
    const size_t mask = slots_.size() - 1;
    for (const Slot& s : old) {
      if (s.used == 0) continue;
      size_t i = hash_(s.key) & mask;
      while (slots_[i].used != 0) i = (i + 1) & mask;
      slots_[i] = s;
    }
  }

  std::vector<Slot> slots_;
  size_t size_ = 0;
  H hash_;
};

}  // namespace lob
