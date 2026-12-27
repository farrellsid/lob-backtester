#pragma once
// The top-of-book read the benchmark's timed loop was missing (the follow-up pass, finding M3).
//
// THE FINDING. apps/lob_bench.cpp timed `itch::decode` plus `book.apply` and nothing else, and
// fast_book.hpp's own header says best() "is off the replay path entirely" -- so PREREG.md's
// registered 2.60x is the UPDATE path only. A book that is never read is not a book anybody uses:
// the first thing a strategy, a market-data publisher or a risk check asks for is the touch. C-fast
// pays for that read with a two-level bitmap descent (3 sum words -> 1 occ word -> a merge against
// the overflow map's begin()), where std::map pays only for a cached begin(), so the read is exactly
// where the hand-built layout might give its advantage back. Rule 5.3
// fixes, before the run, what each outcome is allowed to claim.
//
// WHY IT LIVES HERE AND NOT IN THE APP. The read has to be identical for all four arms or the
// comparison is between two workloads, and "identical" is a claim a test must be able to make
// without a 4 GB input file. tests/unit/test_bench_bbo.cpp pins it on synthetic sequences across
// C-base, C-fast, C-swap and winstd, including the overflow, off-grid and no-window paths where the
// layouts reach the touch through different code.
//
// THE SINK. Reading the touch and discarding it would be deleted by the optimiser, and publishing
// the values is forbidden (the Nasdaq data rule: no per-message BBO values). So each read is folded
// into a 64-bit running checksum which the benchmark writes to one file under data/processed/ and
// compares between arms: if two layouts disagree on any message's touch, their sinks differ and
// analysis.bench fails the round (bench_bbo_checksum_agree = 0). The fold is deliberately
// order-sensitive and covers price, shares AND count, so a layout cannot return a wrong level and
// still agree, and it is a fold over the WHOLE history rather than a hash of the final state, so a
// divergence a later message happens to heal is still caught.
//
// COST. Two best() calls and four folds per book message, the same on every arm. The folds are a
// handful of ALU operations next to a best() that touches memory, so what the --bbo arms measure is
// the read, not the checksum -- and the update-only arms in the same session (rule 5.3) are what
// make the difference attributable rather than asserted.
#include <cstdint>

#include "lob/book_types.hpp"

namespace lob {
namespace bench {

// Folded in place of a level when a side is empty. A level is empty exactly when count == 0, which
// best() returns for "no such side" and for "this symbol was never seen"; folding its zeroed
// LevelView instead would make "there is no bid" and "there is a bid of 0 shares at price 0" the
// same checksum, and the second is a state the book must never be in. ASCII "EMPTY-SI", so a sink
// dump that somebody stares at is self-describing.
inline constexpr uint64_t kEmptySide = 0x454D5054592D5349ULL;

// boost::hash_combine's mixer: non-commutative (so bid-then-ask differs from ask-then-bid) and
// carries every input bit into the result. A plain XOR or sum would let two reads cancel.
inline void fold(uint64_t& sink, uint64_t word) {
  sink ^= word + 0x9E3779B97F4A7C15ULL + (sink << 6) + (sink >> 2);
}

// Price and count share one word (price is price4, count is an order count: neither exceeds 32
// bits), shares take their own because LevelAgg keeps them in 64. Two folds rather than three keeps
// the per-message cost down without dropping a field.
inline void fold_level(uint64_t& sink, const LevelView& l) {
  if (l.count == 0) {
    fold(sink, kEmptySide);
    return;
  }
  fold(sink, (uint64_t(l.price) << 32) | uint64_t(l.count));
  fold(sink, l.shares);
}

// The message types book_types.hpp's apply_msg routes to an order mutation, and therefore the ones
// after which a consumer's touch can have moved. 'S' and 'H' are recorded but move no order; 'P' is
// a hidden execution whose interest was never in the book; 'Q' is a cross print whose displayed
// interest already left through its own E/C messages; the administrative types carry no order. A
// read after one of those would be work no consumer does, and it would fall unevenly across the arms
// (the cheapest possible best() on every layout), so it would flatter the comparison.
inline bool is_touch_msg(char type) {
  switch (type) {
    case 'A':
    case 'F':
    case 'E':
    case 'C':
    case 'X':
    case 'D':
    case 'U':
      return true;
    default:
      return false;
  }
}

// One consumer-style read of a symbol's top of book: best bid, then best offer, folded into `sink`.
// Const: it changes no order in any configuration (tests/unit/test_bench_bbo.cpp pins the state hash
// across 50 reads). It does bump C-fast's and winstd's own mutable best_queries_/best_scan_words_
// counters, which with --bbo now run inside the timed loop -- finding m3. They stay, because the
// locked tests/acceptance/test_book_fast.cpp pins their interface, and they bias AGAINST the window
// arms, so the measured speedup is conservative rather than flattered.
template <class Book>
void read_touch(const Book& b, uint16_t locate, uint64_t& sink) {
  fold_level(sink, b.best(locate, 'B'));
  fold_level(sink, b.best(locate, 'S'));
}

}  // namespace bench
}  // namespace lob
