#pragma once
// V1: the oracle. No book snapshots exist for this feed, so correctness is checked against the
// matching engine's OWN rules (PREREG.md "Oracle checks", plan §2). on_message(m) checks m
// against the CURRENT book and then applies it, so every check sees the state Nasdaq's engine
// saw when it produced m.
//
// What lives here (tests/acceptance/test_oracle.cpp fixes this interface):
//   O1 execution-at-touch   every E/C hits the best displayed level on its side;
//   O2 time priority        an E/C at the best level hits the oldest displayed order there;
//   O3 crossed/locked       a displayed book that is crossed or locked is counted;
//   O5 (per-message half)   every D/X/E/C/U names a live ref, an X never exceeds the remaining
//                           shares, no LIVE ref is reused.
// O1/O2/O3 are counted only in continuous trading (after S 'Q', before S 'M', locate state 'T':
// Session::continuous). O5 is always on.
//
// What does NOT live here, by design: O4 (Q-cross) and the rest of O5 -- unknown ref after the
// 10:00:00 prefix, the sampled "level cache equals the sum of its orders" audit, and the
// per-type counts -- are whole-stream properties that need the message stream and the day
// profile, not one message against one book, so they live in apps/lob_oracle.cpp. O6
// (cross-configuration state hashes) is there too.
//
// EXCEPTION CLASSES. Every O1/O2/O3 violation is classified into one of the four classes frozen
// in oracle/exceptions.md before the first real run, or counted as "unclassified" (an engine bug
// or a misreading until shown otherwise). The detectors, which are the whole judgement content
// of this file, are:
//   e1 price-to-comply / post-only, displayed at one price but ranked at another.
//      DETECTOR: the violating message is a 'C' (Order Executed With Price) whose execution
//      price differs from the resting order's displayed price. That is the only e1 signature
//      the feed carries: a 'C' says "this order traded at a price that is not the price it was
//      displayed at", which is exactly the class. It cannot be detected on an 'E' (no price
//      field) or on an add, and that limit is reported rather than papered over.
//   e2 reserve-order replenishment: a slice re-enters as a new add at the back.
//      DETECTOR: an 'A'/'F' arriving at the same nanosecond, same symbol, same side and same
//      price as the execution that immediately preceded it marks that level as replenished at
//      that instant; a violation at the same (symbol, side, price, timestamp) is e2. A reserve
//      refill is precisely "the level just traded and is immediately re-added to at the back".
//   e3 multi-message match events sharing one timestamp (the book is transiently inconsistent
//      mid-event). DETECTOR: the violating message's timestamp equals the timestamp of the
//      PREVIOUS match-carrying message (E/C/P/Q) for the same symbol. Per symbol, because one
//      match event walks several orders of one symbol; nanosecond collisions between different
//      symbols are coincidence, not one event. No lookahead is used, so the FIRST message of a
//      burst is never e3 -- only the second and later ones, which is the honest reading of
//      "shares one timestamp with the previous match message".
//   e4 messages within the first second after a halt RESUMES.
//      DETECTOR: the symbol's state is 'T', it reached 'T' from a previously-set non-'T' state
//      (a real resume, not the day's first H 'T'), and m.ts is within 1 s of that transition.
// First match wins, in the order e1, e2, e3, e4: most specific signature first (e2 is a
// narrower same-timestamp pattern than e3, so it is tried first).
//
// POST-HOC, NOT A CLASS: a violation that no frozen class explains is additionally tested for
// "within 1 s of the symbol's FIRST H 'T' of the day" (the open, not a halt resume) and counted
// in post_hoc_open_second. On this day essentially every symbol has exactly one H message
// (8,869 H for 8,849 symbols), so folding the open into e4 would quietly absorb the busiest
// second of the day into a class frozen for halt resumes. PREREG.md requires classes found
// later to be reported separately as post-hoc; this counter is that, it never adds to or
// subtracts from e1-e4, and it is only taken for unclassified violations.
//
// Follow-up pass (finding C1). That anchor is the WRONG EVENT. Every symbol's H messages arrive
// in the pre-market spin-up, hours before S 'Q', so "within 1 s of the first H 'T'" can never
// overlap the continuous gate and post_hoc_open_second is 0 by construction -- a vacuous zero
// that was published as a finding. Three post-hoc measurements are added. None of them changes a
// registered check, and the registered counter is kept so the two can be reported side by side:
//   * post_hoc_open_cross[check]: unclassified violations within 1 s AFTER the locate's own
//     opening cross -- a 'Q' with cross type 'O', which is the event that starts continuous
//     trading for a Nasdaq-listed symbol. A zero-share or zero-price cross print still marks it:
//     The zero-price fix guards the window SEED against a zero price, not the timing of the event.
//   * by_minute_*: gated executions, O2 unclassified and O2 e3 per minute since 09:30:00 ET,
//     bins 0..389. Gated executions outside that window are counted apart
//     (by_minute_outside_gated_exec) so the histogram reconciles against checked_exec.
//   * Gate::kSymbolCross, an OPT-IN gate (the default is the registered market-wide gate,
//     unchanged): a locate is continuous only at or after its own Q 'O'. "A locate with no Q 'O'"
//     cannot be decided while streaming, so it is decided at PREREG.md's prefix end, 10:00:00 ET,
//     by which time every opening cross of the day has printed; from then on such a locate is
//     gated exactly as the market gate gates it and is counted once in
//     symbol_cross_fallback_locates. That deadline is what makes the two gates agree after 10:00
//     by construction, which is the sanity clause the follow-up pass's rule 5.1 checks.
//
// Follow-up pass (findings M2 and M5). Two more post-hoc measurements, both additive; every
// registered count keeps its value and its meaning.
//   * M2. e1 is decided by MESSAGE TYPE: its detector needs an execution price and only a 'C'
//     carries one, so 110,163 of the day's 115,371 O2 violations are e1 essentially by definition
//     and the registered O2 rate is not a rate of "the engine's queue disagreed with a check it
//     can be held to". o2_e_checked / o2_e_violations[class] count the same check over 'E'
//     executions alone. e1 CANNOT fire on an 'E', so o2_e_violations[e1] is 0 by construction --
//     that is the point, not an omission, and the O2 test is simply not defined for a
//     price-to-comply 'C'.
//   * M5. OrderRec::pad_ bit 0 says an order was born from a 'U' replace (book_types.hpp). The
//     oracle compares the U-born share among executed orders in the unclassified O2 residue
//     (uborn_unclassified_exec) against its base rate over all checked executions
//     (uborn_checked_exec), and reports the same for the SKIPPED front order, which is the order
//     whose ranking the violation is about. That is the provenance test an earlier design note rejected
//     on a memory cost that does not exist: the byte is already paid for by the record's 32-byte
//     size. The bit is never hashed, so O6 is untouched.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "lob/book_types.hpp"
#include "lob/itch.hpp"

