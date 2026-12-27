#pragma once
// C-base: the textbook market-by-order book, and the baseline the hand-built layout is measured
// against (PREREG.md "Configurations"). Price levels live in std::map -- one map per symbol per
// side, bids ordered descending so begin() is always the best bid -- and the order index is
// std::unordered_map<ref, arena slot>. Each level owns an intrusive FIFO queue of order records
// in the shared arena (book_types.hpp), so time priority is exact and removing an order from
// the middle of a queue is O(1).
//
// The index is a template parameter with exactly the API lob::OpenIndex exposes
// (tests/acceptance/test_index.cpp), so C-swap (PREREG's IX: "C-base with ONLY the order index
// replaced by C-fast's") is one alias over the same code rather than a second book. Nothing
// else is shared with C-fast's level container, which is what E-P2 measures.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lob/book_types.hpp"
#include "lob/itch.hpp"

namespace lob {
namespace detail {

// std::unordered_map behind the OpenIndex API, so MapBookT can take either.
class StdOrderIndex {
 public:
  bool insert(uint64_t key, uint32_t value) { return m_.emplace(key, value).second; }
  uint32_t* find(uint64_t key) {
    auto it = m_.find(key);
    return it == m_.end() ? nullptr : &it->second;
  }
  bool erase(uint64_t key) { return m_.erase(key) != 0; }
  size_t size() const { return m_.size(); }

  // The two figures the benchmark's memory block needs (follow-up pass, m1 and m4), named exactly as
  // lob::OpenIndex names them so a book can report them without knowing which index it holds.
  // A std::unordered_map's "capacity" is its bucket count: libstdc++ keeps one forward pointer per
  // bucket plus one node per element, and the nodes are counted by size() -- one per live order --
  // so the bucket array alone is what capacity x slot_bytes measures. bucket_count() is also what
  // makes m4's "did a rehash land inside the timed hour?" answerable: it changes only on a rehash.
  size_t capacity() const { return m_.bucket_count(); }
  static constexpr size_t slot_bytes() { return sizeof(void*); }

 private:
  std::unordered_map<uint64_t, uint32_t> m_;
};

}  // namespace detail

// Index must provide: bool insert(uint64_t, uint32_t); uint32_t* find(uint64_t);
// bool erase(uint64_t); size_t size() const; and be default-constructible.
template <class Index>
class MapBookT {
 public:
  using BidLevels = std::map<uint32_t, LevelAgg, std::greater<uint32_t>>;
  using AskLevels = std::map<uint32_t, LevelAgg, std::less<uint32_t>>;

  // --- mutation ------------------------------------------------------------------------

  // 'A' / 'F'. False if the reference is already live: ITCH never reuses a live reference, so
  // this is a feed or engine fault (oracle O5 counts it) and the book is left untouched.
  bool add(uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price) {
    return add_born(locate, ref, side, shares, price, false);
  }

  // 'E' / 'C'. Displayed shares leave the book; the remainder keeps its queue position. An
  // order executed in full leaves. False if the reference is not live.
  bool execute(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  // 'X'. Same book effect as an execution -- only the oracle and the MIDAS counts care which it
  // was -- including the cancel-to-zero case, where the order leaves.
  bool cancel(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  // 'D'. False if the reference is not live (a double delete, which O5 counts).
  bool remove(uint64_t ref) {
    uint32_t* slot_p = index_.find(ref);
    if (slot_p == nullptr) return false;
    detach_and_free(*slot_p, ref);
    return true;
  }

  // 'U'. Nasdaq's replace cancels the old reference and enters a new one, so the order loses
  // time priority even when the price does not change, and the side and symbol are carried over
  // (the message does not repeat them). False if the old reference is not live.
  //
  // Follow-up pass (M5): the order the replace creates is marked "born from 'U'". That mark is one
  // store into the arena record the add half has already written four other fields to, on a path
  // every configuration shares (this body is identical in FastBook), so it cannot move one arm's
  // benchmark relative to another's -- and the post-hoc BBO run measures all the arms on this final code anyway,
  // with same-session update-only arms, so the rule in 5.3 compares like with like.
  bool replace(uint64_t old_ref, uint64_t new_ref, uint32_t shares, uint32_t price) {
    uint32_t* slot_p = index_.find(old_ref);
    if (slot_p == nullptr) return false;
    const OrderRec& o = arena_[*slot_p];
    uint16_t locate = o.locate;
    char side = o.side;
    detach_and_free(*slot_p, old_ref);
    return add_born(locate, new_ref, side, shares, price, true);
  }

  void apply(const itch::Msg& m) { apply_msg(*this, m); }

  void note_session(const itch::Msg& m) { session_.note(m); }

  // --- reads ---------------------------------------------------------------------------

  std::optional<OrderView> find(uint64_t ref) const {
    const uint32_t* slot_p = index_.find(ref);
    if (slot_p == nullptr) return std::nullopt;
    const OrderRec& o = arena_[*slot_p];
    return OrderView{o.locate, o.side, o.shares, o.price, o.born_from_replace()};
  }

  // Best displayed level on that side; count == 0 when the side is empty. Empty levels are
  // erased as soon as their last order leaves, so begin() is the touch.
  LevelView best(uint16_t locate, char side) const {
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return LevelView{};
    if (is_bid(side)) {
      if (s->bids.empty()) return LevelView{};
      const auto& top = *s->bids.begin();
      return LevelView{top.first, top.second.shares, top.second.count};
    }
    if (s->asks.empty()) return LevelView{};
    const auto& top = *s->asks.begin();
    return LevelView{top.first, top.second.shares, top.second.count};
  }

  LevelView level(uint16_t locate, char side, uint32_t price) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr) return LevelView{price, 0, 0};
    return LevelView{price, l->shares, l->count};
  }

