// lob_oracle <file> [--limit N] [--configs base,fast,swap] [--seeds <csv>] [--hash-every N]
//            [--audit-every N] [--profile <json>] [--trace <csv>]
//            [--gate market|symbol_cross] --out <json>
//
// Follow-up pass (finding C1). --gate selects the continuous-trading gate O1/O2/O3 use. The
// default, `market`, is the registered gate and nothing about a default run changed. `symbol_cross`
// is the post-hoc measurement: a locate is continuous only at or after its OWN opening cross
// ('Q', cross type 'O'); see include/lob/oracle.hpp for the 10:00:00 ET fallback and why it
// exists. The gate a run used is in the JSON, and the two gates are reported as two runs, never
// merged. The same run also reports post_hoc.open_cross (the re-anchored open counter, beside the
// old one) and by_minute (gated executions, O2 unclassified and O2 e3 per minute since 09:30 ET).
// --out is written to <out>.tmp and renamed, so a killed run leaves no half file (rule 5.4).
//
// Follow-up pass (findings M2 and M5) adds the "post_hoc_fixpass" JSON block: O2 re-counted over
// 'E' executions alone with its own denominator and class split (e1 cannot fire on an 'E', which
// is the finding), and the "born from a 'U' replace" share of the executed order and of the
// SKIPPED front order in the unclassified O2 residue, each against its own denominator. Both sit
// beside the registered counts, never in place of them; the branch each share falls in is rule
// 5.2's call and is made by the readout, not here.
//
// Every O1/O2/O3 violation that no frozen class explains is additionally measured, because
// PREREG.md makes "violations outside the pre-registered classes" the number plan §5 bullet 2
// turns on, and a bare count cannot say whether it is an engine bug, a misreading or a new class.
// The measurement is in "unclassified_diagnosis" in the JSON and, with --trace, one row per
// violation in a CSV. See the UNCLASSIFIED DIAGNOSIS block below for what each field tests.
//
// V1: streams an ITCH 5.0 day through lob::Oracle over C-base and writes every check's counts,
// the exception-class breakdown and a bounded sample of violating message INDICES to JSON.
// Streaming: one message at a time, never the day in RAM. The book itself is the only
// large allocation, and it costs peak LIVE orders, not total orders.
//
// V3/O6: --configs selects which of the three pre-registered configurations are replayed in
// lock-step. C-base is always replayed -- it is the book the oracle reads from, so every other
// check keeps the exact meaning it had when only C-base existed -- and C-fast and C-swap are
// driven through the SAME Oracle, by handing it a MultiBook whose apply() fans the message out to
// all selected configurations. That matters: the oracle does NOT apply a message whose reference
// is unknown or whose new reference is already live, and a configuration fed by a plain
// book.apply() loop instead would diverge from C-base on exactly those messages (a 'U' onto a
// live new reference cancels the old order in MapBookT::replace but is dropped whole by the
// oracle) -- a divergence in the harness that would be reported as an O6 failure in the engine.
// After each message that can change the displayed book, the TOUCHED locate's state_hash is
// compared across the selected configurations; disagreements are counted, and the first ten
// message indices per configuration are recorded.
//
// --seeds loads lob_split's window_seeds.csv and seeds C-fast's flat price window per locate
// (PREREG.md "Windows (no hindsight)"). Without it C-fast still runs, with every price in its
// overflow map, and must still agree on every state hash.
//
// include/lob/oracle.hpp holds the per-message checks (O1, O2, O3 and the per-message half of
// O5) because each is "this message against the book as it stands". This file holds the checks
// that are properties of the whole stream and cannot be answered from one message:
//   O4 (Q-cross): cross-tagged 'C' prints equal the 'Q' price and their shares are at most the
//      'Q' shares. Weak, and stated as weak: the feed carries no "this execution was part of a
//      cross" flag, so the primary join is by MATCH NUMBER (a 'C' whose match number is a cross
//      trade's match number) and a second, weaker join by (symbol, timestamp) is reported
//      alongside it under the o4_ts_* keys, because on this day the match-number join is empty.
//      The diagnostics below report how well each join held.
//   O5 "no unknown ref after the prefix": unknown-reference violations with a timestamp at or
//      after 10:00:00 ET, the end of PREREG.md's untimed prefix.
//   O5 "level cache equals the sum of its orders": a deterministic sampled audit -- every
//      --audit-every messages, the touched symbol's best bid and best ask level are walked with
//      for_each_order and the walked sum is compared against the cached aggregate.
//   O5 "per-type counts equal the day profile": the per-type counts of the pass, compared
//      against data/raw/profile_07302019.json when the run is unlimited (a --limit run stops
//      mid-day, so a comparison would be meaningless and is skipped and reported as skipped).
//
// UNCLASSIFIED DIAGNOSIS. For each O1/O2/O3 violation classified "unclassified", four
// facts are recorded, each chosen because it discriminates between the three answers the task
// allows (engine bug / misreading / new post-hoc class):
//   * the message type, split E vs C. e1's detector needs a price to compare and only a 'C'
//     carries one (include/lob/oracle.hpp), so an unclassified 'E' may be an e1 the feed cannot
//     show, whereas an unclassified 'C' whose price EQUALS the resting price is genuinely not e1.
//   * the executed order's position in its level's FIFO queue, and the queue's length. O2 fires
//     when the executed order is not the front one; the position says whether the engine skipped
//     one order or many, which is the difference between a priority rule we have misread and a
//     book that has drifted out of order.
//   * whether the NEXT match-carrying message (E/C/P/Q) for the same symbol shares this
//     message's timestamp. This is the one fact the e3 detector cannot use: it compares against
//     the PREVIOUS match message with no lookahead, by design (docs/DESIGN-DECISIONS.md, section 4), so the
//     FIRST message of a multi-message match event can never be e3 however obviously it is part
//     of one. If an unclassified violation is followed by a same-nanosecond match for the same
//     symbol, then it IS inside a multi-message match event, i.e. e3's mechanism seen from its
//     first message.
//   * the gap in nanoseconds to that next match message, bucketed, so "same event" and "two
//     unrelated events a microsecond apart" can be told apart rather than assumed.
//   * what the feed LATER says about the order that was at the front of the queue -- the order
//     the matching engine skipped. e1 ("displayed at one price but ranked at another") is a
//     property of the skipped order, not of the violating message, and the only way the feed
//     ever states an order's execution price is a 'C'. So the front order's reference is watched
//     and resolved when it is next executed: a 'C' at a price DIFFERENT from the price it was
//     displayed at is e1's signature on the skipped order, which explains the violation; a 'C'
//     at the same price rules e1 out; an 'E', a cancel or a delete says nothing either way, and
//     is counted as undecidable rather than guessed at.
// All four are counts. The per-violation --trace CSV is a diagnostic written outside results/
// (data/ is gitignored); only the aggregate counts reach the JSON and the readout.
//
// Nothing here writes a price, a share count of an identified order, or a book state: the
// violation samples are message indices (PREREG.md "Publishing", D3).
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"
#include "lob/itch.hpp"
#include "lob/oracle.hpp"
#include "lob/reader.hpp"
#include "lob/swap_book.hpp"