namespace lob {

// Which check a violation came from. The first three are the ones the exception classes apply
// to (PREREG.md: "An O1/O2/O3 violation that falls in one of these classes"), so they are kept
// first and their integer values index OracleCounts::cls.
enum class Check : uint8_t {
  kO1 = 0,
  kO2 = 1,
  kO3 = 2,
  kO5UnknownRef = 3,
  kO5RefReuse = 4,
  kO5OverCancel = 5,
};
inline constexpr int kClassedChecks = 3;

enum class ExClass : uint8_t {
  kE1 = 0,
  kE2 = 1,
  kE3 = 2,
  kE4 = 3,
  kUnclassified = 4,
  kNotClassified = 5,  // O5: the frozen classes do not apply to referential violations
};
inline constexpr int kExClasses = 5;

inline const char* check_name(Check c) {
  switch (c) {
    case Check::kO1: return "o1";
    case Check::kO2: return "o2";
    case Check::kO3: return "o3";
    case Check::kO5UnknownRef: return "o5_unknown_ref";
    case Check::kO5RefReuse: return "o5_ref_reuse";
    case Check::kO5OverCancel: return "o5_over_cancel";
  }
  return "unknown";
}

// Which continuous-trading gate O1/O2/O3 use. kMarket is the registered gate and the default;
// kSymbolCross is the post-hoc measurement described in the header comment. A gate is never
// chosen after the fact: a run states which one it used and both are reported separately.
enum class Gate : uint8_t {
  kMarket = 0,       // the registered gate: S 'Q' .. S 'M', with the locate's H state 'T'
  kSymbolCross = 1,  // also requires the locate's own Q with cross type 'O' to have printed
};

inline const char* gate_name(Gate g) {
  switch (g) {
    case Gate::kMarket: return "market";
    case Gate::kSymbolCross: return "symbol_cross";
  }
  return "unknown";
}

struct OracleOptions {
  Gate gate = Gate::kMarket;
};

// Per-minute histogram geometry: bin 0 opens at 09:30:00 ET, bin 389 closes at 16:00:00 ET.
// ITCH 5.0 timestamps are nanoseconds since midnight ET, so no timezone conversion happens here.
inline constexpr uint64_t kMarketOpenNs = 34200ULL * 1000000000ULL;   // 09:30:00 ET
inline constexpr uint64_t kMinuteNs = 60ULL * 1000000000ULL;
inline constexpr int kMinuteBins = 390;                               // 09:30:00 -> 16:00:00 ET
// The symbol-cross gate's fallback deadline: PREREG.md's untimed-prefix end, 10:00:00 ET.
inline constexpr uint64_t kSymbolCrossFallbackNs = 36000ULL * 1000000000ULL;

// Minute bin for an event-time timestamp, or -1 if it falls outside the regular session.
inline int minute_bin(uint64_t ts) {
  if (ts < kMarketOpenNs) return -1;
  const uint64_t k = (ts - kMarketOpenNs) / kMinuteNs;
  return k < uint64_t(kMinuteBins) ? int(k) : -1;
}

inline const char* class_name(ExClass e) {
  switch (e) {
    case ExClass::kE1: return "e1";
    case ExClass::kE2: return "e2";
    case ExClass::kE3: return "e3";
    case ExClass::kE4: return "e4";
    case ExClass::kUnclassified: return "unclassified";
    case ExClass::kNotClassified: return "none";
  }
  return "unknown";
}

// One violation, handed to the sink. Carries the message's INDEX in the stream, never its
// contents: the readout may publish counts and indices, not prices or book states (PREREG.md
// "Publishing", D3).
struct Violation {
  uint64_t index = 0;  // 1-based ordinal of the message in the stream
  uint64_t ts = 0;     // ns since midnight ET, for the app's prefix cut-off; never published
  uint16_t locate = 0;
  char type = 0;
  Check check = Check::kO1;
  ExClass cls = ExClass::kNotClassified;
};

struct OracleCounts {
  // --- coverage: what was actually checked, so a zero can be told from a vacuous check -----
  uint64_t messages = 0;              // messages handed to on_message
  uint64_t continuous_messages = 0;   // of those, inside the continuous-trading gate
  uint64_t checked_exec = 0;          // E/C with a live ref, inside the gate: an O1/O2 verdict
  uint64_t checked_cross = 0;         // post-apply O3 evaluations

