#pragma once
// C-fast (plan item B2): the hand-built layout the std::map/std::unordered_map baseline is
// measured against. Two differences from C-base (base_book.hpp) and nothing else, because those
// two differences ARE what PREREG.md's E-P2 splits:
//   1. price levels live in a flat array over a capped window around a seeded centre price, with
//      a std::map only for what falls outside it;
//   2. the order index is lob::OpenIndex instead of std::unordered_map.
// Everything else -- the order arena, the intrusive FIFO queue per level, the state-hash byte
// layout, the A/F/E/C/X/D/U dispatch, session and halt tracking -- is the shared code in
// book_types.hpp, so a difference in the measurement cannot come from anywhere else. (C-swap,
// swap_book.hpp, is difference 2 alone.)
//
// THE WINDOW (PREREG.md "Windows (no hindsight)", and the rule restated in
// tests/acceptance/test_book_fast.cpp). seed_window(locate, centre) covers centre +/- 10 %,
// capped at 4,096 ticks per side, where a tick is 100 price4 units (one cent) when the centre is
// at or above 10000 ($1.00) and 1 otherwise. The centre comes from the untimed prefix only
// (lob_split's window_seeds.csv), so no price the engine has not yet seen enters the layout.
// A price goes to the overflow map when the locate was never seeded, when the price is outside
// the window, OR when it is inside but not on the window's tick grid -- sub-penny prices do occur
// on this feed (a 'C' execution price, retail price improvement), and they have no array slot.
//
// BEST PRICE WITHOUT SCANNING THE WINDOW. A flat array has no begin(), so the touch has to be
// found some other way. Each side carries a two-level occupancy bitmap: one bit per window slot
// (`occ`), and one bit per `occ` word (`sum`). A level becoming non-empty sets two bits; becoming
// empty clears one and, if its word went to zero, a second. best() then descends sum -> occ with
// count-leading-zeros: at the 4,096-tick cap a side spans 8,193 slots = 129 occ words = 3 sum
// words, so the touch costs at most 4 word loads instead of the 129 a flat scan would cost, and
// nothing is scanned on an add, cancel or delete at all. best_queries()/best_scan_words() report
// what it actually cost, so the claim is measured rather than asserted (and best() is off the
// replay path entirely: apply_msg only ever calls add/execute/cancel/remove/replace).
//
// MEMORY is the price paid: a seeded side is allocated whole. window_slots()/window_bytes()
// report it per PREREG.md's "Overflow rate and memory are reported per configuration".
//
// THE ORDER INDEX IS A TEMPLATE PARAMETER (follow-up pass, finding M4), exactly as it is in
// MapBookT. E-P2 splits the C-base -> C-fast gap between two changes, but the registered work built only three
// of the four cells of that 2x2 -- C-base (map levels, std index), C-swap (map levels, open index)
// and C-fast (window levels, open index) -- so the level share was a residual rather than a
// measurement. `lob::WinStdBook` (winstd_book.hpp) is the fourth: window levels with C-base's
// std::unordered_map index. It is an INSTANTIATION of this same class template, not a second class,
// so "only the index differs" is true at compile time instead of being a claim about two
// hand-maintained copies of 500 lines, and any accidental divergence between copies cannot end up
// inside the measured gap. tests/unit/test_winstd_parity.cpp pins both halves of that.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "lob/book_types.hpp"
#include "lob/itch.hpp"
#include "lob/open_index.hpp"

namespace lob {

// Index must provide: bool insert(uint64_t, uint32_t); uint32_t* find(uint64_t);
// bool erase(uint64_t); size_t size() const; and be default-constructible -- the same concept
// MapBookT takes, so the two books can be crossed with the same two indexes (the E-P2 2x2).
template <class Index>
class FastBookT {
 public:
  // Window rule constants, from PREREG.md "Windows" / test_book_fast.cpp's comment.
  static constexpr uint32_t kMaxTicksPerSide = 4096;
  static constexpr uint32_t kOneDollar = 10000;  // price4 for $1.00
  static constexpr uint32_t kPennyTick = 100;    // price4 for one cent
  static constexpr uint32_t kNoIdx = 0xFFFFFFFFu;