namespace {

// End of PREREG.md's untimed prefix: 10:00:00 ET, in nanoseconds since midnight (ITCH 5.0
// timestamps are ns since midnight ET).
constexpr uint64_t kPrefixEndNs = 36000ULL * 1000000000ULL;

// First N violating indices kept per label. Bounded so a day with millions of violations still
// produces a readable, publishable artefact.
constexpr size_t kSampleCap = 50;

// First N O6 disagreement indices recorded per configuration, from the task's "stop at the first
// 10 and record their message indices". Recording stops at ten; COUNTING does not, because a
// full-day pass must still report how many disagreements there were in total (the pass
// reaches the end and reports its counts).
constexpr size_t kO6SampleCap = 10;

struct Args {
  std::string file;
  std::string out;
  std::string configs = "base";
  std::string seeds;
  std::string profile = "data/raw/profile_07302019.json";
  std::string trace;             // optional per-unclassified-violation CSV; "" = none
  std::string gate = "market";   // "market" (registered, default) or "symbol_cross"
  long long limit = -1;          // -1 = unlimited
  long long audit_every = 1000;  // 0 = no level audit
  long long hash_every = 1;      // O6: compare state hashes every Nth book message
  bool use_fast = false;
  bool use_swap = false;
};

// "base", "base,fast", "base,fast,swap", ... C-base is always replayed: it is the book the oracle
// reads from, so naming it is optional and leaving it out does not drop it.
bool parse_configs(const std::string& spec, Args& a) {
  size_t i = 0;
  while (i <= spec.size()) {
    const size_t comma = spec.find(',', i);
    const std::string tok = spec.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
    if (tok == "fast") {
      a.use_fast = true;
    } else if (tok == "swap") {
      a.use_swap = true;
    } else if (tok != "base" && !tok.empty()) {
      std::cerr << "lob_oracle: unknown config '" << tok << "' (expected base, fast or swap)\n";
      return false;
    }
    if (comma == std::string::npos) break;
    i = comma + 1;
  }
  return true;
}

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 2) return false;
  a.file = argv[1];
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--limit" && i + 1 < argc) {
      a.limit = std::stoll(argv[++i]);
    } else if (arg == "--configs" && i + 1 < argc) {
      a.configs = argv[++i];
    } else if (arg == "--seeds" && i + 1 < argc) {
      a.seeds = argv[++i];
    } else if (arg == "--audit-every" && i + 1 < argc) {
      a.audit_every = std::stoll(argv[++i]);
    } else if (arg == "--hash-every" && i + 1 < argc) {
      a.hash_every = std::stoll(argv[++i]);
    } else if (arg == "--profile" && i + 1 < argc) {
      a.profile = argv[++i];
    } else if (arg == "--trace" && i + 1 < argc) {
      a.trace = argv[++i];
    } else if (arg == "--gate" && i + 1 < argc) {
      a.gate = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      a.out = argv[++i];
    } else {
      std::cerr << "unknown arg: " << arg << "\n";
      return false;
    }
  }
  if (a.hash_every < 1) a.hash_every = 1;
  if (a.gate != "market" && a.gate != "symbol_cross") {
    std::cerr << "lob_oracle: unknown gate '" << a.gate << "' (expected market or symbol_cross)\n";
    return false;
  }
  return !a.out.empty() && parse_configs(a.configs, a);
}

// The message types book_types.hpp's apply_msg routes to an order mutation: the only ones whose
// state hash can change, so the only ones O6 is taken after.
bool is_book_msg(char type) {
  switch (type) {
    case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U':
      return true;
    default:
      return false;
  }
}

// One message, replayed into every selected configuration. Reads delegate to C-base so that O1-O5
// mean exactly what they meant before C-fast and C-swap existed; writes fan out, so all three see
// an identical call sequence and any difference in the resulting book is the engine's, not the
// harness's.
class MultiBook {
 public:
  MultiBook(bool use_fast, bool use_swap) : use_fast_(use_fast), use_swap_(use_swap) {}

  void apply(const lob::itch::Msg& m) {
    base_.apply(m);
    if (use_fast_) fast_.apply(m);
    if (use_swap_) swap_.apply(m);
  }

  std::optional<lob::OrderView> find(uint64_t ref) const { return base_.find(ref); }
  lob::LevelView best(uint16_t locate, char side) const { return base_.best(locate, side); }
  std::optional<uint64_t> front(uint16_t locate, char side, uint32_t price) const {
    return base_.front(locate, side, price);
  }
  template <class Fn>
  void for_each_order(uint16_t locate, char side, uint32_t price, Fn&& fn) const {
    base_.for_each_order(locate, side, price, std::forward<Fn>(fn));
  }
  const lob::Session& session() const { return base_.session(); }

  const lob::BaseBook& base() const { return base_; }
  lob::FastBook& fast() { return fast_; }
  const lob::FastBook& fast() const { return fast_; }
  const lob::SwapBook& swap() const { return swap_; }
  bool use_fast() const { return use_fast_; }
  bool use_swap() const { return use_swap_; }

 private:
  lob::BaseBook base_;
  lob::FastBook fast_;
  lob::SwapBook swap_;
  bool use_fast_;
  bool use_swap_;
};

// window_seeds.csv as lob_split writes it: a "locate,center,source" header, then one row per
// locate with the centre column left BLANK when the locate has no seed at all (source=none).
// A blank centre is skipped rather than seeded at price 0.
long long load_seeds(const std::string& path, lob::FastBook& fast, std::string& error) {
  std::ifstream in(path);
  if (!in) {
    error = "cannot read " + path;
    return -1;
  }
  std::string line;
  long long seeded = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line.rfind("locate", 0) == 0) continue;
    const size_t c1 = line.find(',');
    if (c1 == std::string::npos) continue;
    const size_t c2 = line.find(',', c1 + 1);
    const std::string center_s = line.substr(c1 + 1, c2 == std::string::npos ? std::string::npos
                                                                            : c2 - c1 - 1);
    if (center_s.empty()) continue;
    try {
      const long long locate = std::stoll(line.substr(0, c1));
      const long long center = std::stoll(center_s);
      if (locate < 0 || locate > 65535 || center <= 0) continue;
      fast.seed_window(uint16_t(locate), uint32_t(center));
      ++seeded;
    } catch (...) {
      continue;
    }
  }
  return seeded;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

// Same minimal reader as apps/lob_profile.cpp's --expect: a top-level {"types": {"A": n, ...}}
// object. No JSON library is an approved dependency. Kept local to this app rather than
// factored out of lob_profile, which is an accepted task and not worth re-touching for 25 lines.
std::map<std::string, long long> parse_types(const std::string& path, bool& ok) {
  std::map<std::string, long long> result;
  std::ifstream in(path);
  if (!in) {
    ok = false;
    return result;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  ok = true;
  size_t pos = text.find("\"types\"");
  if (pos == std::string::npos) pos = text.find("\"counts_per_type\"");
  if (pos == std::string::npos) return result;
  const size_t brace = text.find('{', pos);
  if (brace == std::string::npos) return result;
  const size_t end = text.find('}', brace);
  if (end == std::string::npos) return result;
  const std::string body = text.substr(brace + 1, end - brace - 1);
  size_t i = 0;
  while (i < body.size()) {
    const size_t q1 = body.find('"', i);
    if (q1 == std::string::npos) break;
    const size_t q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) break;
    const std::string key = body.substr(q1 + 1, q2 - q1 - 1);
    const size_t colon = body.find(':', q2);
    if (colon == std::string::npos) break;
    size_t numend = body.find_first_of(",}", colon + 1);
    if (numend == std::string::npos) numend = body.size();
    try {
      result[key] = std::stoll(body.substr(colon + 1, numend - colon - 1));
    } catch (...) {
    }
    i = numend + 1;
  }
  return result;
}