  // --- O1/O2/O3 ----------------------------------------------------------------------------
  uint64_t o1 = 0;
  uint64_t o2 = 0;
  uint64_t o3 = 0;  // episodes: one per transition into a crossed-or-locked displayed book
  uint64_t o3_crossed = 0;            // of those episodes, best bid > best ask
  uint64_t o3_locked = 0;             // of those episodes, best bid == best ask
  uint64_t o3_messages_while_crossed = 0;  // gated messages seen with the book crossed/locked
  uint64_t o3_crossed_ns_total = 0;   // event-time nanoseconds spent crossed or locked
  uint64_t o3_crossed_ns_max = 0;     // longest single episode

  // --- O5, per-message half ------------------------------------------------------------------
  uint64_t o5_unknown_ref = 0;
  uint64_t o5_ref_reuse = 0;
  uint64_t o5_over_cancel = 0;
  uint64_t o5_over_cancel_shares = 0;  // shares asked for beyond what the order had left
  // Unknown references split by message type: a 'D' naming an unknown ref is a double delete or
  // a never-seen ref (telling the two apart would mean remembering 124M retired references), a
  // 'U' is a replace of something gone, and so on. Indexed by unknown_slot().
  uint64_t o5_unknown_by_type[6] = {};

  // --- classification ------------------------------------------------------------------------
  // cls[check][class]: check 0=O1 1=O2 2=O3, class 0=e1 1=e2 2=e3 3=e4 4=unclassified.
  uint64_t cls[kClassedChecks][kExClasses] = {};
  // Post-hoc, NOT a frozen class: unclassified violations within 1 s of the symbol's first
  // H 'T' of the day. See the header comment.
  uint64_t post_hoc_open_second[kClassedChecks] = {};