  using BidOverflow = std::map<uint32_t, LevelAgg, std::greater<uint32_t>>;
  using AskOverflow = std::map<uint32_t, LevelAgg, std::less<uint32_t>>;

  // --- window seeding ------------------------------------------------------------------

  // Allocates the symbol's flat window around `center`. Called once per symbol before the
  // replay, from the seeds lob_split computed over the untimed prefix.
  //
  // A centre of 0 means "this locate has no seed" (window_seeds.csv leaves the column blank for
  // source=none), and is a no-op rather than a degenerate one-slot window at price 0. A second
  // call for a locate that is already seeded is also a no-op: re-centring would have to move
  // every level already in the array, and nothing in the plan asks for it (window recentring is
  // plan item E6, explicitly out of LEAN-40).
  void seed_window(uint16_t locate, uint32_t center) {
    if (center == 0) return;
    Symbol& s = symbol(locate);
    if (s.seeded) return;
    const uint32_t tick = center >= kOneDollar ? kPennyTick : 1u;
    // Snap the centre to the tick grid (the tick-grid fix). A midpoint seed can sit on
    // a half cent; with reach a whole number of ticks, an off-grid centre shifted every slot off
    // the price grid, so no whole-cent price could ever land in the array. Round half up.
    center = uint32_t((uint64_t(center) + tick / 2) / tick * tick);
    uint64_t ticks = (uint64_t(center) / 10) / tick;  // 10 % of the centre, in ticks
    if (ticks > kMaxTicksPerSide) ticks = kMaxTicksPerSide;
    const uint32_t reach = uint32_t(ticks) * tick;
    s.tick = tick;
    // Clamped at both ends of the price4 range so no arithmetic wraps: a centre near 0 cannot
    // reach below it, and one near 0xFFFFFFFF (the "market price" sentinel some feeds use) cannot
    // reach above it. The span stays bounded either way, because reach is capped at 4,096 ticks.
    s.lo = reach >= center ? 0u : center - reach;
    const uint64_t hi = uint64_t(center) + reach;
    s.hi = hi > 0xFFFFFFFFULL ? 0xFFFFFFFFu : uint32_t(hi);
    const size_t span = size_t((s.hi - s.lo) / tick) + 1;
    alloc_side(s.bid_w, span);
    alloc_side(s.ask_w, span);
    s.seeded = true;
    ++seeded_symbols_;
    window_slots_ += 2 * span;
    window_bytes_ += 2 * (span * sizeof(LevelAgg) + (s.bid_w.occ.size() + s.bid_w.sum.size()) *
                                                        sizeof(uint64_t));
  }

  // --- mutation ------------------------------------------------------------------------
  // Identical semantics to MapBookT (base_book.hpp); the typed cases in
  // tests/acceptance/book_cases.hpp are what pins "identical" for all three configurations.

  bool add(uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price) {
    return add_born(locate, ref, side, shares, price, false);
  }

