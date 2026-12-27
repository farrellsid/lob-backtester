#pragma once
// Window seed resolution for PREREG.md "Windows (no hindsight)": each symbol's
// benchmark window (C-fast's) is centred on a price chosen with no information from after
// 10:00:00 ET. Three candidate sources are tried in a FIXED precedence -- opening cross beats
// first two-sided quote midpoint beats first displayed add -- regardless of which one a stream
// happens to produce first in time. This header holds only that precedence and "first one wins"
// bookkeeping; it reads no ITCH bytes and touches no book, so it is unit-testable on its own.
// apps/lob_split.cpp supplies the facts (a cross price, a best-bid/best-ask pair, an add price)
// as it streams the untimed prefix, already filtered to the right message type and time window.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

enum class SeedSource { kNone, kCross, kMid, kAdd };

inline const char* seed_source_name(SeedSource s) {
  switch (s) {
    case SeedSource::kCross: return "cross";
    case SeedSource::kMid: return "mid";
    case SeedSource::kAdd: return "add";
    default: return "none";
  }
}

// Midpoint of two ITCH price4 integers (1000000 == $100.00), rounded half up. The half-tick
// rounding direction is arbitrary; it is pinned here (rather than left to double-to-int
// truncation at each call site) so two runs of the same prefix never disagree.
inline uint32_t seed_midpoint(uint32_t bid_price, uint32_t ask_price) {
  return uint32_t((uint64_t(bid_price) + uint64_t(ask_price) + 1) / 2);
}

struct WindowSeed {
  bool seen = false;  // the locate was named by a registering message (lob_split: 'R')
  bool has_cross = false;
  uint32_t cross_price = 0;
  bool has_mid = false;
  uint32_t mid_price = 0;
  bool has_add = false;
  uint32_t add_price = 0;

  SeedSource source() const {
    if (has_cross) return SeedSource::kCross;
    if (has_mid) return SeedSource::kMid;
    if (has_add) return SeedSource::kAdd;
    return SeedSource::kNone;
  }

  uint32_t center() const {
    if (has_cross) return cross_price;
    if (has_mid) return mid_price;
    if (has_add) return add_price;
    return 0;
  }
};

// Per-locate seed table, grown the same way book_types.hpp grows its symbol table: the locate
// code is already a dense handle, and growth is geometric because locates arrive roughly in
// order through the prefix.
class WindowSeedTable {
 public:
  WindowSeed& at(uint16_t locate) {
    if (locate >= seeds_.size()) {
      size_t want = size_t(locate) + 1;
      size_t doubled = seeds_.size() * 2;
      seeds_.resize(want > doubled ? want : doubled);
    }
    return seeds_[locate];
  }

  const WindowSeed* find(uint16_t locate) const {
    return locate < seeds_.size() ? &seeds_[locate] : nullptr;
  }

  size_t capacity() const { return seeds_.size(); }

  void mark_seen(uint16_t locate) { at(locate).seen = true; }

  // Each note_* is "first one for this locate wins"; later calls are no-ops. Precedence among
  // sources is resolved by WindowSeed::source()/center(), not by call order, so a cross seen
  // after a mid or add still wins.
  // A cross printed with price 0 is the absence of a price, not a price: Nasdaq sends an opening
  // 'Q' with price 0 and 0 shares for every symbol that had no cross (the zero-price
  // cross fix). Ignoring it lets PREREG's precedence fall back to mid, then add.
  void note_cross(uint16_t locate, uint32_t price) {
    if (price == 0) return;
    WindowSeed& s = at(locate);
    if (!s.has_cross) {
      s.has_cross = true;
      s.cross_price = price;
    }
  }

  void note_mid(uint16_t locate, uint32_t bid_price, uint32_t ask_price) {
    WindowSeed& s = at(locate);
    if (!s.has_mid) {
      s.has_mid = true;
      s.mid_price = seed_midpoint(bid_price, ask_price);
    }
  }

  void note_add(uint16_t locate, uint32_t price) {
    WindowSeed& s = at(locate);
    if (!s.has_add) {
      s.has_add = true;
      s.add_price = price;
    }
  }

 private:
  std::vector<WindowSeed> seeds_;
};

}  // namespace lob