  // --- post-hoc, follow-up pass -----------------------
  // Unclassified violations within 1 s AFTER the locate's own opening cross (Q, cross type 'O').
  // Reported BESIDE post_hoc_open_second, never instead of it.
  uint64_t post_hoc_open_cross[kClassedChecks] = {};
  // Per-minute histogram, bin k = floor((ts - 09:30:00 ET) / 60 s) for k in 0..389.
  uint64_t by_minute_gated_exec[kMinuteBins] = {};
  uint64_t by_minute_o2_unclassified[kMinuteBins] = {};
  uint64_t by_minute_o2_e3[kMinuteBins] = {};
  // Gated executions whose timestamp falls outside the 390 bins, so the histogram's total plus
  // this equals checked_exec rather than silently losing rows.
  uint64_t by_minute_outside_gated_exec = 0;
  // Gate::kSymbolCross only: locates that reached the 10:00:00 ET fallback deadline with no
  // opening cross of their own and were gated by the market gate from then on. Counted once per
  // locate.
  uint64_t symbol_cross_fallback_locates = 0;

  // --- post-hoc, follow-up pass (M2): O2 on 'E' alone ------------------------------------------
  // The registered O2 rate mixes in a class its own detector can only ever find on a 'C' (e1), so
  // the same check is counted again over 'E' executions only, with its own denominator and its own
  // class split. o2_e_checked counts gated 'E' executions that REACHED the O2 test, i.e. ones at
  // the best level: an execution away from the touch is an O1 violation and never gets an O2
  // verdict. o2_e_violations[kE1] is 0 by construction, which is the finding.
  uint64_t o2_e_checked = 0;
  uint64_t o2_e_violations[kExClasses] = {};

  // --- post-hoc, follow-up pass (M5): where the order came from --------------------------------
  // Rule 5.2's B is uborn_checked_exec / checked_exec, and V is uborn_unclassified_exec /
  // cls[O2][unclassified]; both denominators are already above, so nothing is counted twice.
  uint64_t uborn_checked_exec = 0;        // checked executions whose executed order came from a 'U'
  uint64_t uborn_unclassified_exec = 0;   // of the unclassified O2 ones, the same
  // The SKIPPED order -- the one whose ranking the violation is actually about. The denominator is
  // its own, because an unclassified O2 with no front order to look at (which the book makes
  // impossible, but the check is defensive) must not count as "front order was not U-born".
  uint64_t uborn_skipped_front = 0;
  uint64_t uborn_skipped_front_denom = 0;
};

// Slot in OracleCounts::o5_unknown_by_type.
inline int unknown_slot(char type) {
  switch (type) {
    case 'E': return 0;
    case 'C': return 1;
    case 'X': return 2;
    case 'D': return 3;
    case 'U': return 4;
    default: return 5;
  }
}
inline const char* unknown_slot_name(int slot) {
  static const char* kNames[6] = {"E", "C", "X", "D", "U", "other"};
  return (slot >= 0 && slot < 6) ? kNames[slot] : "other";
}

// Book must expose: find(ref) -> optional<OrderView>; best(locate, side) -> LevelView;
// front(locate, side, price) -> optional<uint64_t>; apply(const itch::Msg&); session().
template <class Book>
class Oracle {
 public:
  static constexpr uint64_t kOneSecondNs = 1000000000ULL;