  bool execute(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }
  bool cancel(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  bool remove(uint64_t ref) {
    uint32_t* slot_p = index_.find(ref);
    if (slot_p == nullptr) return false;
    detach_and_free(*slot_p, ref);
    return true;
  }

  // Follow-up pass (M5): same one store as MapBookT::replace, in the same place on the same shared
  // code path -- see the comment there for why it cannot bias the arm comparison.
  bool replace(uint64_t old_ref, uint64_t new_ref, uint32_t shares, uint32_t price) {
    uint32_t* slot_p = index_.find(old_ref);
    if (slot_p == nullptr) return false;
    const OrderRec& o = arena_[*slot_p];
    const uint16_t locate = o.locate;
    const char side = o.side;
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

  // The touch: the better of the window's extreme occupied slot and the overflow map's first
  // entry. Empty window levels have their bit cleared and empty overflow levels are erased, so
  // neither source can hand back a level with count == 0.
  LevelView best(uint16_t locate, char side) const {
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return LevelView{};
    ++best_queries_;
    uint64_t words = 0;
    if (is_bid(side)) {
      const uint32_t i = window_top(s->bid_w, words);
      note_scan(words);
      const auto it = s->bid_of.begin();
      const bool has_of = it != s->bid_of.end();
      if (i != kNoIdx) {
        const uint32_t wp = price_of(*s, i);
        if (!has_of || wp > it->first) {
          const LevelAgg& l = s->bid_w.levels[i];
          return LevelView{wp, l.shares, l.count};
        }
      }
      if (has_of) return LevelView{it->first, it->second.shares, it->second.count};
      return LevelView{};
    }
    const uint32_t i = window_bottom(s->ask_w, words);
    note_scan(words);
    const auto it = s->ask_of.begin();
    const bool has_of = it != s->ask_of.end();
    if (i != kNoIdx) {
      const uint32_t wp = price_of(*s, i);
      if (!has_of || wp < it->first) {
        const LevelAgg& l = s->ask_w.levels[i];
        return LevelView{wp, l.shares, l.count};
      }
    }
    if (has_of) return LevelView{it->first, it->second.shares, it->second.count};
    return LevelView{};
  }

  LevelView level(uint16_t locate, char side, uint32_t price) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr || l->count == 0) return LevelView{price, 0, 0};
    return LevelView{price, l->shares, l->count};
  }