// --- O4 bookkeeping ------------------------------------------------------------------------
// Bounded by the data, not by the stream: this day has 17,700 'Q' and 135,573 'C' messages
// (data/raw/profile_07302019.json), so both maps together are a few megabytes. Both sides are
// accumulated and joined at EOF rather than resolved on the fly, because nothing in the spec
// guarantees whether a cross trade prints before or after the executions that make it up.
//
// TWO JOINS, because the first one turned out to be empty. The match-number join is the primary
// and is the literal reading of PREREG.md's "cross-tagged C prints". Measured on the first 40M
// messages of this day it joins NOTHING: all 8,849 opening-cross 'Q' messages have no 'C' with
// their match number, and 15,311 of the day's first 15,313 'C' messages have no 'Q' with theirs,
// so the check as written is vacuous. The (symbol, timestamp) join is therefore reported
// alongside it: a 'C' for the same symbol at the same nanosecond as the cross print. It is weaker
// still -- a coincident print need not be a cross participant -- so it is counted under its own
// keys and never merged into the match-number numbers. Both are reported; neither is chosen after
// the fact.
struct QRec {
  uint64_t shares = 0;
  uint64_t index = 0;
  uint64_t ts = 0;
  uint32_t price = 0;
  uint16_t locate = 0;
  char cross_type = 0;
};

// Key for the (symbol, timestamp) join. ITCH timestamps are ns since midnight, so they need 47
// bits at most and the locate code fits above them without collision.
inline uint64_t sym_ts_key(uint16_t locate, uint64_t ts) {
  return (uint64_t(locate) << 48) | (ts & ((uint64_t(1) << 48) - 1));
}

struct CAgg {
  uint64_t shares = 0;
  uint64_t count = 0;
  uint64_t index = 0;
  uint32_t price_min = 0xFFFFFFFFu;
  uint32_t price_max = 0;
  uint16_t locate = 0;
};

struct O4Row {
  uint64_t q = 0;
  uint64_t checked = 0;
  uint64_t price_mismatch = 0;
  uint64_t shares_exceed = 0;
  uint64_t q_without_c = 0;
  uint64_t symbol_mismatch = 0;
  // The (symbol, timestamp) join, kept separate from the match-number one above.
  uint64_t ts_checked = 0;
  uint64_t ts_price_mismatch = 0;
  uint64_t ts_shares_exceed = 0;
  uint64_t ts_q_without_c = 0;
};

// Bounded sample of violating message indices, by label ("o1/e3", "o5_over_cancel", "o4_price").
class Samples {
 public:
  void add(const std::string& label, uint64_t index) {
    std::vector<uint64_t>& v = buckets_[label];
    if (v.size() < kSampleCap) v.push_back(index);
  }
  const std::map<std::string, std::vector<uint64_t>>& buckets() const { return buckets_; }

 private:
  std::map<std::string, std::vector<uint64_t>> buckets_;
};

// --- unclassified diagnosis -----------------------------------------------------------
// Queue positions are bucketed 1, 2, 3, 4, 5, 6-10, 11+ and "ref not found at its own level"
// (slot 0, which would be an engine fault: find() said the order was there).
constexpr int kQSlots = 8;
inline int queue_slot(uint32_t pos) {
  if (pos == 0) return 0;
  if (pos <= 5) return int(pos);
  if (pos <= 10) return 6;
  return 7;
}
inline const char* queue_slot_name(int s) {
  static const char* kNames[kQSlots] = {"not_found", "1", "2", "3", "4", "5", "6-10", "11+"};
  return (s >= 0 && s < kQSlots) ? kNames[s] : "?";
}

// Gap to the NEXT match-carrying message of the same symbol: 0 ns (the same event by the feed's
// own clock), under 1 us, under 1 ms, 1 ms or more, and "no later match for this symbol at all".
constexpr int kGapSlots = 5;
inline const char* gap_slot_name(int s) {
  static const char* kNames[kGapSlots] = {"same_ns", "lt_1us", "lt_1ms", "ge_1ms", "none"};
  return (s >= 0 && s < kGapSlots) ? kNames[s] : "?";
}
inline int gap_slot(uint64_t delta_ns) {
  if (delta_ns == 0) return 0;
  if (delta_ns < 1000ULL) return 1;
  if (delta_ns < 1000000ULL) return 2;
  return 3;
}

// What the feed later said about the SKIPPED front order. "ranked_elsewhere" is e1's signature
// on that order; the rest are honest undecidables.
constexpr int kFrontSlots = 6;
inline const char* front_slot_name(int s) {
  static const char* kNames[kFrontSlots] = {"ranked_elsewhere_c",  // later 'C', price differs
                                            "same_price_c",        // later 'C', price agrees
                                            "executed_e",          // later 'E': carries no price
                                            "deleted",
                                            "replaced",
                                            "still_resting"};
  return (s >= 0 && s < kFrontSlots) ? kNames[s] : "?";
}

struct Diag {
  uint64_t total = 0;
  uint64_t type_e = 0;
  uint64_t type_c = 0;
  uint64_t type_other = 0;
  uint64_t c_price_equals_resting = 0;  // a 'C' that is genuinely not e1 (prices agree)
  uint64_t queue[kQSlots] = {};
  uint64_t gap[kGapSlots] = {};
  uint64_t front[kFrontSlots] = {};
  uint64_t front_watched = 0;    // distinct skipped front orders put under watch
  uint64_t front_violations = 0; // violations whose front order went under watch (incl. repeats)
  uint64_t queue_pos_sum = 0;
  uint64_t level_count_sum = 0;
  uint64_t by_check[lob::kClassedChecks] = {};
};

// A skipped front order, watched until the feed says something about it.
struct FrontWatch {
  uint32_t price = 0;  // the price it was DISPLAYED at when it was skipped
  uint64_t index = 0;  // the violation that put it under watch
};

// One unclassified violation waiting for the symbol's next match message, which is the lookahead
// the e3 detector deliberately does not take.
struct Pending {
  uint64_t index = 0;
  uint64_t ts = 0;
  uint32_t queue_pos = 0;
  uint32_t level_count = 0;
  uint16_t locate = 0;
  char type = 0;
  int check = 0;
};

const char* const kClassKeys[lob::kExClasses] = {"e1", "e2", "e3", "e4", "unclassified"};
const char* const kCheckKeys[lob::kClassedChecks] = {"o1", "o2", "o3"};