  // The one-argument form is the registered construction (tests/acceptance/test_oracle.cpp) and
  // keeps the registered gate: a follow-up option can never change a check by default.
  explicit Oracle(Book& book, OracleOptions opt = OracleOptions{}) : book_(book), opt_(opt) {}

  // Optional per-violation callback. Off the hot path (it fires only on a violation), which is
  // what lets apps/lob_oracle.cpp keep its bounded sample of violating indices and split unknown
  // references by timestamp without the oracle knowing anything about the prefix or about JSON.
  void set_sink(std::function<void(const Violation&)> sink) { sink_ = std::move(sink); }

  const OracleCounts& counts() const { return counts_; }
  const OracleOptions& options() const { return opt_; }

  // Checks m against the current book, then applies it. A message whose reference is unknown,
  // or whose new reference is already live, is counted and NOT applied: there is no sane book
  // effect for it, and applying it would turn one referential violation into a stream of
  // meaningless O1/O2/O3 violations that hide it.
  void on_message(const itch::Msg& m) {
    ++counts_.messages;
    // Before the book records it: a resume can only be told from the day's first 'T' by
    // comparing against the state the symbol is leaving.
    if (m.type == 'H') note_halt(m);
    // Taken before the gate, so a cross print opens its own symbol at its own nanosecond rather
    // than one message later.
    if (m.type == 'Q') note_cross(m);

    const bool gated = gate_open(m);
    if (gated) ++counts_.continuous_messages;

    bool do_apply = true;
    bool touches_book = false;  // does this message change the displayed book? (O3 is post-apply)
    char side = 0;
    uint32_t price = 0;
    bool e1_signature = false;

    switch (m.type) {
      case 'A':
      case 'F': {
        if (book_.find(m.ref).has_value()) {
          ++counts_.o5_ref_reuse;
          record(m, Check::kO5RefReuse, ExClass::kNotClassified);
          do_apply = false;
          break;
        }
        note_add(m);  // may mark this level as replenished at this instant (e2)
        touches_book = true;
        side = m.side;
        price = m.price;
        break;
      }
      case 'E':
      case 'C': {
        std::optional<OrderView> ov = book_.find(m.ref);
        if (!ov.has_value()) {
          count_unknown(m);
          do_apply = false;
          break;
        }
        touches_book = true;
        side = ov->side;
        price = ov->price;
        e1_signature = (m.type == 'C' && m.price != ov->price);
        if (gated) check_exec(m, *ov, e1_signature);
        note_exec(m, *ov);
        break;
      }
      case 'X': {
        std::optional<OrderView> ov = book_.find(m.ref);
        if (!ov.has_value()) {
          count_unknown(m);
          do_apply = false;
          break;
        }
        touches_book = true;
        side = ov->side;
        price = ov->price;
        if (m.shares > ov->shares) {
          ++counts_.o5_over_cancel;
          counts_.o5_over_cancel_shares += uint64_t(m.shares) - ov->shares;
          record(m, Check::kO5OverCancel, ExClass::kNotClassified);
        }
        break;
      }
      case 'D': {
        std::optional<OrderView> ov = book_.find(m.ref);
        if (!ov.has_value()) {
          count_unknown(m);
          do_apply = false;
          break;
        }
        touches_book = true;
        side = ov->side;
        price = ov->price;
        break;
      }
      case 'U': {
        std::optional<OrderView> ov = book_.find(m.ref);
        if (!ov.has_value()) {
          count_unknown(m);
          do_apply = false;
          break;
        }
        if (book_.find(m.new_ref).has_value()) {
          ++counts_.o5_ref_reuse;
          record(m, Check::kO5RefReuse, ExClass::kNotClassified);
          do_apply = false;
          break;
        }
        touches_book = true;
        side = ov->side;   // 'U' carries no side: it is the cancelled order's
        price = m.price;   // the new resting price
        break;
      }
      default:
        break;
    }

    if (do_apply) book_.apply(m);
    // O3 is the one check that must be taken AFTER applying: the add that crosses the book is
    // itself legal against the pre-apply state, and it is the state it leaves behind that the
    // matching engine should never have produced.
    if (do_apply && touches_book && gated) check_book(m, side, price, e1_signature);

    // Last, so that e3 compares against the PREVIOUS match message, not this one.
    if (m.type == 'E' || m.type == 'C' || m.type == 'P' || m.type == 'Q') {
      sym(m.locate).last_match_ts = m.ts;
    }
  }