  // The reference with the best time priority at that level: the one Nasdaq must fill first
  // (the oracle's O2 compares this against the executed reference).
  std::optional<uint64_t> front(uint16_t locate, char side, uint32_t price) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr || l->head == kNoSlot) return std::nullopt;
    return arena_[l->head].ref;
  }

  // Walks one level's queue, oldest first, calling fn(ref, shares). Off the hot path: the
  // oracle's O5 uses it for "the level cache equals the sum of its orders", which is the one
  // check that cannot be done from the aggregates alone.
  template <class Fn>
  void for_each_order(uint16_t locate, char side, uint32_t price, Fn&& fn) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr) return;
    for (uint32_t slot = l->head; slot != kNoSlot; slot = arena_[slot].next) {
      const OrderRec& o = arena_[slot];
      fn(o.ref, o.shares);
    }
  }

  // Up to n best displayed levels on that side, best first (bids descending, asks ascending).
  // Off the hot path, used only by the private replay viewer to render a ladder: nothing
  // else in the engine, oracle or benchmark enumerates more than the touch.
  std::vector<LevelView> top_levels(uint16_t locate, char side, size_t n) const {
    std::vector<LevelView> out;
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return out;
    out.reserve(n);
    if (is_bid(side)) {
      for (auto it = s->bids.begin(); it != s->bids.end() && out.size() < n; ++it) {
        out.push_back(LevelView{it->first, it->second.shares, it->second.count});
      }
    } else {
      for (auto it = s->asks.begin(); it != s->asks.end() && out.size() < n; ++it) {
        out.push_back(LevelView{it->first, it->second.shares, it->second.count});
      }
    }
    return out;
  }

  uint64_t state_hash(uint16_t locate) const {
    StateHasher h;
    const Symbol* s = symbol_ptr(locate);
    if (s != nullptr) {
      for (const auto& [price, l] : s->bids) {
        if (l.count != 0) h.level('B', price, l.shares, l.count);
      }
      for (const auto& [price, l] : s->asks) {
        if (l.count != 0) h.level('S', price, l.shares, l.count);
      }
    }
    return h.value();
  }

  size_t order_count() const { return index_.size(); }

  // Peak live orders: the arena never shrinks, so this is the engine's order memory in slots.
  size_t order_slots() const { return arena_.slots(); }

  const Session& session() const { return session_; }

  // --- memory, per arm (follow-up pass, m1 and m4) ----------------------------------------------
  // Peak RSS cannot tell the arms apart -- it is dominated by the slice held in RAM -- so
  // apps/lob_bench.cpp reports each arm's structures directly instead: the index's capacity times
  // its slot bytes, and the live level-map node count times an estimated node size. The capacity is
  // also sampled before and after the timed slice, which is how m4's "a rehash can land in the timed
  // hour" becomes a measured yes/no rather than a caveat.
  size_t index_capacity() const { return index_.capacity(); }
  static constexpr size_t index_slot_bytes() { return Index::slot_bytes(); }

  // Live std::map nodes: one per price level, over every symbol and both sides. This is C-base's
  // and C-swap's level container in nodes; the window arms report their overflow map here instead
  // (fast_book.hpp), which is the same quantity for the structure that plays the same role.
  size_t map_nodes() const {
    size_t n = 0;
    for (const Symbol& s : symbols_) n += s.bids.size() + s.asks.size();
    return n;
  }

 private:
  struct Symbol {
    BidLevels bids;
    AskLevels asks;
  };

  // ITCH's side field is 'B' or 'S'; anything else is treated as a sell rather than silently
  // dropped, so a corrupt byte cannot make shares vanish from the conservation check.
  static bool is_bid(char side) { return side == 'B'; }

  // Symbols are indexed by stock locate code (1..8849 on this day), not hashed: the locate is
  // already a dense integer handle, which is the whole point of the field. Growth is geometric
  // because locates arrive roughly in order, so growing by one would move the whole table about
  // 8,849 times during the prefix.
  Symbol& symbol(uint16_t locate) {
    if (locate >= symbols_.size()) {
      size_t want = size_t(locate) + 1;
      size_t doubled = symbols_.size() * 2;
      symbols_.resize(want > doubled ? want : doubled);
    }
    return symbols_[locate];
  }

  const Symbol* symbol_ptr(uint16_t locate) const {
    return locate < symbols_.size() ? &symbols_[locate] : nullptr;
  }

  const LevelAgg* level_ptr(uint16_t locate, char side, uint32_t price) const {
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return nullptr;
    if (is_bid(side)) {
      auto it = s->bids.find(price);
      return it == s->bids.end() ? nullptr : &it->second;
    }
    auto it = s->asks.find(price);
    return it == s->asks.end() ? nullptr : &it->second;
  }

  LevelAgg* level_ptr(uint16_t locate, char side, uint32_t price) {
    Symbol& s = symbols_[locate];
    if (is_bid(side)) {
      auto it = s.bids.find(price);
      return it == s.bids.end() ? nullptr : &it->second;
    }
    auto it = s.asks.find(price);
    return it == s.asks.end() ? nullptr : &it->second;
  }

  void erase_level(uint16_t locate, char side, uint32_t price) {
    Symbol& s = symbols_[locate];
    if (is_bid(side)) {
      s.bids.erase(price);
    } else {
      s.asks.erase(price);
    }
  }

  // The one add body. `uborn` is the only thing that differs between a plain 'A'/'F' and the add
  // half of a 'U', so the two share this and the public add() signature the acceptance tests pin
  // stays exactly as it was.
  bool add_born(uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price,
                bool uborn) {
    uint32_t slot = arena_.alloc();
    if (!index_.insert(ref, slot)) {
      arena_.release(slot);
      return false;
    }
    OrderRec& o = arena_[slot];
    o.ref = ref;
    o.shares = shares;
    o.price = price;
    o.locate = locate;
    o.side = side;
    o.set_born_from_replace(uborn);
    Symbol& s = symbol(locate);
    if (is_bid(side)) {
      arena_.attach(s.bids[price], slot);
    } else {
      arena_.attach(s.asks[price], slot);
    }
    return true;
  }

  // Takes the order out of its queue, drops the now-empty level, and frees the slot.
  void detach_and_free(uint32_t slot, uint64_t ref) {
    const OrderRec& o = arena_[slot];
    uint16_t locate = o.locate;
    char side = o.side;
    uint32_t price = o.price;
    LevelAgg* l = level_ptr(locate, side, price);
    arena_.detach(*l, slot);
    if (l->count == 0) erase_level(locate, side, price);
    index_.erase(ref);
    arena_.release(slot);
  }

  // Shared body of execute() and cancel(). A request for more than the order has left is
  // clamped to what is there: the order leaves and the aggregate stays exact. The feed should
  // never do this; O5's over-cancel counter is what reports it, not a corrupted book.
  bool reduce(uint64_t ref, uint32_t shares) {
    uint32_t* slot_p = index_.find(ref);
    if (slot_p == nullptr) return false;
    uint32_t slot = *slot_p;
    const OrderRec& o = arena_[slot];
    if (shares >= o.shares) {
      detach_and_free(slot, ref);
      return true;
    }
    LevelAgg* l = level_ptr(o.locate, o.side, o.price);
    arena_.reduce(*l, slot, shares);
    return true;
  }

  std::vector<Symbol> symbols_;
  OrderArena arena_;
  // mutable: the index concept (lob::OpenIndex, tests/acceptance/test_index.cpp) exposes only a
  // non-const find(), and the read-only accessors above do not change it.
  mutable Index index_;
  Session session_;
};

// C-base, as pre-registered: std::map price levels, std::unordered_map order index.
using BaseBook = MapBookT<detail::StdOrderIndex>;

}  // namespace lob