std::string violation_label(const lob::Violation& v) {
  std::string label = lob::check_name(v.check);
  if (v.cls != lob::ExClass::kNotClassified) {
    label += "/";
    label += lob::class_name(v.cls);
  }
  return label;
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_oracle <file> [--limit N] [--configs base,fast,swap] [--seeds <csv>]"
                 " [--hash-every N] [--audit-every N] [--profile <json>] [--trace <csv>]"
                 " [--gate market|symbol_cross] --out <json>\n";
    return 2;
  }

  lob::OracleOptions oracle_opts;
  oracle_opts.gate = (args.gate == "symbol_cross") ? lob::Gate::kSymbolCross : lob::Gate::kMarket;

  MultiBook book(args.use_fast, args.use_swap);
  lob::Oracle<MultiBook> oracle(book, oracle_opts);

  long long seeds_loaded = 0;
  std::string seeds_error;
  if (!args.seeds.empty()) {
    seeds_loaded = load_seeds(args.seeds, book.fast(), seeds_error);
    if (seeds_loaded < 0) {
      std::cerr << "lob_oracle: --seeds " << seeds_error << "\n";
      return 1;
    }
  }

  // The message currently being checked. Declared here so the violation sink -- which the oracle
  // calls from inside on_message(m), BEFORE the message is applied -- can read it; the oracle
  // itself hands the sink only counts and indices (PREREG.md publishing), which is not enough to
  // measure a queue position.
  lob::itch::Msg m;

  std::ofstream trace;
  if (!args.trace.empty()) {
    std::filesystem::path tp(args.trace);
    if (tp.has_parent_path()) {
      std::error_code ec;
      std::filesystem::create_directories(tp.parent_path(), ec);
    }
    trace.open(args.trace);
    if (!trace) {
      std::cerr << "lob_oracle: cannot open --trace file: " << args.trace << "\n";
      return 1;
    }
    // the follow-up pass adds ts: nanoseconds since midnight ET, which is a TIME, not a price, and is what the
    // follow-up pass's per-minute rule needs per violation. The trace stays under data/processed/
    // (gitignored) like every other per-violation artefact.
    trace << "index,ts,check,type,locate,queue_pos,level_count,next_match_gap_ns,next_match_type\n";
  }

  Diag diag;
  std::unordered_map<uint16_t, Pending> pending;  // per symbol, at most one at a time
  // Skipped front orders, keyed by order reference. Bounded by the number of unclassified
  // violations (1,792 on the full day), not by the stream.
  std::unordered_map<uint64_t, FrontWatch> front_watch;

  // The lookahead e3 refuses: resolve a pending violation against the symbol's next match
  // message. gap_ns < 0 means there was no later match message for that symbol in this run.
  auto resolve = [&](const Pending& p, long long gap_ns, char next_type) {
    const int gs = gap_ns < 0 ? 4 : gap_slot(uint64_t(gap_ns));
    ++diag.gap[gs];
    if (trace) {
      trace << p.index << ',' << p.ts << ',' << kCheckKeys[p.check] << ',' << p.type << ','
            << p.locate << ','
            << p.queue_pos << ',' << p.level_count << ',' << gap_ns << ','
            << (next_type ? next_type : '-') << '\n';
    }
  };

  Samples samples;
  uint64_t unknown_after_prefix = 0;
  oracle.set_sink([&](const lob::Violation& v) {
    samples.add(violation_label(v), v.index);
    if (v.check == lob::Check::kO5UnknownRef && v.ts >= kPrefixEndNs) ++unknown_after_prefix;
    if (v.cls != lob::ExClass::kUnclassified) return;
    const int ci = int(v.check);
    if (ci >= lob::kClassedChecks) return;

    ++diag.total;
    ++diag.by_check[ci];
    if (v.type == 'E') {
      ++diag.type_e;
    } else if (v.type == 'C') {
      ++diag.type_c;
    } else {
      ++diag.type_other;
    }

    // The queue position of the order this message names, in the level it is resting at. Taken
    // on the pre-apply book, which is the state Nasdaq's engine saw when it produced m.
    uint32_t qpos = 0;
    uint32_t lcount = 0;
    if (v.type == 'E' || v.type == 'C') {
      if (const std::optional<lob::OrderView> ov = book.find(m.ref)) {
        if (v.type == 'C' && m.price == ov->price) ++diag.c_price_equals_resting;
        uint32_t seen = 0;
        book.for_each_order(m.locate, ov->side, ov->price, [&](uint64_t ref, uint32_t) {
          ++seen;
          if (ref == m.ref && qpos == 0) qpos = seen;
        });
        lcount = seen;
        // The order the matching engine skipped. Watched so that what the feed later says about
        // it can decide whether it was ranked away from where it was displayed (e1).
        if (qpos > 1) {
          if (const std::optional<uint64_t> fr = book.front(m.locate, ov->side, ov->price)) {
            ++diag.front_violations;
            if (front_watch.emplace(*fr, FrontWatch{ov->price, v.index}).second) {
              ++diag.front_watched;
            }
          }
        }
      }
    }
    ++diag.queue[queue_slot(qpos)];
    diag.queue_pos_sum += qpos;
    diag.level_count_sum += lcount;

    Pending p;
    p.index = v.index;
    p.ts = v.ts;
    p.queue_pos = qpos;
    p.level_count = lcount;
    p.locate = v.locate;
    p.type = v.type;
    p.check = ci;
    const auto it = pending.find(v.locate);
    if (it == pending.end()) {
      pending.emplace(v.locate, p);
    } else {
      // Two unclassified violations for one symbol with no match message between them cannot
      // happen (the violating message IS a match message), but do not silently drop one.
      resolve(it->second, -1, 0);
      it->second = p;
    }
  });

  std::unordered_map<uint64_t, QRec> q_by_match;
  std::unordered_map<uint64_t, CAgg> c_by_match;
  // Second O4 join. Only 'C' messages go in it (135,573 on the full day), never 'E', so it stays
  // a few megabytes rather than the ~7.6M entries an execution-wide index would cost.
  std::unordered_map<uint64_t, CAgg> c_by_sym_ts;
  std::map<char, long long> counts_per_type;
  uint64_t q_duplicate_match = 0;
  uint64_t level_audits = 0;
  uint64_t level_mismatch = 0;
  // O6: per-message cross-configuration state hashes of the touched locate.
  const bool o6_on = args.use_fast || args.use_swap;
  uint64_t o6_comparisons = 0;  // (book message, configuration) pairs compared against C-base
  uint64_t o6_fast_disagree = 0;
  uint64_t o6_swap_disagree = 0;
  uint64_t fast_best_disagree = 0;
  std::vector<uint64_t> o6_fast_idx;
  std::vector<uint64_t> o6_swap_idx;
  long long n = 0;
  double secs = 0.0;

  try {
    lob::GzReader reader(args.file);
    const auto t0 = std::chrono::steady_clock::now();
    while ((args.limit < 0 || n < args.limit) && reader.next(m)) {
      ++n;
      counts_per_type[m.type]++;

      // Resolve any unclassified violation this symbol is waiting on, BEFORE this message is
      // checked (so a violating message never resolves itself). The e3 detector compares against
      // the PREVIOUS match message by design; this is the forward half of the same question.
      if (m.type == 'E' || m.type == 'C' || m.type == 'P' || m.type == 'Q') {
        const auto pit = pending.find(m.locate);
        if (pit != pending.end()) {
          const uint64_t gap = m.ts >= pit->second.ts ? m.ts - pit->second.ts : 0;
          resolve(pit->second, static_cast<long long>(gap), m.type);
          pending.erase(pit);
        }
      }

      // Has the feed said anything yet about an order the matching engine skipped? An 'X' is not
      // an answer (the order keeps resting and may still be skipped again), so it is not
      // resolved on; a 'C' is the only message that states an execution price.
      if (!front_watch.empty() &&
          (m.type == 'C' || m.type == 'E' || m.type == 'D' || m.type == 'U')) {
        const auto wit = front_watch.find(m.ref);
        if (wit != front_watch.end()) {
          int slot = 4;  // 'U': replaced, so its ranking is never stated
          if (m.type == 'C') {
            slot = (m.price != wit->second.price) ? 0 : 1;
          } else if (m.type == 'E') {
            slot = 2;
          } else if (m.type == 'D') {
            slot = 3;
          }
          ++diag.front[slot];
          front_watch.erase(wit);
        }
      }

      if (m.type == 'Q') {
        QRec rec;
        rec.shares = m.cross_shares;
        rec.index = uint64_t(n);
        rec.ts = m.ts;
        rec.price = m.price;
        rec.locate = m.locate;
        rec.cross_type = m.cross_type;
        if (!q_by_match.emplace(m.match, rec).second) ++q_duplicate_match;
      } else if (m.type == 'C') {
        for (CAgg* agg : {&c_by_match[m.match], &c_by_sym_ts[sym_ts_key(m.locate, m.ts)]}) {
          if (agg->count == 0) {
            agg->index = uint64_t(n);
            agg->locate = m.locate;
          }
          agg->count += 1;
          agg->shares += m.shares;
          agg->price_min = std::min(agg->price_min, m.price);
          agg->price_max = std::max(agg->price_max, m.price);
        }
      }

      oracle.on_message(m);

      // O6: after each message that can change the displayed book, the touched locate's state
      // hash must agree across the selected configurations. Taken on the TOUCHED symbol only --
      // a full-book hash would be the whole day's work per message -- and C-base is the
      // reference every other configuration is compared against.
      if (o6_on && is_book_msg(m.type) && n % args.hash_every == 0) {
        const uint64_t base_hash = book.base().state_hash(m.locate);
        if (args.use_fast) {
          ++o6_comparisons;
          if (book.fast().state_hash(m.locate) != base_hash) {
            ++o6_fast_disagree;
            if (o6_fast_idx.size() < kO6SampleCap) o6_fast_idx.push_back(uint64_t(n));
          }
        }
        if (args.use_swap) {
          ++o6_comparisons;
          if (book.swap().state_hash(m.locate) != base_hash) {
            ++o6_swap_disagree;
            if (o6_swap_idx.size() < kO6SampleCap) o6_swap_idx.push_back(uint64_t(n));
          }
        }
        // The best-price measurement. C-fast finds the touch by descending a two-level occupancy
        // bitmap instead of dereferencing std::map::begin(), and every check above reads C-base,
        // so without these two calls the descent would never run on real data and its cost would
        // be a claim rather than a number (best_scan_words in the JSON). Agreement with C-base's
        // touch is checked while both values are in hand: it is implied by the state hashes
        // agreeing, but it localises a bitmap fault to the mechanism instead of the whole book.
        if (args.use_fast) {
          for (char side : {'B', 'S'}) {
            const lob::LevelView fb = book.fast().best(m.locate, side);
            const lob::LevelView bb = book.base().best(m.locate, side);
            if (fb.count != bb.count || (fb.count != 0 && (fb.price != bb.price ||
                                                           fb.shares != bb.shares))) {
              ++fast_best_disagree;
            }
          }
        }
      }

      // O5 level-cache audit, deterministic so the run is reproducible: every --audit-every
      // messages, walk the touched symbol's best bid and best ask and compare the walked sum
      // against the cached aggregate. best()/for_each_order() are the only enumeration the book
      // exposes, and they are deliberately off its hot path.
      if (args.audit_every > 0 && n % args.audit_every == 0) {
        for (char side : {'B', 'S'}) {
          const lob::LevelView lv = book.best(m.locate, side);
          if (lv.count == 0) continue;
          uint64_t walked_shares = 0;
          uint32_t walked_count = 0;
          book.for_each_order(m.locate, side, lv.price, [&](uint64_t, uint32_t shares) {
            walked_shares += shares;
            ++walked_count;
          });
          ++level_audits;
          if (walked_shares != lv.shares || walked_count != lv.count) {
            ++level_mismatch;
            samples.add("o5_level_mismatch", uint64_t(n));
          }
        }
      }
    }
    const auto t1 = std::chrono::steady_clock::now();
    secs = std::chrono::duration<double>(t1 - t0).count();
    // Violations with no later match message for their symbol in this run.
    for (const auto& [locate, p] : pending) {
      (void)locate;
      resolve(p, -1, 0);
    }
    pending.clear();
    diag.front[5] += front_watch.size();  // skipped orders the feed never resolved in this run
    front_watch.clear();
    if (trace) trace.close();
  } catch (const std::exception& e) {
    std::cerr << "lob_oracle: " << e.what() << "\n";
    return 1;
  }
  const double mmsg_per_s = secs > 0 ? (double(n) / secs) / 1e6 : 0.0;

  // --- O4: join the cross prints to their executions by match number ------------------------
  O4Row o4_all;
  std::map<char, O4Row> o4_by_cross_type;
  for (const auto& [match, q] : q_by_match) {
    O4Row& byct = o4_by_cross_type[q.cross_type];
    ++o4_all.q;
    ++byct.q;
    // The (symbol, timestamp) join, independent of the match-number one below.
    const auto ts_it = c_by_sym_ts.find(sym_ts_key(q.locate, q.ts));
    if (ts_it == c_by_sym_ts.end()) {
      ++o4_all.ts_q_without_c;
      ++byct.ts_q_without_c;
    } else {
      const CAgg& tc = ts_it->second;
      ++o4_all.ts_checked;
      ++byct.ts_checked;
      if (tc.price_min != q.price || tc.price_max != q.price) {
        ++o4_all.ts_price_mismatch;
        ++byct.ts_price_mismatch;
        samples.add("o4_ts_price", tc.index);
      }
      if (tc.shares > q.shares) {
        ++o4_all.ts_shares_exceed;
        ++byct.ts_shares_exceed;
        samples.add("o4_ts_shares", tc.index);
      }
    }

    const auto it = c_by_match.find(match);
    if (it == c_by_match.end()) {
      ++o4_all.q_without_c;
      ++byct.q_without_c;
      continue;
    }
    const CAgg& c = it->second;
    ++o4_all.checked;
    ++byct.checked;
    if (c.locate != q.locate) {
      ++o4_all.symbol_mismatch;
      ++byct.symbol_mismatch;
      samples.add("o4_symbol_mismatch", c.index);
    }
    if (c.price_min != q.price || c.price_max != q.price) {
      ++o4_all.price_mismatch;
      ++byct.price_mismatch;
      samples.add("o4_price", c.index);
    }
    if (c.shares > q.shares) {
      ++o4_all.shares_exceed;
      ++byct.shares_exceed;
      samples.add("o4_shares", c.index);
    }
  }
  uint64_t c_without_q = 0;
  for (const auto& [match, c] : c_by_match) {
    (void)c;
    if (q_by_match.find(match) == q_by_match.end()) ++c_without_q;
  }

  // --- O5: per-type counts against the committed day profile --------------------------------
  bool profile_compared = false;
  std::string profile_skip_reason;
  std::vector<std::string> profile_mismatched_types;
  if (args.limit >= 0) {
    profile_skip_reason = "limited run: the pass stops mid-day, so a per-type comparison is meaningless";
  } else if (args.profile.empty()) {
    profile_skip_reason = "no --profile given";
  } else {
    bool ok = false;
    const std::map<std::string, long long> expected = parse_types(args.profile, ok);
    if (!ok) {
      profile_skip_reason = "cannot read --profile " + args.profile;
    } else if (expected.empty()) {
      profile_skip_reason = "no \"types\" object in " + args.profile;
    } else {
      profile_compared = true;
      for (const auto& [type_str, want] : expected) {
        if (type_str.size() != 1) continue;
        const auto it = counts_per_type.find(type_str[0]);
        const long long got = (it == counts_per_type.end()) ? 0 : it->second;
        if (got != want) profile_mismatched_types.push_back(type_str);
      }
    }
  }

  const lob::OracleCounts& c = oracle.counts();

  std::filesystem::path out_path(args.out);
  if (out_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
  }
  // Atomic: a killed run (the WSL VM has restarted under memory pressure) must never leave a
  // half-written JSON that a later check would accept as complete. Written to <out>.tmp
  // and renamed only once every byte is on disk.
  const std::filesystem::path tmp_path = out_path.string() + ".tmp";
  std::ofstream out(tmp_path);
  if (!out) {
    std::cerr << "lob_oracle: cannot open --out file: " << tmp_path.string() << "\n";
    return 1;
  }

  out << "{\n";
  out << "  \"app\": \"lob_oracle\",\n";
  out << "  \"file\": \"" << json_escape(args.file) << "\",\n";
  out << "  \"configs\": \"" << json_escape(args.configs) << "\",\n";
  out << "  \"gate\": \"" << lob::gate_name(oracle.options().gate) << "\",\n";
  // Locates that reached 10:00:00 ET with no opening cross of their own, under --gate
  // symbol_cross; always 0 under the registered gate, which has no fallback.
  out << "  \"symbol_cross_fallback_locates\": " << c.symbol_cross_fallback_locates << ",\n";
  out << "  \"limit\": " << (args.limit < 0 ? "null" : std::to_string(args.limit)) << ",\n";
  out << "  \"audit_every\": " << args.audit_every << ",\n";
  out << "  \"messages\": " << n << ",\n";
  out << "  \"seconds\": " << secs << ",\n";
  out << "  \"mmsg_per_s\": " << mmsg_per_s << ",\n";
  out << "  \"coverage\": {\n";
  out << "    \"continuous_messages\": " << c.continuous_messages << ",\n";
  out << "    \"checked_exec\": " << c.checked_exec << ",\n";
  out << "    \"checked_cross\": " << c.checked_cross << ",\n";
  out << "    \"level_audits\": " << level_audits << ",\n";
  out << "    \"o4_q_messages\": " << o4_all.q << ",\n";
  out << "    \"o4_checked\": " << o4_all.checked << ",\n";
  out << "    \"o4_ts_checked\": " << o4_all.ts_checked << "\n";
  out << "  },\n";
  out << "  \"checks\": {\n";
  out << "    \"o1\": " << c.o1 << ",\n";
  out << "    \"o2\": " << c.o2 << ",\n";
  out << "    \"o3\": " << c.o3 << ",\n";
  out << "    \"o3_crossed\": " << c.o3_crossed << ",\n";
  out << "    \"o3_locked\": " << c.o3_locked << ",\n";
  out << "    \"o3_messages_while_crossed\": " << c.o3_messages_while_crossed << ",\n";
  out << "    \"o3_crossed_ns_total\": " << c.o3_crossed_ns_total << ",\n";
  out << "    \"o3_crossed_ns_max\": " << c.o3_crossed_ns_max << ",\n";
  out << "    \"o4_price_mismatch\": " << o4_all.price_mismatch << ",\n";
  out << "    \"o4_shares_exceed\": " << o4_all.shares_exceed << ",\n";
  out << "    \"o4_symbol_mismatch\": " << o4_all.symbol_mismatch << ",\n";
  out << "    \"o4_q_without_c\": " << o4_all.q_without_c << ",\n";
  out << "    \"o4_c_without_q\": " << c_without_q << ",\n";
  out << "    \"o4_q_duplicate_match\": " << q_duplicate_match << ",\n";
  out << "    \"o4_ts_price_mismatch\": " << o4_all.ts_price_mismatch << ",\n";
  out << "    \"o4_ts_shares_exceed\": " << o4_all.ts_shares_exceed << ",\n";
  out << "    \"o4_ts_q_without_c\": " << o4_all.ts_q_without_c << ",\n";
  out << "    \"o5_unknown_ref\": " << c.o5_unknown_ref << ",\n";
  out << "    \"o5_unknown_ref_after_prefix\": " << unknown_after_prefix << ",\n";
  out << "    \"o5_ref_reuse\": " << c.o5_ref_reuse << ",\n";
  out << "    \"o5_over_cancel\": " << c.o5_over_cancel << ",\n";
  out << "    \"o5_over_cancel_shares\": " << c.o5_over_cancel_shares << ",\n";
  out << "    \"o5_level_mismatch\": " << level_mismatch << ",\n";
  out << "    \"o6_disagreements\": " << (o6_fast_disagree + o6_swap_disagree) << "\n";
  out << "  },\n";
  out << "  \"o6\": {\n";
  out << "    \"enabled\": " << (o6_on ? "true" : "false") << ",\n";
  out << "    \"hash_every\": " << args.hash_every << ",\n";
  out << "    \"reference\": \"base\",\n";
  out << "    \"comparisons\": " << o6_comparisons << ",\n";
  out << "    \"fast_disagreements\": " << o6_fast_disagree << ",\n";
  out << "    \"swap_disagreements\": " << o6_swap_disagree << ",\n";
  out << "    \"fast_first_indices\": [";
  for (size_t i = 0; i < o6_fast_idx.size(); ++i) out << (i ? ", " : "") << o6_fast_idx[i];
  out << "],\n";
  out << "    \"swap_first_indices\": [";
  for (size_t i = 0; i < o6_swap_idx.size(); ++i) out << (i ? ", " : "") << o6_swap_idx[i];
  out << "]\n";
  out << "  },\n";
  out << "  \"fast_window\": {\n";
  out << "    \"enabled\": " << (args.use_fast ? "true" : "false") << ",\n";
  out << "    \"seeds_path\": \"" << json_escape(args.seeds) << "\",\n";
  out << "    \"seeds_loaded\": " << seeds_loaded << ",\n";
  out << "    \"seeded_symbols\": " << book.fast().seeded_symbols() << ",\n";
  out << "    \"window_slots\": " << book.fast().window_slots() << ",\n";
  out << "    \"window_bytes\": " << book.fast().window_bytes() << ",\n";
  out << "    \"overflow_levels_at_end\": " << book.fast().overflow_levels() << ",\n";
  out << "    \"level_ops\": " << book.fast().level_ops() << ",\n";
  out << "    \"overflow_ops\": " << book.fast().overflow_ops() << ",\n";
  out << "    \"unseeded_ops\": " << book.fast().unseeded_ops() << ",\n";
  out << "    \"overflow_share\": "
      << (book.fast().level_ops()
              ? double(book.fast().overflow_ops()) / double(book.fast().level_ops())
              : 0.0)
      << ",\n";
  {
    // E-P4 asks whether the window is wide enough, so the symbols that have no window at all are
    // taken out of both the numerator and the denominator here and reported separately above.
    const double seeded_ops = double(book.fast().level_ops() - book.fast().unseeded_ops());
    out << "    \"overflow_share_seeded_only\": "
        << (seeded_ops > 0 ? double(book.fast().overflow_ops() - book.fast().unseeded_ops()) /
                                 seeded_ops
                           : 0.0)
        << ",\n";
  }
  out << "    \"best_disagreements\": " << fast_best_disagree << ",\n";
  out << "    \"best_queries\": " << book.fast().best_queries() << ",\n";
  out << "    \"best_window_queries\": " << book.fast().best_window_queries() << ",\n";
  out << "    \"best_scan_words\": " << book.fast().best_scan_words() << ",\n";
  out << "    \"best_scan_words_max\": " << book.fast().best_scan_words_max() << ",\n";
  out << "    \"best_scan_words_mean\": "
      << (book.fast().best_window_queries()
              ? double(book.fast().best_scan_words()) / double(book.fast().best_window_queries())
              : 0.0)
      << "\n";
  out << "  },\n";
  out << "  \"o5_unknown_by_type\": {";
  for (int i = 0; i < 6; ++i) {
    if (i != 0) out << ", ";
    out << "\"" << lob::unknown_slot_name(i) << "\": " << c.o5_unknown_by_type[i];
  }
  out << "},\n";
  out << "  \"classes\": {\n";
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) {
    out << "    \"" << kCheckKeys[ci] << "\": {";
    for (int ei = 0; ei < lob::kExClasses; ++ei) {
      if (ei != 0) out << ", ";
      out << "\"" << kClassKeys[ei] << "\": " << c.cls[ci][ei];
    }
    out << "}" << (ci + 1 < lob::kClassedChecks ? "," : "") << "\n";
  }
  out << "  },\n";
  out << "  \"unclassified_diagnosis\": {\n";
  out << "    \"comment\": \"Facts measured for every O1/O2/O3 violation that no frozen class"
         " explains. next_match_gap_ns is the gap to the symbol's NEXT match-carrying message"
         " (E/C/P/Q) -- the lookahead the e3 detector deliberately does not take -- so"
         " 'same_ns' means the violating message sits inside a multi-message match event and is"
         " e3's mechanism seen from its first message.\",\n";
  out << "    \"total\": " << diag.total << ",\n";
  out << "    \"by_check\": {";
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) {
    if (ci != 0) out << ", ";
    out << "\"" << kCheckKeys[ci] << "\": " << diag.by_check[ci];
  }
  out << "},\n";
  out << "    \"by_type\": {\"E\": " << diag.type_e << ", \"C\": " << diag.type_c
      << ", \"other\": " << diag.type_other << "},\n";
  out << "    \"c_price_equals_resting\": " << diag.c_price_equals_resting << ",\n";
  out << "    \"queue_position\": {";
  for (int qi = 0; qi < kQSlots; ++qi) {
    if (qi != 0) out << ", ";
    out << "\"" << queue_slot_name(qi) << "\": " << diag.queue[qi];
  }
  out << "},\n";
  out << "    \"queue_pos_sum\": " << diag.queue_pos_sum << ",\n";
  out << "    \"level_count_sum\": " << diag.level_count_sum << ",\n";
  out << "    \"next_match_gap_ns\": {";
  for (int gi = 0; gi < kGapSlots; ++gi) {
    if (gi != 0) out << ", ";
    out << "\"" << gap_slot_name(gi) << "\": " << diag.gap[gi];
  }
  out << "},\n";
  out << "    \"skipped_front_order\": {";
  for (int fi = 0; fi < kFrontSlots; ++fi) {
    if (fi != 0) out << ", ";
    out << "\"" << front_slot_name(fi) << "\": " << diag.front[fi];
  }
  out << "},\n";
  out << "    \"skipped_front_watched\": " << diag.front_watched << ",\n";
  out << "    \"skipped_front_violations\": " << diag.front_violations << ",\n";
  out << "    \"trace_path\": \"" << json_escape(args.trace) << "\"\n";
  out << "  },\n";
  out << "  \"post_hoc\": {\n";
  out << "    \"comment\": \"not a frozen class: unclassified O1/O2/O3 violations within 1 s of"
         " the symbol's FIRST H 'T' of the day (the open, not a halt resume)\",\n";
  out << "    \"open_second\": {";
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) {
    if (ci != 0) out << ", ";
    out << "\"" << kCheckKeys[ci] << "\": " << c.post_hoc_open_second[ci];
  }
  out << "},\n";
  out << "    \"open_second_comment\": \"anchored to a pre-market event, so 0 by construction:"
         " every symbol's H messages arrive hours before S 'Q', so this window cannot overlap the"
         " continuous gate. Kept as measured; open_cross below is the re-anchored counter.\",\n";
  out << "    \"open_cross\": {";
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) {
    if (ci != 0) out << ", ";
    out << "\"" << kCheckKeys[ci] << "\": " << c.post_hoc_open_cross[ci];
  }
  out << "},\n";
  out << "    \"open_cross_comment\": \"POST-HOC (follow-up pass):"
         " unclassified O1/O2/O3 violations within 1 s AFTER the"
         " locate's own opening cross (a 'Q' with cross type 'O', zero-share or not). Reported"
         " beside open_second, never instead of it.\"\n";
  out << "  },\n";
  out << "  \"by_minute\": {\n";
  out << "    \"comment\": \"POST-HOC (follow-up pass): bin k ="
         " floor((ts - 09:30:00 ET) / 60 s), k in 0..389. gated_exec counts E/C with a live ref"
         " inside the gate this run used; o2_unclassified and o2_e3 are O2 violations by class."
         " outside_gated_exec holds gated executions outside the 390 bins, so the three arrays"
         " plus it reconcile against coverage.checked_exec.\",\n";
  out << "    \"bins\": " << lob::kMinuteBins << ",\n";
  out << "    \"bin_0_starts_et\": \"09:30:00\",\n";
  out << "    \"outside_gated_exec\": " << c.by_minute_outside_gated_exec << ",\n";
  {
    struct MinuteSeries {
      const char* key;
      const uint64_t* data;
    };
    const MinuteSeries series[3] = {{"gated_exec", c.by_minute_gated_exec},
                                    {"o2_unclassified", c.by_minute_o2_unclassified},
                                    {"o2_e3", c.by_minute_o2_e3}};
    for (int si = 0; si < 3; ++si) {
      out << "    \"" << series[si].key << "\": [";
      for (int k = 0; k < lob::kMinuteBins; ++k) {
        if (k != 0) out << ", ";
        out << series[si].data[k];
      }
      out << "]" << (si < 2 ? "," : "") << "\n";
    }
  }
  out << "  },\n";
  // --- Follow-up pass (M2 and M5) -------------------------------------------------------------
  // Both measurements are additive and are reported under one clearly post-hoc key, never merged
  // into "checks" or "classes": the registered O2 count and its class split are above, unchanged.
  // Only counts and plain shares of them are written -- the branch each share falls in is rule
  // 5.2's call, which the follow-up oracle readout makes, not this app's.
  out << "  \"post_hoc_fixpass\": {\n";
  out << "    \"comment\": \"POST-HOC (follow-up pass). o2_e_only"
         " re-counts O2 over 'E' executions alone, because the e1 detector needs an execution price"
         " and only a 'C' carries one, so e1 explains most registered O2 violations by definition"
         " (finding M2). uborn reports where the orders involved came from: bit 0 of the order"
         " record says the order was created by a 'U' replace (finding M5). Nothing here changes a"
         " registered count.\",\n";
  out << "    \"o2_e_only\": {\n";
  {
    uint64_t e_violations = 0;
    for (int ei = 0; ei < lob::kExClasses; ++ei) e_violations += c.o2_e_violations[ei];
    out << "      \"checked\": " << c.o2_e_checked << ",\n";
    out << "      \"violations\": " << e_violations << ",\n";
    out << "      \"rate\": "
        << (c.o2_e_checked ? double(e_violations) / double(c.o2_e_checked) : 0.0) << ",\n";
    out << "      \"classes\": {";
    for (int ei = 0; ei < lob::kExClasses; ++ei) {
      if (ei != 0) out << ", ";
      out << "\"" << kClassKeys[ei] << "\": " << c.o2_e_violations[ei];
    }
    out << "},\n";
    out << "      \"e1_note\": \"e1 cannot fire on an 'E': its detector is a 'C' whose execution"
           " price differs from the resting order's display price, and an 'E' carries no price."
           " The 0 above is by construction, and the O2 test is not defined for a"
           " price-to-comply 'C'.\"\n";
  }
  out << "    },\n";
  const uint64_t o2_unclassified =
      c.cls[int(lob::Check::kO2)][int(lob::ExClass::kUnclassified)];
  out << "    \"uborn\": {\n";
  out << "      \"checked_exec\": " << c.uborn_checked_exec << ",\n";
  out << "      \"checked_exec_denom\": " << c.checked_exec << ",\n";
  out << "      \"unclassified_exec\": " << c.uborn_unclassified_exec << ",\n";
  out << "      \"unclassified_exec_denom\": " << o2_unclassified << ",\n";
  out << "      \"skipped_front\": " << c.uborn_skipped_front << ",\n";
  out << "      \"skipped_front_denom\": " << c.uborn_skipped_front_denom << ",\n";
  out << "      \"base_rate\": "
      << (c.checked_exec ? double(c.uborn_checked_exec) / double(c.checked_exec) : 0.0) << ",\n";
  out << "      \"unclassified_rate\": "
      << (o2_unclassified ? double(c.uborn_unclassified_exec) / double(o2_unclassified) : 0.0)
      << ",\n";
  out << "      \"skipped_front_rate\": "
      << (c.uborn_skipped_front_denom
              ? double(c.uborn_skipped_front) / double(c.uborn_skipped_front_denom)
              : 0.0)
      << ",\n";
  out << "      \"denominator_note\": \"checked_exec_denom is every gated execution with a live"
         " ref; unclassified_exec_denom is the unclassified O2 count from classes.o2 above;"
         " skipped_front_denom counts the unclassified O2 violations that had a front order to"
         " look at.\"\n";
  out << "    }\n";
  out << "  },\n";
  out << "  \"profile_check\": {\n";
  out << "    \"path\": \"" << json_escape(args.profile) << "\",\n";
  out << "    \"compared\": " << (profile_compared ? "true" : "false") << ",\n";
  out << "    \"skip_reason\": \"" << json_escape(profile_skip_reason) << "\",\n";
  out << "    \"mismatched_types\": [";
  for (size_t i = 0; i < profile_mismatched_types.size(); ++i) {
    if (i != 0) out << ", ";
    out << "\"" << json_escape(profile_mismatched_types[i]) << "\"";
  }
  out << "]\n";
  out << "  },\n";
  out << "  \"counts_per_type\": {";
  {
    bool first = true;
    for (const auto& [type, count] : counts_per_type) {
      if (!first) out << ", ";
      first = false;
      out << "\"" << type << "\": " << count;
    }
  }
  out << "},\n";
  out << "  \"o4_by_cross_type\": {\n";
  {
    size_t left = o4_by_cross_type.size();
    for (const auto& [ct, row] : o4_by_cross_type) {
      out << "    \"" << (ct == 0 ? ' ' : ct) << "\": {\"q\": " << row.q
          << ", \"checked\": " << row.checked << ", \"price_mismatch\": " << row.price_mismatch
          << ", \"shares_exceed\": " << row.shares_exceed << ", \"q_without_c\": "
          << row.q_without_c << ", \"symbol_mismatch\": " << row.symbol_mismatch
          << ", \"ts_checked\": " << row.ts_checked
          << ", \"ts_price_mismatch\": " << row.ts_price_mismatch
          << ", \"ts_shares_exceed\": " << row.ts_shares_exceed
          << ", \"ts_q_without_c\": " << row.ts_q_without_c << "}"
          << (--left ? "," : "") << "\n";
    }
  }
  out << "  },\n";
  out << "  \"violation_index_sample\": {\n";
  {
    size_t left = samples.buckets().size();
    for (const auto& [label, idxs] : samples.buckets()) {
      out << "    \"" << json_escape(label) << "\": [";
      for (size_t i = 0; i < idxs.size(); ++i) {
        if (i != 0) out << ", ";
        out << idxs[i];
      }
      out << "]" << (--left ? "," : "") << "\n";
    }
  }
  out << "  },\n";
  out << "  \"notes\": [\n";
  out << "    \"O1/O2/O3 are gated to continuous trading (after S 'Q', before S 'M', locate"
         " state 'T'); O4 and O5 are not.\",\n";
  out << "    \"O3 counts episodes: one per transition into a crossed or locked displayed book,"
         " with the messages and event-time nanoseconds spent crossed reported alongside.\",\n";
  out << "    \"O4 is weak by construction: the feed carries no cross tag on an execution. The"
         " primary join is 'a C whose match number is a Q's match number'; measured on the first"
         " 40M messages of this day it joins nothing at all, so a second, weaker join on (symbol,"
         " timestamp) is reported under the o4_ts_* keys. Neither is merged into the other.\",\n";
  out << "    \"O6 compares the TOUCHED locate's state hash after every message that can change"
         " the displayed book, against C-base as the reference. All configurations are driven"
         " through the same Oracle, so they see an identical call sequence; only the level"
         " container and the order index differ.\",\n";
  out << "    \"fast_window reports PREREG.md's 'overflow rate and memory per configuration':"
         " level_ops counts every touch of a level aggregate (add/execute/cancel/delete = 1,"
         " replace = 2) and overflow_ops is the subset with no window slot.\",\n";
  out << "    \"Violation samples are message indices, never contents (PREREG.md"
         " publishing).\",\n";
  out << "    \"POST-HOC (follow-up pass): --gate symbol_cross"
         " narrows the gate to messages at or after each locate's own opening cross ('Q', cross"
         " type 'O'); a locate with no such cross by 10:00:00 ET falls back to the registered"
         " market gate and is counted in symbol_cross_fallback_locates. It never opens a symbol"
         " the registered gate keeps shut, it is reported as its own run, and the registered"
         " verdicts stay as measured under --gate market.\",\n";
  out << "    \"POST-HOC (follow-up pass): post_hoc_fixpass holds"
         " O2 counted over 'E' executions alone (finding M2) and the 'born from a U replace' share"
         " of the orders involved (finding M5). Both sit beside the registered O2 count and its"
         " class split, never in place of them.\",\n";
  out << "    \"WSL2 laptop, shared with other jobs: development numbers, not the headline.\"\n";
  out << "  ]\n";
  out << "}\n";
  out.close();
  if (!out) {
    std::cerr << "lob_oracle: failed writing " << tmp_path.string() << "\n";
    return 1;
  }
  {
    std::error_code ec;
    std::filesystem::rename(tmp_path, out_path, ec);
    if (ec) {
      std::cerr << "lob_oracle: cannot rename " << tmp_path.string() << " to " << args.out << ": "
                << ec.message() << "\n";
      return 1;
    }
  }

  uint64_t unclassified = 0;
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) unclassified += c.cls[ci][4];
  uint64_t open_cross_total = 0;
  for (int ci = 0; ci < lob::kClassedChecks; ++ci) open_cross_total += c.post_hoc_open_cross[ci];
  uint64_t o2_e_violations_total = 0;
  for (int ei = 0; ei < lob::kExClasses; ++ei) o2_e_violations_total += c.o2_e_violations[ei];
  std::cout << "gate=" << lob::gate_name(oracle.options().gate)
            << " messages=" << n << " checked_exec=" << c.checked_exec << " o1=" << c.o1
            << " o2=" << c.o2 << " o3=" << c.o3 << " o4_checked=" << o4_all.checked
            << " o4_ts_checked=" << o4_all.ts_checked
            << " o5_unknown=" << c.o5_unknown_ref << " o5_reuse=" << c.o5_ref_reuse
            << " o5_over_cancel=" << c.o5_over_cancel << " o5_level_mismatch=" << level_mismatch
            << " unclassified=" << unclassified
            << " o2_e_checked=" << c.o2_e_checked
            << " o2_e=" << o2_e_violations_total
            << " uborn_exec=" << c.uborn_checked_exec
            << " uborn_uncl=" << c.uborn_unclassified_exec
            << " uborn_front=" << c.uborn_skipped_front
            << " open_cross=" << open_cross_total
            << " symcross_fallback_locates=" << c.symbol_cross_fallback_locates
            << " uncl_next_match_same_ns=" << diag.gap[0]
            << " o6_comparisons=" << o6_comparisons
            << " o6_disagreements=" << (o6_fast_disagree + o6_swap_disagree)
            << " overflow_ops=" << book.fast().overflow_ops()
            << " mmsg_per_s=" << mmsg_per_s << "\n";

  // Violations are findings, not failures: a full-day pass must reach the end and report its
  // counts (PREREG.md publishes the unexplained share as found), so the exit code reports only
  // whether the run itself worked.
  return 0;
}