 private:
  struct SymState {
    uint64_t last_match_ts = 0;   // e3: previous E/C/P/Q for this symbol
    uint64_t last_exec_ts = 0;    // e2: the execution an add may be replenishing
    uint64_t replenish_ts = 0;    // e2: this level was re-added to at this instant
    uint64_t resume_ts = 0;       // e4: a real halt -> 'T' transition (0 = never resumed)
    uint64_t first_t_ts = 0;      // post-hoc: the day's first 'T' for this symbol (the open)
    uint64_t cross_o_ts = 0;      // the symbol's own opening cross (Q, cross type 'O')
    uint64_t crossed_since = 0;
    uint32_t last_exec_price = 0;
    uint32_t replenish_price = 0;
    char last_exec_side = 0;
    char replenish_side = 0;
    bool crossed = false;
    bool cross_fallback = false;  // already counted in symbol_cross_fallback_locates
  };

  // Same geometric growth as Session's state table and the book's symbol table: locates arrive
  // roughly in order through the morning, so growing by one would move the whole table ~8,849
  // times.
  SymState& sym(uint16_t locate) {
    if (locate >= syms_.size()) {
      size_t want = size_t(locate) + 1;
      size_t doubled = syms_.size() * 2;
      syms_.resize(want > doubled ? want : doubled);
    }
    return syms_[locate];
  }

  // The continuous-trading gate. kMarket is the registered gate, unchanged, and is the only one
  // the default construction can reach. kSymbolCross adds the symbol's own opening cross on top
  // of it -- it never opens a symbol the registered gate keeps shut.
  bool gate_open(const itch::Msg& m) {
    if (!book_.session().continuous(m.locate)) return false;
    if (opt_.gate == Gate::kMarket) return true;
    SymState& s = sym(m.locate);
    if (s.cross_o_ts != 0) return m.ts >= s.cross_o_ts;
    // No cross of its own yet. Whether one will ever print cannot be known while streaming, so
    // the fallback is decided at PREREG.md's prefix end: see the header comment.
    if (m.ts >= kSymbolCrossFallbackNs) {
      if (!s.cross_fallback) {
        s.cross_fallback = true;
        ++counts_.symbol_cross_fallback_locates;
      }
      return true;
    }
    return false;
  }

  // The symbol's own opening cross. Only cross type 'O' -- the halt ('H'), closing ('C') and
  // intraday ('I') crosses are different events -- and the FIRST one wins, so a second 'O' print
  // (there is none on this day) cannot move the anchor. Shares and price are deliberately not
  // looked at: a cross that printed with no shares still happened.
  void note_cross(const itch::Msg& m) {
    if (m.cross_type != 'O') return;
    SymState& s = sym(m.locate);
    if (s.cross_o_ts == 0) s.cross_o_ts = m.ts;
  }

  void count_unknown(const itch::Msg& m) {
    ++counts_.o5_unknown_ref;
    ++counts_.o5_unknown_by_type[unknown_slot(m.type)];
    record(m, Check::kO5UnknownRef, ExClass::kNotClassified);
  }

