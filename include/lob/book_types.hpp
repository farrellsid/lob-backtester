#pragma once
// Types shared by every book configuration (C-base in base_book.hpp, C-fast and C-swap in
// fast_book.hpp / swap_book.hpp). Everything that is NOT the thing under test lives here, so
// the only difference between configurations is the level container and the order index --
// which is exactly the mechanism split PREREG.md's E-P2 predicts. Shared here:
//   * the public view structs (OrderView, LevelView),
//   * the order arena and the intrusive FIFO queue per level (O(1) removal from the middle),
//   * the state-hash byte layout (O6 only means something if all configurations hash the
//     same bytes in the same order),
//   * the A/F/E/C/X/D/U dispatch,
//   * session and per-symbol halt tracking (the oracle's continuous-trading gate and
//     exception class e4).
#include <cstddef>
#include <cstdint>
#include <vector>

#include "lob/itch.hpp"

namespace lob {

// One live order, as handed to callers. Prices are ITCH price4 (1000000 = $100.00).
//
// `uborn` is the follow-up pass's provenance bit (M5), surfaced here rather than through a second
// lookup: the oracle already calls find() on every checked execution, so reading it off the view
// it already has costs nothing, whereas a separate book_.uborn(ref) accessor would be one more
// index probe per checked execution (7.6M of them on the day).
struct OrderView {
  uint16_t locate = 0;
  char side = 0;  // 'B' buy, 'S' sell
  uint32_t shares = 0;
  uint32_t price = 0;
  bool uborn = false;  // this order was created by a 'U' replace, not by a plain 'A'/'F' add
};

// One price level's aggregate. count == 0 means "no such level" (best() and level() return
// that for an empty or unknown level).
struct LevelView {
  uint32_t price = 0;
  uint64_t shares = 0;
  uint32_t count = 0;
};

// Arena slot sentinel: "no order".
inline constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

// An order record inside OrderArena. prev/next are arena slots, not pointers, so the arena can
// grow by reallocating without invalidating anything. 32 bytes: half a cache line.
// Follow-up pass (M5): pad_ carries the provenance flags the record always had room for. Bit 0 is
// "born from a 'U' replace". an earlier design note rejected a provenance test on a "500 MB" cost
// argument that was simply wrong -- this byte is already paid for by the 32-byte alignment, and
// the static_assert below is what keeps it that way. The flag is NEVER hashed: StateHasher covers
// the displayed book (price, shares, count per level), so O6 and every registered state hash are
// untouched by it. The member functions leave OrderRec an aggregate, so `OrderRec{}` still
// value-initialises every field, which is what the arena relies on.
struct OrderRec {
  uint64_t ref = 0;
  uint32_t prev = kNoSlot;
  uint32_t next = kNoSlot;
  uint32_t shares = 0;
  uint32_t price = 0;
  uint16_t locate = 0;
  char side = 0;
  char pad_ = 0;  // bit 0: born from 'U'. Spare bits are free for a later flag.

  static constexpr char kUborn = 1;

  bool born_from_replace() const { return (pad_ & kUborn) != 0; }

  // A plain store, not a read-modify-write: bit 0 is the only bit defined, and both callers (the
  // add half of replace, and a plain add landing on a REUSED arena slot) need the byte left in a
  // known state. That is what makes "the bit is cleared when a slot is reused" true without the
  // add path having to read the old value first.
  void set_born_from_replace(bool v) { pad_ = v ? kUborn : char(0); }
};

// Half a cache line, which is the whole reason pad_ exists. If a field is ever added here, this
// fires rather than the record silently growing to 40 bytes and halving the arena's density.
static_assert(sizeof(OrderRec) == 32, "OrderRec must stay 32 bytes: half a cache line");

// A price level: the aggregate the book publishes plus the head and tail of its FIFO queue.
struct LevelAgg {
  uint64_t shares = 0;
  uint32_t count = 0;
  uint32_t head = kNoSlot;  // oldest order: the one Nasdaq fills first
  uint32_t tail = kNoSlot;  // newest order
};

// Slab of order records with a free list, plus the per-level FIFO queue operations. One arena
// serves every symbol: ITCH order references are unique across the whole day, and the arena
// then costs peak *live* orders, not total orders (about 2 orders of magnitude less).
class OrderArena {
 public:
  uint32_t alloc() {
    if (free_ != kNoSlot) {
      uint32_t s = free_;
      free_ = recs_[s].next;
      recs_[s] = OrderRec{};
      return s;
    }
    recs_.push_back(OrderRec{});
    return uint32_t(recs_.size() - 1);
  }

  void release(uint32_t slot) {
    recs_[slot].next = free_;
    free_ = slot;
  }

  OrderRec& operator[](uint32_t slot) { return recs_[slot]; }
  const OrderRec& operator[](uint32_t slot) const { return recs_[slot]; }

  // Peak live orders ever held (the slab never shrinks). Reported as the engine's order memory.
  size_t slots() const { return recs_.size(); }