  std::optional<uint64_t> front(uint16_t locate, char side, uint32_t price) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr || l->head == kNoSlot) return std::nullopt;
    return arena_[l->head].ref;
  }

  template <class Fn>
  void for_each_order(uint16_t locate, char side, uint32_t price, Fn&& fn) const {
    const LevelAgg* l = level_ptr(locate, side, price);
    if (l == nullptr) return;
    for (uint32_t slot = l->head; slot != kNoSlot; slot = arena_[slot].next) {
      const OrderRec& o = arena_[slot];
      fn(o.ref, o.shares);
    }
  }

  // O6 depends on this hashing the same bytes in the same order as every other configuration:
  // bids by descending price, then asks by ascending price. The window and the overflow map are
  // two separately-ordered sources of levels for one side, and an off-grid overflow price can sit
  // BETWEEN two window prices, so they are merged rather than concatenated.
  uint64_t state_hash(uint16_t locate) const {
    StateHasher h;
    const Symbol* s = symbol_ptr(locate);
    if (s != nullptr) {
      hash_side<true>(h, *s, 'B', s->bid_w, s->bid_of);
      hash_side<false>(h, *s, 'S', s->ask_w, s->ask_of);
    }
    return h.value();
  }

  size_t order_count() const { return index_.size(); }
  size_t order_slots() const { return arena_.slots(); }
  const Session& session() const { return session_; }

  // --- instrumentation -------------------------------------------------------------------
  // A level operation is one touch of a level aggregate: add, execute, cancel and delete are 1
  // each, a replace is 2 (the cancel half and the add half). It is an overflow operation when
  // the price has no window slot, so overflow_ops() is a subset of level_ops(). This is the
  // numerator and denominator of PREREG.md's E-P4 ("window overflow is < 1 % of level
  // operations for the thick names"); the locked test fixes the counting rule.
  uint64_t level_ops() const { return level_ops_; }
  uint64_t overflow_ops() const { return overflow_ops_; }

  // The same two counters for ONE symbol. PREREG.md's E-P4 is a per-name prediction ("window
  // overflow is < 1 % of level operations for the thick names, top 15 by order messages in the day
  // profile"), and a day-wide ratio cannot answer it: a thick name inside its window and a long
  // tail of sparse names outside theirs produce the same total. The two fields are members of
  // Symbol, which window_index() already reads on every level operation, so they cost two
  // increments into a cache line the hot path has already pulled in (the benchmark harness measured
  // the effect). `seeded` is returned alongside so a caller can tell "0 % overflow" from "this
  // symbol never had a window".
  struct SymbolOps {
    uint64_t level_ops = 0;
    uint64_t overflow_ops = 0;
    bool seeded = false;
  };

  SymbolOps symbol_ops(uint16_t locate) const {
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return SymbolOps{};
    return SymbolOps{s->level_ops, s->overflow_ops, s->seeded};
  }

  // One past the highest locate the symbol table currently covers (the table grows geometrically,
  // so this can exceed the highest locate actually seen; untouched entries report all zeroes).
  size_t symbol_capacity() const { return symbols_.size(); }

  // The sub-slice of overflow_ops() that overflowed only because the locate has no window at all.
  // The locked counting rule puts those in overflow_ops (test_book_fast.cpp: "locate 2 never
  // seeded -> overflow"), which is right -- they do cost a map operation -- but E-P4 asks whether
  // the WINDOW is wide enough for the thick names, and a symbol with no window answers a different
  // question. Reporting both lets the readout give the overflow rate over seeded symbols alone
  // without redefining the counter the test pins.
  uint64_t unseeded_ops() const { return unseeded_ops_; }

  // What the two-level bitmap actually cost: 64-bit words examined per best() call. A flat scan
  // of a capped side would be 129 words; this reports the real figure instead of claiming one.
  uint64_t best_queries() const { return best_queries_; }
  // Of those, the ones that actually descended a window: a best() on an unseeded locate reads
  // nothing but the overflow map's begin(), so including it would dilute the per-descent cost.
  uint64_t best_window_queries() const { return best_window_queries_; }
  uint64_t best_scan_words() const { return best_scan_words_; }
  uint64_t best_scan_words_max() const { return best_scan_words_max_; }

  // Memory, per PREREG.md's "Overflow rate and memory are reported per configuration".
  size_t seeded_symbols() const { return seeded_symbols_; }
  size_t window_slots() const { return window_slots_; }
  size_t window_bytes() const { return window_bytes_; }
  size_t overflow_levels() const {
    size_t n = 0;
    for (const Symbol& s : symbols_) n += s.bid_of.size() + s.ask_of.size();
    return n;
  }

  // --- memory, per arm (follow-up pass, m1 and m4) ----------------------------------------------
  // The same three accessors MapBookT exposes, so apps/lob_bench.cpp reports every arm's memory
  // through one code path. The window arms' std::map nodes are their OVERFLOW levels: the window
  // itself is the flat array window_bytes() already reports, and a level inside it costs no node.
  size_t index_capacity() const { return index_.capacity(); }
  static constexpr size_t index_slot_bytes() { return Index::slot_bytes(); }
  size_t map_nodes() const { return overflow_levels(); }

 private:
  // Bit i of occ is set exactly when levels[i].count != 0; bit w of sum is set exactly when
  // occ[w] != 0. Two levels are enough: 8,193 slots (the 4,096-tick cap) is 129 occ words, which
  // is 3 sum words.
  struct SideWindow {
    std::vector<LevelAgg> levels;
    std::vector<uint64_t> occ;
    std::vector<uint64_t> sum;
  };

  struct Symbol {
    SideWindow bid_w;
    SideWindow ask_w;
    BidOverflow bid_of;
    AskOverflow ask_of;
    uint64_t level_ops = 0;     // this symbol's share of level_ops() (E-P4 is per name)
    uint64_t overflow_ops = 0;  // this symbol's share of overflow_ops()
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t tick = 1;
    bool seeded = false;
  };

  static bool is_bid(char side) { return side == 'B'; }

  void note_overflow(Symbol& s) {
    ++overflow_ops_;
    ++s.overflow_ops;
    if (!s.seeded) ++unseeded_ops_;
  }

  static void alloc_side(SideWindow& w, size_t span) {
    w.levels.assign(span, LevelAgg{});
    w.occ.assign((span + 63) / 64, 0);
    w.sum.assign((w.occ.size() + 63) / 64, 0);
  }

  // Same geometric growth as MapBookT: the locate is already a dense handle, and locates arrive
  // roughly in order through the prefix.
  Symbol& symbol(uint16_t locate) {
    if (locate >= symbols_.size()) {
      const size_t want = size_t(locate) + 1;
      const size_t doubled = symbols_.size() * 2;
      symbols_.resize(want > doubled ? want : doubled);
    }
    return symbols_[locate];
  }

  const Symbol* symbol_ptr(uint16_t locate) const {
    return locate < symbols_.size() ? &symbols_[locate] : nullptr;
  }

  static uint32_t price_of(const Symbol& s, uint32_t idx) { return s.lo + idx * s.tick; }

  // True, with the array index, when the price has a window slot. The tick is 1 or 100 and the
  // divisor is a compile-time constant on the taken branch, so the common case is a
  // multiply-shift rather than a hardware divide on the hot path.
  static bool window_index(const Symbol& s, uint32_t price, uint32_t& idx) {
    if (!s.seeded || price < s.lo || price > s.hi) return false;
    const uint32_t off = price - s.lo;
    if (s.tick == kPennyTick) {
      if (off % kPennyTick != 0) return false;  // sub-penny: no slot on the grid
      idx = off / kPennyTick;
    } else {
      idx = off;
    }
    return true;
  }

  static void set_bit(SideWindow& w, uint32_t i) {
    const uint32_t word = i >> 6;
    w.occ[word] |= (uint64_t(1) << (i & 63));
    w.sum[word >> 6] |= (uint64_t(1) << (word & 63));
  }

  static void clear_bit(SideWindow& w, uint32_t i) {
    const uint32_t word = i >> 6;
    uint64_t& ow = w.occ[word];
    ow &= ~(uint64_t(1) << (i & 63));
    if (ow == 0) w.sum[word >> 6] &= ~(uint64_t(1) << (word & 63));
  }

  // Highest occupied slot (the best bid), by descending the summary. `words` counts the 64-bit
  // words examined, which is what best_scan_words() publishes.
  static uint32_t window_top(const SideWindow& w, uint64_t& words) {
    for (size_t sw = w.sum.size(); sw-- > 0;) {
      ++words;
      if (w.sum[sw] == 0) continue;
      const size_t word = sw * 64 + size_t(63 - __builtin_clzll(w.sum[sw]));
      ++words;
      return uint32_t(word * 64 + size_t(63 - __builtin_clzll(w.occ[word])));
    }
    return kNoIdx;
  }

  // Lowest occupied slot (the best ask).
  static uint32_t window_bottom(const SideWindow& w, uint64_t& words) {
    for (size_t sw = 0; sw < w.sum.size(); ++sw) {
      ++words;
      if (w.sum[sw] == 0) continue;
      const size_t word = sw * 64 + size_t(__builtin_ctzll(w.sum[sw]));
      ++words;
      return uint32_t(word * 64 + size_t(__builtin_ctzll(w.occ[word])));
    }
    return kNoIdx;
  }

  void note_scan(uint64_t words) const {
    if (words == 0) return;  // no window on this side: nothing was descended
    ++best_window_queries_;
    best_scan_words_ += words;
    if (words > best_scan_words_max_) best_scan_words_max_ = words;
  }

  // Full-side iteration for state_hash only (off the hot path): plain occ-word scans, no summary.
  static uint32_t window_first(const SideWindow& w) {
    for (size_t i = 0; i < w.occ.size(); ++i) {
      if (w.occ[i] != 0) return uint32_t(i * 64 + size_t(__builtin_ctzll(w.occ[i])));
    }
    return kNoIdx;
  }

  static uint32_t window_last(const SideWindow& w) {
    for (size_t i = w.occ.size(); i-- > 0;) {
      if (w.occ[i] != 0) return uint32_t(i * 64 + size_t(63 - __builtin_clzll(w.occ[i])));
    }
    return kNoIdx;
  }

  static uint32_t window_next(const SideWindow& w, uint32_t from) {
    const uint32_t i = from + 1;
    if (i >= uint32_t(w.levels.size())) return kNoIdx;
    size_t word = i >> 6;
    uint64_t bits = w.occ[word] & ~((uint64_t(1) << (i & 63)) - 1);
    while (bits == 0) {
      if (++word >= w.occ.size()) return kNoIdx;
      bits = w.occ[word];
    }
    return uint32_t(word * 64 + size_t(__builtin_ctzll(bits)));
  }

  static uint32_t window_prev(const SideWindow& w, uint32_t from) {
    if (from == 0) return kNoIdx;
    const uint32_t i = from - 1;
    size_t word = i >> 6;
    const uint32_t b = i & 63;
    uint64_t bits = w.occ[word] & (b == 63 ? ~uint64_t(0) : ((uint64_t(1) << (b + 1)) - 1));
    while (bits == 0) {
      if (word == 0) return kNoIdx;
      --word;
      bits = w.occ[word];
    }
    return uint32_t(word * 64 + size_t(63 - __builtin_clzll(bits)));
  }

  // One side of state_hash: a sorted merge of the window's occupied slots and the overflow map,
  // descending for bids (Desc = true) and ascending for asks. The map's own comparator already
  // puts it in the right direction, so only the window side needs a direction.
  template <bool Desc, class Map>
  void hash_side(StateHasher& h, const Symbol& s, char side, const SideWindow& w,
                 const Map& of) const {
    uint32_t wi = Desc ? window_last(w) : window_first(w);
    auto mit = of.begin();
    while (wi != kNoIdx || mit != of.end()) {
      const bool take_window =
          wi != kNoIdx && (mit == of.end() || (Desc ? price_of(s, wi) > mit->first
                                                   : price_of(s, wi) < mit->first));
      if (take_window) {
        const LevelAgg& l = w.levels[wi];
        if (l.count != 0) h.level(side, price_of(s, wi), l.shares, l.count);
        wi = Desc ? window_prev(w, wi) : window_next(w, wi);
      } else {
        if (mit->second.count != 0) {
          h.level(side, mit->first, mit->second.shares, mit->second.count);
        }
        ++mit;
      }
    }
  }

  const LevelAgg* level_ptr(uint16_t locate, char side, uint32_t price) const {
    const Symbol* s = symbol_ptr(locate);
    if (s == nullptr) return nullptr;
    uint32_t idx = 0;
    if (window_index(*s, price, idx)) {
      return &(is_bid(side) ? s->bid_w : s->ask_w).levels[idx];
    }
    if (is_bid(side)) {
      const auto it = s->bid_of.find(price);
      return it == s->bid_of.end() ? nullptr : &it->second;
    }
    const auto it = s->ask_of.find(price);
    return it == s->ask_of.end() ? nullptr : &it->second;
  }

  template <class Map>
  void detach_overflow(Map& m, uint32_t price, uint32_t slot) {
    const auto it = m.find(price);
    if (it == m.end()) return;  // unreachable while the order is live; defensive, not a path
    arena_.detach(it->second, slot);
    if (it->second.count == 0) m.erase(it);
  }

  template <class Map>
  LevelAgg* overflow_level(Map& m, uint32_t price) {
    const auto it = m.find(price);
    return it == m.end() ? nullptr : &it->second;
  }

  // The one add body, as in MapBookT: `uborn` is the only difference between a plain 'A'/'F' and
  // the add half of a 'U', and the public add() signature the acceptance tests pin is unchanged.
  bool add_born(uint16_t locate, uint64_t ref, char side, uint32_t shares, uint32_t price,
                bool uborn) {
    const uint32_t slot = arena_.alloc();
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
    ++level_ops_;
    ++s.level_ops;
    uint32_t idx = 0;
    if (window_index(s, price, idx)) {
      SideWindow& w = is_bid(side) ? s.bid_w : s.ask_w;
      LevelAgg& l = w.levels[idx];
      arena_.attach(l, slot);
      if (l.count == 1) set_bit(w, idx);
    } else {
      note_overflow(s);
      if (is_bid(side)) {
        arena_.attach(s.bid_of[price], slot);
      } else {
        arena_.attach(s.ask_of[price], slot);
      }
    }
    return true;
  }

  void detach_and_free(uint32_t slot, uint64_t ref) {
    const OrderRec& o = arena_[slot];
    const uint16_t locate = o.locate;
    const char side = o.side;
    const uint32_t price = o.price;
    Symbol& s = symbols_[locate];
    ++level_ops_;
    ++s.level_ops;
    uint32_t idx = 0;
    if (window_index(s, price, idx)) {
      SideWindow& w = is_bid(side) ? s.bid_w : s.ask_w;
      LevelAgg& l = w.levels[idx];
      arena_.detach(l, slot);
      if (l.count == 0) clear_bit(w, idx);
    } else {
      note_overflow(s);
      if (is_bid(side)) {
        detach_overflow(s.bid_of, price, slot);
      } else {
        detach_overflow(s.ask_of, price, slot);
      }
    }
    index_.erase(ref);
    arena_.release(slot);
  }

  // Shared body of execute() and cancel(), clamped exactly as MapBookT clamps it: a request for
  // more than the order has left removes the order and subtracts only what was there, so the
  // level cache always equals the sum of its orders and the oracle's O5 counter is what reports
  // the bad message.
  bool reduce(uint64_t ref, uint32_t shares) {
    uint32_t* slot_p = index_.find(ref);
    if (slot_p == nullptr) return false;
    const uint32_t slot = *slot_p;
    const OrderRec& o = arena_[slot];
    if (shares >= o.shares) {
      detach_and_free(slot, ref);
      return true;
    }
    const uint16_t locate = o.locate;
    const char side = o.side;
    const uint32_t price = o.price;
    Symbol& s = symbols_[locate];
    ++level_ops_;
    ++s.level_ops;
    uint32_t idx = 0;
    if (window_index(s, price, idx)) {
      arena_.reduce((is_bid(side) ? s.bid_w : s.ask_w).levels[idx], slot, shares);
    } else {
      note_overflow(s);
      LevelAgg* l = is_bid(side) ? overflow_level(s.bid_of, price)
                                 : overflow_level(s.ask_of, price);
      if (l != nullptr) arena_.reduce(*l, slot, shares);
    }
    return true;
  }

  std::vector<Symbol> symbols_;
  OrderArena arena_;
  // mutable for the same reason MapBookT's index_ is: the index concept exposes a non-const
  // find(), and the read-only accessors above do not change it.
  mutable Index index_;
  Session session_;
  uint64_t level_ops_ = 0;
  uint64_t overflow_ops_ = 0;
  uint64_t unseeded_ops_ = 0;
  mutable uint64_t best_queries_ = 0;
  mutable uint64_t best_window_queries_ = 0;
  mutable uint64_t best_scan_words_ = 0;
  mutable uint64_t best_scan_words_max_ = 0;
  size_t seeded_symbols_ = 0;
  size_t window_slots_ = 0;
  size_t window_bytes_ = 0;
};

// C-fast, as pre-registered: the flat price window plus the hand-written open-addressing index.
// The name every existing test, app and readout uses is this alias, so template-ising the class
// changed nothing for them (tests/acceptance/test_book_fast.cpp and test_index.cpp stay green
// unedited, which the follow-up pass checked).
using FastBook = FastBookT<OpenIndex<uint32_t>>;

}  // namespace lob