  // O1 then O2. O2 is asked only of an execution that IS at the touch: an execution away from
  // the touch is already one O1 violation, and also calling it an O2 would count one anomaly
  // twice (tests/acceptance/test_oracle.cpp pins exactly that -- an away-from-touch execution
  // leaves o2 at 0).
  void check_exec(const itch::Msg& m, const OrderView& ov, bool e1_signature) {
    ++counts_.checked_exec;
    if (ov.uborn) ++counts_.uborn_checked_exec;  // M5: the base rate's numerator
    {
      const int k = minute_bin(m.ts);
      if (k >= 0) {
        ++counts_.by_minute_gated_exec[k];
      } else {
        ++counts_.by_minute_outside_gated_exec;
      }
    }
    const LevelView best = book_.best(m.locate, ov.side);
    if (best.count == 0 || best.price != ov.price) {
      ++counts_.o1;
      record(m, Check::kO1, classify(m, ov.side, ov.price, e1_signature));
      return;
    }
    // From here on the message HAS an O2 verdict, which is what the 'E'-only rate needs
    // as its denominator.
    if (m.type == 'E') ++counts_.o2_e_checked;
    const std::optional<uint64_t> front = book_.front(m.locate, ov.side, ov.price);
    if (!front.has_value() || *front != m.ref) {
      ++counts_.o2;
      // Classified here rather than inside record() so the post-hoc counters below can see the
      // class without classifying twice. classify() has no side effects.
      const ExClass e = classify(m, ov.side, ov.price, e1_signature);
      if (m.type == 'E') ++counts_.o2_e_violations[int(e)];
      if (e == ExClass::kUnclassified) note_uborn_unclassified(ov, front);
      record(m, Check::kO2, e);
    }
  }

  // Taken only for the UNCLASSIFIED residue, which is what rule 5.2 is about: folding a
  // violation that e1 or e3 already explains into V would dilute it with a mechanism we can name.
  // The front order needs a second index probe, which is fine -- this runs only on a violation,
  // 1,792 times on the whole day.
  void note_uborn_unclassified(const OrderView& ov, const std::optional<uint64_t>& front) {
    if (ov.uborn) ++counts_.uborn_unclassified_exec;
    if (!front.has_value()) return;
    ++counts_.uborn_skipped_front_denom;
    const std::optional<OrderView> fv = book_.find(*front);
    if (fv.has_value() && fv->uborn) ++counts_.uborn_skipped_front;
  }

  // O3, post-apply. Counted per EPISODE -- one per transition into a crossed-or-locked book --
  // rather than per message: a book that stays crossed for a thousand messages is one fault,
  // and counting it a thousand times would bury every other finding. The message count and the
  // event-time duration of those episodes are reported alongside, so "a 2 us artifact" and "a
  // minute of crossed book" cannot be confused.
  void check_book(const itch::Msg& m, char side, uint32_t price, bool e1_signature) {
    ++counts_.checked_cross;
    const LevelView bid = book_.best(m.locate, 'B');
    const LevelView ask = book_.best(m.locate, 'S');
    SymState& s = sym(m.locate);
    const bool two_sided = bid.count != 0 && ask.count != 0;
    const bool crossed = two_sided && bid.price > ask.price;
    const bool locked = two_sided && bid.price == ask.price;
    if (crossed || locked) {
      ++counts_.o3_messages_while_crossed;
      if (!s.crossed) {
        ++counts_.o3;
        if (crossed) {
          ++counts_.o3_crossed;
        } else {
          ++counts_.o3_locked;
        }
        s.crossed = true;
        s.crossed_since = m.ts;
        record(m, Check::kO3, classify(m, side, price, e1_signature));
      }
      return;
    }
    if (s.crossed) {
      s.crossed = false;
      const uint64_t dur = m.ts >= s.crossed_since ? m.ts - s.crossed_since : 0;
      counts_.o3_crossed_ns_total += dur;
      if (dur > counts_.o3_crossed_ns_max) counts_.o3_crossed_ns_max = dur;
    }
  }