  // Joins the back of the level's queue: a new order has the worst time priority at its price.
  void attach(LevelAgg& l, uint32_t slot) {
    OrderRec& o = recs_[slot];
    o.prev = l.tail;
    o.next = kNoSlot;
    if (l.tail != kNoSlot) {
      recs_[l.tail].next = slot;
    } else {
      l.head = slot;
    }
    l.tail = slot;
    l.shares += o.shares;
    l.count += 1;
  }

  // Unlinks from anywhere in the queue in O(1) and keeps the aggregate in step (O5 checks that
  // the level cache equals the sum of its orders, so the two must never drift).
  void detach(LevelAgg& l, uint32_t slot) {
    OrderRec& o = recs_[slot];
    if (o.prev != kNoSlot) {
      recs_[o.prev].next = o.next;
    } else {
      l.head = o.next;
    }
    if (o.next != kNoSlot) {
      recs_[o.next].prev = o.prev;
    } else {
      l.tail = o.prev;
    }
    l.shares -= o.shares;
    l.count -= 1;
  }

  // Partial execution or cancel: the order keeps its place in the queue.
  void reduce(LevelAgg& l, uint32_t slot, uint32_t by) {
    recs_[slot].shares -= by;
    l.shares -= by;
  }

 private:
  std::vector<OrderRec> recs_;
  uint32_t free_ = kNoSlot;
};

// FNV-1a 64 over the displayed book of one symbol, in the byte layout fixed by
// tests/acceptance/book_cases.hpp: for each non-empty level (bids by descending price, then
// asks by ascending price) the side byte, then price (4 bytes LE), shares (8), count (4).
class StateHasher {
 public:
  void level(char side, uint32_t price, uint64_t shares, uint32_t count) {
    byte(uint8_t(side));
    le(price, 4);
    le(shares, 8);
    le(count, 4);
  }

  uint64_t value() const { return h_; }

 private:
  void byte(uint8_t b) {
    h_ ^= b;
    h_ *= 1099511628211ULL;
  }
  void le(uint64_t v, int n) {
    for (int i = 0; i < n; ++i) byte(uint8_t(v >> (8 * i)));
  }

  uint64_t h_ = 14695981039346656037ULL;
};

// System state ('S') and per-symbol trading state ('H'). The book itself ignores both -- they
// change no order -- but it records them, because the oracle gates O1/O2/O3 on continuous
// trading (PREREG.md: after S 'Q', before S 'M', locate state 'T') and exception class e4 needs
// the timestamp a halt resumed at.
class Session {
 public:
  void note(const itch::Msg& m) {
    if (m.type == 'S') {
      event_ = m.event;
      event_ts_ = m.ts;
    } else if (m.type == 'H') {
      if (m.locate >= states_.size()) states_.resize(size_t(m.locate) + 1);
      Entry& e = states_[m.locate];
      if (e.state != m.state) {
        e.state = m.state;
        e.since = m.ts;
      }
    }
  }

  char event() const { return event_; }
  uint64_t event_ts() const { return event_ts_; }

  // Last 'H' trading state for the symbol: 'T' trading, 'H' halted, 'P' paused, 'Q' quotation
  // only, 0 if the symbol has had no trading-action message yet.
  char stock_state(uint16_t locate) const {
    return locate < states_.size() ? states_[locate].state : char(0);
  }

  // Timestamp of the last change of that state (0 if never set).
  uint64_t state_since(uint16_t locate) const {
    return locate < states_.size() ? states_[locate].since : 0;
  }

  bool continuous(uint16_t locate) const { return event_ == 'Q' && stock_state(locate) == 'T'; }

 private:
  struct Entry {
    uint64_t since = 0;
    char state = 0;
  };
  std::vector<Entry> states_;
  uint64_t event_ts_ = 0;
  char event_ = 0;
};

// The one message dispatch, shared by every configuration so they cannot diverge. A/F add,
// E/C take displayed shares away, X cancels, D deletes, U replaces. Everything else changes no
// order: 'P' is a non-displayed (hidden) execution, 'Q' is a cross print whose displayed
// interest already left the book through its own E/C messages, and the administrative types
// carry no order. 'S' and 'H' are recorded by Session but move nothing.
template <class Book>
inline void apply_msg(Book& b, const itch::Msg& m) {
  switch (m.type) {
    case 'A':
    case 'F':
      b.add(m.locate, m.ref, m.side, m.shares, m.price);
      break;
    case 'E':
    case 'C':
      b.execute(m.ref, m.shares);
      break;
    case 'X':
      b.cancel(m.ref, m.shares);
      break;
    case 'D':
      b.remove(m.ref);
      break;
    case 'U':
      b.replace(m.ref, m.new_ref, m.shares, m.price);
      break;
    case 'S':
    case 'H':
      b.note_session(m);
      break;
    default:
      break;
  }
}

}  // namespace lob