  // The frozen classes, most specific signature first. See the header comment for each
  // detector and why it is the one the feed can support.
  ExClass classify(const itch::Msg& m, char side, uint32_t price, bool e1_signature) {
    const SymState& s = sym(m.locate);
    if (e1_signature) return ExClass::kE1;
    if (s.replenish_ts != 0 && s.replenish_ts == m.ts && s.replenish_side == side &&
        s.replenish_price == price) {
      return ExClass::kE2;
    }
    if (s.last_match_ts != 0 && s.last_match_ts == m.ts) return ExClass::kE3;
    if (s.resume_ts != 0 && m.ts >= s.resume_ts && m.ts - s.resume_ts <= kOneSecondNs) {
      return ExClass::kE4;
    }
    return ExClass::kUnclassified;
  }

  bool in_open_second(const itch::Msg& m) {
    const SymState& s = sym(m.locate);
    return s.first_t_ts != 0 && m.ts >= s.first_t_ts && m.ts - s.first_t_ts <= kOneSecondNs;
  }

  // The same 1 s window, anchored to the event that actually opens the symbol.
  bool in_open_cross_second(const itch::Msg& m) {
    const SymState& s = sym(m.locate);
    return s.cross_o_ts != 0 && m.ts >= s.cross_o_ts && m.ts - s.cross_o_ts <= kOneSecondNs;
  }

  void record(const itch::Msg& m, Check c, ExClass e) {
    const int ci = int(c);
    if (ci < kClassedChecks && e != ExClass::kNotClassified) {
      ++counts_.cls[ci][int(e)];
      if (e == ExClass::kUnclassified) {
        if (in_open_second(m)) ++counts_.post_hoc_open_second[ci];
        if (in_open_cross_second(m)) ++counts_.post_hoc_open_cross[ci];
      }
      if (c == Check::kO2) {
        const int k = minute_bin(m.ts);
        if (k >= 0) {
          if (e == ExClass::kUnclassified) {
            ++counts_.by_minute_o2_unclassified[k];
          } else if (e == ExClass::kE3) {
            ++counts_.by_minute_o2_e3[k];
          }
        }
      }
    }
    if (sink_) sink_(Violation{counts_.messages, m.ts, m.locate, m.type, c, e});
  }

  // e4 needs the state the symbol is LEAVING, which Session does not keep, so the oracle takes
  // it before the book records the message. The day's first 'T' (prev state 0: the symbol has
  // had no trading-action message yet) is the open, not a resume -- see the header comment.
  void note_halt(const itch::Msg& m) {
    if (m.state != 'T') return;
    const char prev = book_.session().stock_state(m.locate);
    if (prev == 'T') return;
    SymState& s = sym(m.locate);
    if (prev == 0) {
      if (s.first_t_ts == 0) s.first_t_ts = m.ts;
    } else {
      s.resume_ts = m.ts;
    }
  }

  // e2: an add at the same instant, symbol, side and price as the execution that immediately
  // preceded it is a reserve slice re-entering at the back of that level.
  void note_add(const itch::Msg& m) {
    SymState& s = sym(m.locate);
    if (s.last_exec_ts != 0 && s.last_exec_ts == m.ts && s.last_exec_side == m.side &&
        s.last_exec_price == m.price) {
      s.replenish_ts = m.ts;
      s.replenish_side = m.side;
      s.replenish_price = m.price;
    }
  }

  void note_exec(const itch::Msg& m, const OrderView& ov) {
    SymState& s = sym(m.locate);
    s.last_exec_ts = m.ts;
    s.last_exec_side = ov.side;
    s.last_exec_price = ov.price;
  }

  Book& book_;
  OracleOptions opt_;
  OracleCounts counts_;
  std::vector<SymState> syms_;
  std::function<void(const Violation&)> sink_;
};

}  // namespace lob
