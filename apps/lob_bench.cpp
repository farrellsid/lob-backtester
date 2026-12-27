// lob_bench --config base|fast|swap|winstd --prefix <f> --slice <f> [--seeds <csv>]
//           --mode throughput|latency [--limit N] [--top-symbols N] [--bbo [--bbo-sink <path>]]
//           --out <json>
//
// --bbo (the follow-up pass, finding M3) adds a consumer-style top-of-book read -- best bid and
// best offer of the message's own symbol -- after every A F E C X D U, INSIDE the timed region of
// both modes. Without it the timed loop is byte for byte what the registered benchmark run measured (the "update-only" arms
// of rule 5.3), because the read is behind `if constexpr` on a template parameter rather than behind
// a runtime flag: the registered workload must not gain so much as a predictable branch. The read
// itself is include/lob/bench_touch.hpp, so one function serves all four arms and
// tests/unit/test_bench_bbo.cpp can pin that they fold identical sinks without a 4 GB input.
//
// THE FOUR ARMS (the `winstd` one added by the follow-up pass, finding M4) are the 2x2 of
// PREREG.md E-P2's two changes: `base` = std::map levels + std::unordered_map index, `swap` =
// std::map levels + OpenIndex, `winstd` = window levels + std::unordered_map index, `fast` = window
// levels + OpenIndex. Each is one type argument away from its neighbours (base_book.hpp,
// fast_book.hpp), so the index share can be measured in BOTH orders and the interaction between the
// two changes becomes a number instead of a residual. `winstd` takes --seeds exactly as `fast`
// does: it is the same window, so an unseeded run would compare a window book with no window.
//
// M1 (plan §3), the timing harness PREREG.md's E-P1..E-P4 are measured with. ONE configuration
// per process, because PREREG.md's timing hygiene says "each run is a fresh process": three books
// in one process would share an allocator, a page cache and a branch predictor, and whichever ran
// second would be measured on a machine the first one had already warmed. analysis/bench.py is
// what runs the rounds, interleaves the configurations in a seeded random order and does the
// statistics; this app measures exactly one (config, mode) pair and writes the numbers.
//
// WHAT THE CLOCK COVERS. Both files are read into RAM first, so no file or gzip work happens
// inside a timed region (that is the whole reason lob_split exists and why this is the one app
// allowed to hold its input in RAM). The prefix -- start of file to 10:00:00 ET -- is then
// replayed UNTIMED, so the timed slice runs against a real, populated book rather than an empty
// one. The clock then covers the 10:00:00-11:00:00 slice: for each message, itch::decode followed
// by book.apply. Decoding is inside the timed region because all three configurations share one
// byte-identical decoder, so it is a constant added to every arm: it cannot change E-P1's
// direction, and it cancels exactly out of E-P2's (base - swap) / (base - fast) share, which is a
// ratio of differences. It does dilute the headline speedup ratio, so throughput mode also times
// a separate decode-only pass over the same slice AFTERWARDS (never inside the timed region) and
// reports it, which turns that dilution into a measured number instead of a caveat.
//
// THROUGHPUT MODE carries no instrumentation beyond one steady_clock reading at each end of the
// slice (PREREG.md: "throughput runs are separate and carry no instrumentation").
//
// LATENCY MODE times a precomputed, sorted, seeded 1/256 index list with rdtscp, giving about
// 184,000 samples on the full slice, which is what makes a p99.9 defensible. The sample list is
// stratified (one uniformly-chosen index per block of 256) so coverage is even across the hour and
// the list is sorted by construction. The TSC frequency is measured against steady_clock and
// logged, as is the timer's own overhead (back-to-back reads with nothing between them), because
// an rdtscp pair costs tens of cycles against a per-message cost of a few hundred. Percentiles are
// reported RAW -- the overhead is published beside them, never subtracted. Each sample's message
// type is recorded too (M6), so the percentiles are also reported PER TYPE: an aggregate p99
// over an 'A' that allocates a slot and a 'D' that may erase a level cannot say which operation the
// tail belongs to. The type is pushed after the second rdtscp, so it is outside every measured pair,
// and the vector is reserved before the clock starts so no allocation happens inside the region.
//
// Nothing here writes a price, a share count or a book state. The per-symbol block is
// (ticker, level operations, overflow operations): counts only, per PREREG.md "Publishing".
//
// --PERF-CTL / --PERF-ACK (the follow-up pass, finding M4/m2). With both given, the app writes
// "enable" to the control fifo and waits for its ack immediately before the timed slice (both
// modes), and "disable" with another wait immediately after -- bracketing the SAME region the
// steady_clock/rdtscp numbers above already bracket, nothing more. This is what lets Narval run
// `perf stat --delay=-1 --control fifo:ctl,ack -- lob_bench --perf-ctl ctl --perf-ack ack ...`
// (narval/bench.sbatch) and get hardware counters for the timed slice only, instead of for load +
// the prefix replay + the slice + the post-slice decode-only pass, which is what a plain
// `perf stat -- lob_bench ...` measured before this task. The protocol itself is
// include/lob/perf_ctl.hpp, so it is testable without a real perf process
// (tests/unit/test_perf_ctl.cpp). Without --perf-ctl, PerfCtl::active() is false and
// perf_ctl_enable/disable are no-ops: nothing is written anywhere, same as every run before this
// task.
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#include "lob/base_book.hpp"
#include "lob/bench_touch.hpp"
#include "lob/fast_book.hpp"
#include "lob/itch.hpp"
#include "lob/perf_ctl.hpp"
#include "lob/swap_book.hpp"
#include "lob/winstd_book.hpp"

namespace {

// True for the two arms whose price levels live in the flat window (C-fast and winstd), which are
// the two that take --seeds and the two that have window/overflow counters to report. Written
// against the class template rather than against a list of aliases so a fifth index cannot be
// added later and silently report `"applicable": false`.
template <class B>
struct IsWindowBook : std::false_type {};
template <class I>
struct IsWindowBook<lob::FastBookT<I>> : std::true_type {};

// Every 256th message is sampled in latency mode (PREREG.md "a precomputed, sorted, seeded 1/256
// index list"). The seed is a fixed constant and NOT a command-line flag: every configuration in
// every round must time the same set of messages or the per-message comparison between them is
// between two different workloads. It is reported in the JSON so a run is reproducible from its
// own artefact.
constexpr uint64_t kSampleStride = 256;
constexpr uint64_t kSampleSeed = 0x6C6F625F62656E63ULL;  // "lob_benc"

// Calibration sizes. 200 ms against steady_clock pins the TSC frequency to well under 0.1 %, and
// 20,001 back-to-back reads give a stable median for the timer's own cost.
constexpr int kTscCalibrationMs = 200;
constexpr int kTimerOverheadReps = 20001;

// libstdc++'s _Rb_tree_node_base on x86-64: a colour enum padded to 8, then parent, left and right.
// Used only for the labelled map-node ESTIMATE in the memory block (m1); nothing is measured from
// it, and the per-node figure is published beside the total so a reader can redo the arithmetic.
constexpr size_t kMapNodeHeaderBytes = 32;

// The directory the BBO sink is allowed to be written under. The sink is a fold over every
// top-of-book read of the day (bench_touch.hpp), which makes it derived from prices, so the Nasdaq
// data rule puts it with the per-violation traces: data/processed/ is gitignored and on E:. The app
// refuses any other destination rather than trusting each caller to remember, because a sink written
// into results/ would be a publishing mistake no test downstream would catch.
constexpr const char* kSinkDir = "data/processed/";

struct Args {
  std::string config;
  std::string mode;
  std::string prefix;
  std::string slice;
  std::string seeds;
  std::string out;
  std::string bbo_sink;
  std::string perf_ctl;
  std::string perf_ack;
  bool bbo = false;
  long long limit = -1;          // -1 = unlimited; caps messages read from EACH file
  long long top_symbols = 1000;  // per-symbol overflow rows kept (0 = all)
};

bool parse_args(int argc, char** argv, Args& a) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      a.config = argv[++i];
    } else if (arg == "--bbo") {
      a.bbo = true;
    } else if (arg == "--bbo-sink" && i + 1 < argc) {
      a.bbo_sink = argv[++i];
    } else if (arg == "--perf-ctl" && i + 1 < argc) {
      a.perf_ctl = argv[++i];
    } else if (arg == "--perf-ack" && i + 1 < argc) {
      a.perf_ack = argv[++i];
    } else if (arg == "--mode" && i + 1 < argc) {
      a.mode = argv[++i];
    } else if (arg == "--prefix" && i + 1 < argc) {
      a.prefix = argv[++i];
    } else if (arg == "--slice" && i + 1 < argc) {
      a.slice = argv[++i];
    } else if (arg == "--seeds" && i + 1 < argc) {
      a.seeds = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      a.out = argv[++i];
    } else if (arg == "--limit" && i + 1 < argc) {
      a.limit = std::stoll(argv[++i]);
    } else if (arg == "--top-symbols" && i + 1 < argc) {
      a.top_symbols = std::stoll(argv[++i]);
    } else {
      std::cerr << "unknown arg: " << arg << "\n";
      return false;
    }
  }
  if (a.config != "base" && a.config != "fast" && a.config != "swap" && a.config != "winstd") {
    std::cerr << "lob_bench: --config must be base, fast, swap or winstd\n";
    return false;
  }
  if (a.mode != "throughput" && a.mode != "latency") {
    std::cerr << "lob_bench: --mode must be throughput or latency\n";
    return false;
  }
  if (!a.bbo_sink.empty() && !a.bbo) {
    std::cerr << "lob_bench: --bbo-sink needs --bbo (there is no sink without the read)\n";
    return false;
  }
  if (!a.bbo_sink.empty() && a.bbo_sink.rfind(kSinkDir, 0) != 0) {
    std::cerr << "lob_bench: --bbo-sink must be a path under " << kSinkDir
              << " (it is derived from prices; see the data rule)\n";
    return false;
  }
  if (a.perf_ctl.empty() != a.perf_ack.empty()) {
    std::cerr << "lob_bench: --perf-ctl and --perf-ack must be given together\n";
    return false;
  }
  return !a.prefix.empty() && !a.slice.empty() && !a.out.empty();
}

// mkdir -p for the sink's parent, so a caller does not have to create the directory first (the
// benchmark writes into data/processed/bench_bbo_sink/, which does not exist in a fresh clone).
// Nothing outside the --bbo-sink path's own parents is ever created.
bool make_parent_dirs(const std::string& path, std::string& err) {
  for (size_t i = 1; i < path.size(); ++i) {
    if (path[i] != '/') continue;
    const std::string dir = path.substr(0, i);
    if (::mkdir(dir.c_str(), 0775) != 0 && errno != EEXIST) {
      err = "cannot create " + dir;
      return false;
    }
  }
  return true;
}

// --- the timer -------------------------------------------------------------------------------
// rdtscp already waits for every earlier instruction to retire, but it does NOT stop later ones
// from starting early, so a bare rdtscp pair can under-count the work between them. The lfence on
// each side is the standard fix. Both ends use the same lfence/rdtscp/lfence sequence so the
// measured overhead (see measure_timer_overhead) is exactly the overhead of one sampled message.
#if defined(__x86_64__) || defined(__i386__)
#define LOB_BENCH_RDTSCP 1
#endif

inline uint64_t tsc_now() {
#ifdef LOB_BENCH_RDTSCP
  unsigned int aux = 0;
  __builtin_ia32_lfence();
  const uint64_t t = __builtin_ia32_rdtscp(&aux);
  __builtin_ia32_lfence();
  (void)aux;
  return t;
#else
  // No TSC on this target (the engine must still build everywhere; CI only builds this app).
  // steady_clock already counts nanoseconds, so the "cycles" below are nanoseconds and the
  // reported tsc_hz is 1e9. The JSON names the timer so a reader cannot confuse the two.
  return uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
#endif
}

const char* timer_name() {
#ifdef LOB_BENCH_RDTSCP
  return "rdtscp";
#else
  return "steady_clock_fallback";
#endif
}

double measure_tsc_hz(int ms) {
  const auto s0 = std::chrono::steady_clock::now();
  const uint64_t c0 = tsc_now();
  const auto deadline = s0 + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
  }
  const uint64_t c1 = tsc_now();
  const auto s1 = std::chrono::steady_clock::now();
  const double secs = std::chrono::duration<double>(s1 - s0).count();
  return secs > 0.0 ? double(c1 - c0) / secs : 0.0;
}

uint64_t measure_timer_overhead(int reps) {
  std::vector<uint64_t> v;
  v.reserve(size_t(reps));
  for (int i = 0; i < reps; ++i) {
    const uint64_t a = tsc_now();
    const uint64_t b = tsc_now();
    v.push_back(b - a);
  }
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

long long peak_rss_bytes() {
  std::ifstream in("/proc/self/status");
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      std::istringstream ss(line.substr(6));
      long long kb = 0;
      ss >> kb;
      return kb * 1024;
    }
  }
  return -1;
}

// --- the input -------------------------------------------------------------------------------

// One [2-byte big-endian length][body] stream, held whole in RAM. Read in chunks and stopped as
// soon as --limit frames are complete, so a smoke run does not pay for the gigabyte it will not
// replay; a trailing partial frame is dropped.
struct Stream {
  std::vector<uint8_t> blob;
  uint64_t messages = 0;
};

bool load_stream(const std::string& path, long long limit, Stream& s, std::string& err) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    err = "cannot open " + path;
    return false;
  }
  constexpr size_t kChunk = size_t(4) << 20;
  size_t parsed = 0;
  bool stop = false;
  while (!stop) {
    const size_t old = s.blob.size();
    s.blob.resize(old + kChunk);
    const size_t got = std::fread(s.blob.data() + old, 1, kChunk, f);
    s.blob.resize(old + got);
    while (parsed + 2 <= s.blob.size()) {
      const size_t len = (size_t(s.blob[parsed]) << 8) | size_t(s.blob[parsed + 1]);
      if (len == 0) {  // not a frame this reader can walk: treat as the end of the stream
        stop = true;
        break;
      }
      if (parsed + 2 + len > s.blob.size()) break;
      parsed += 2 + len;
      ++s.messages;
      if (limit >= 0 && s.messages >= uint64_t(limit)) {
        stop = true;
        break;
      }
    }
    if (got < kChunk) break;
  }
  std::fclose(f);
  s.blob.resize(parsed);
  s.blob.shrink_to_fit();
  return true;
}

// The message types book_types.hpp's apply_msg routes to an order mutation. One definition, in
// include/lob/bench_touch.hpp: it is both the set of types after which --bbo reads the touch and the
// set used to report how many SAMPLED messages mutated no order, so a p50 can be read knowing what
// it covers. Two copies of that list could drift, and a drift would change the measured workload.
using lob::bench::is_touch_msg;

// window_seeds.csv as lob_split writes it: a "locate,center,source" header, then one row per
// locate, with the centre column BLANK when the locate has no seed (source=none). Mirrors the
// reader in apps/lob_oracle.cpp; both parse the same committed format, and duplicating twenty
// lines of CSV parsing was preferred to editing an already-accepted app. Templated on the book
// since the follow-up pass, so C-fast and winstd are seeded by the same code
// from the same file: a difference in the seeding would be a difference in the level container,
// which is the one thing the two arms must share.
template <class Book>
long long load_seeds(const std::string& path, Book& fast, std::string& err) {
  std::ifstream in(path);
  if (!in) {
    err = "cannot read " + path;
    return -1;
  }
  std::string line;
  long long seeded = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line.rfind("locate", 0) == 0) continue;
    const size_t c1 = line.find(',');
    if (c1 == std::string::npos) continue;
    const size_t c2 = line.find(',', c1 + 1);
    const std::string center_s =
        line.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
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

// --- replay ----------------------------------------------------------------------------------

// Untimed. Also records locate -> ticker from the 'R' Stock Directory messages, which all arrive
// well before 10:00:00, so the per-symbol overflow rows can be keyed by name.
template <class Book>
void replay_prefix(Book& b, const Stream& s, std::vector<std::string>& names) {
  lob::itch::Msg m;
  const uint8_t* p = s.blob.data();
  const uint8_t* const end = p + s.blob.size();
  while (p + 2 <= end) {
    const size_t len = (size_t(p[0]) << 8) | size_t(p[1]);
    p += 2;
    if (lob::itch::decode(p, len, m)) {
      if (m.type == 'R') {
        if (m.locate >= names.size()) names.resize(size_t(m.locate) + 1);
        std::string sym(m.stock, m.stock + 8);
        while (!sym.empty() && sym.back() == ' ') sym.pop_back();
        names[m.locate] = sym;
      }
      b.apply(m);
    }
    p += len;
  }
}

// The timed region of throughput mode. One steady_clock reading at each end and nothing else.
//
// `Bbo` is a template parameter, not a member of Args, so that with --bbo absent this function
// compiles to exactly the loop the registered benchmark run measured: no flag load, no branch, no extra live register. That
// is what lets rule 5.3 compare a BBO arm against an update-only arm measured in the same session
// and attribute the difference to the read.
template <class Book, bool Bbo>
uint64_t time_slice(Book& b, const Stream& s, uint64_t& sink, uint64_t& reads) {
  lob::itch::Msg m;
  const uint8_t* p = s.blob.data();
  const uint8_t* const end = p + s.blob.size();
  const auto t0 = std::chrono::steady_clock::now();
  while (p + 2 <= end) {
    const size_t len = (size_t(p[0]) << 8) | size_t(p[1]);
    p += 2;
    if constexpr (Bbo) {
      if (lob::itch::decode(p, len, m)) {
        b.apply(m);
        if (is_touch_msg(m.type)) {
          lob::bench::read_touch(b, m.locate, sink);
          ++reads;
        }
      }
    } else {
      if (lob::itch::decode(p, len, m)) b.apply(m);
    }
    p += len;
  }
  const auto t1 = std::chrono::steady_clock::now();
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
}

// Runs AFTER the timed slice, never inside it: the same decode loop with no book, so the share of
// the timed region that is message decoding rather than book work is a measured number. The
// checksum exists only so the loop is not optimised away; only whether it is non-zero is reported.
uint64_t time_decode_only(const Stream& s, bool& checksum_nonzero) {
  lob::itch::Msg m;
  uint64_t sink = 0;
  const uint8_t* p = s.blob.data();
  const uint8_t* const end = p + s.blob.size();
  const auto t0 = std::chrono::steady_clock::now();
  while (p + 2 <= end) {
    const size_t len = (size_t(p[0]) << 8) | size_t(p[1]);
    p += 2;
    if (lob::itch::decode(p, len, m)) sink += m.ts ^ m.ref;
    p += len;
  }
  const auto t1 = std::chrono::steady_clock::now();
  checksum_nonzero = sink != 0;
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
}

// The timed region of latency mode: every message is replayed, and the ones on the sample list
// have an lfence/rdtscp pair wrapped around them. With Bbo the touch read sits INSIDE that pair for
// a sampled message (it is part of the per-message cost being measured) and still runs for every
// unsampled one, so the book does the same work either way -- a read that happened only on sampled
// messages would be a different workload from the throughput arms' and would leave the sinks
// disagreeing between the two modes.
//
// `types` records each sample's message type, pushed after the second rdtscp so it costs nothing
// inside the pair. It is what makes M6's per-type percentile table possible: a p99 over A, D and E
// together says nothing about which operation is slow.
template <class Book, bool Bbo>
uint64_t time_sampled(Book& b, const Stream& s, const std::vector<uint64_t>& idx,
                      std::vector<uint64_t>& out, std::vector<char>& types, uint64_t& non_book,
                      uint64_t& sink, uint64_t& reads) {
  lob::itch::Msg m;
  out.clear();
  out.reserve(idx.size());
  types.clear();
  types.reserve(idx.size());
  size_t k = 0;
  uint64_t i = 0;
  const uint8_t* p = s.blob.data();
  const uint8_t* const end = p + s.blob.size();
  const auto t0 = std::chrono::steady_clock::now();
  while (p + 2 <= end) {
    const size_t len = (size_t(p[0]) << 8) | size_t(p[1]);
    p += 2;
    if (k < idx.size() && idx[k] == i) {
      const uint64_t c0 = tsc_now();
      const bool ok = lob::itch::decode(p, len, m);
      if (ok) b.apply(m);
      if constexpr (Bbo) {
        if (ok && is_touch_msg(m.type)) {
          lob::bench::read_touch(b, m.locate, sink);
          ++reads;
        }
      }
      const uint64_t c1 = tsc_now();
      out.push_back(c1 - c0);
      types.push_back(ok ? m.type : char(0));
      if (!ok || !is_touch_msg(m.type)) ++non_book;
      ++k;
    } else {
      if constexpr (Bbo) {
        if (lob::itch::decode(p, len, m)) {
          b.apply(m);
          if (is_touch_msg(m.type)) {
            lob::bench::read_touch(b, m.locate, sink);
            ++reads;
          }
        }
      } else {
        if (lob::itch::decode(p, len, m)) b.apply(m);
      }
    }
    p += len;
    ++i;
  }
  const auto t1 = std::chrono::steady_clock::now();
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
}

// One uniformly-chosen index per block of `stride` messages: exactly floor(n/stride) samples,
// ascending by construction, even coverage of the hour, and reproducible from the fixed seed.
std::vector<uint64_t> sample_indices(uint64_t n, uint64_t stride, uint64_t seed) {
  std::vector<uint64_t> idx;
  if (n == 0) return idx;
  std::mt19937_64 rng(seed);
  const uint64_t strata = n / stride;
  if (strata == 0) {
    idx.push_back(rng() % n);
    return idx;
  }
  idx.reserve(size_t(strata));
  for (uint64_t s = 0; s < strata; ++s) idx.push_back(s * stride + (rng() % stride));
  return idx;
}

// --- statistics on the samples -----------------------------------------------------------------

// Linear interpolation between order statistics, the same convention numpy's percentile and
// analysis/bench.py use, so a percentile computed here and one computed there agree.
double percentile_sorted(const std::vector<uint64_t>& v, double q) {
  if (v.empty()) return 0.0;
  const double r = q * (double(v.size()) - 1.0);
  const size_t lo = size_t(r);
  const size_t hi = lo + 1 < v.size() ? lo + 1 : lo;
  const double f = r - double(lo);
  return double(v[lo]) * (1.0 - f) + double(v[hi]) * f;
}

// Per-message-type percentiles (follow-up pass, M6: "281-727 ns/msg is slow and unexplained"). The
// aggregate p99 mixes an 'A' that allocates an arena slot and attaches a queue with a 'D' that
// detaches one and may erase a level, so it cannot say which operation the tail belongs to. The
// types are the ones apply_msg mutates on; a sample that decoded to anything else (or failed to
// decode) is already counted by samples_not_book_mutating and appears in no row here.
constexpr char kTouchTypeList[] = {'A', 'F', 'E', 'C', 'X', 'D', 'U'};

struct TypeStats {
  char type = 0;
  uint64_t n = 0;
  double p50_ns = 0.0;
  double p90_ns = 0.0;
  double p99_ns = 0.0;
  double p999_ns = 0.0;
};

std::vector<TypeStats> per_type_stats(const std::vector<uint64_t>& cycles,
                                      const std::vector<char>& types, double ns_per_cycle) {
  std::vector<TypeStats> out;
  const size_t n = cycles.size() < types.size() ? cycles.size() : types.size();
  for (const char t : kTouchTypeList) {
    std::vector<uint64_t> v;
    for (size_t i = 0; i < n; ++i) {
      if (types[i] == t) v.push_back(cycles[i]);
    }
    std::sort(v.begin(), v.end());
    TypeStats s;
    s.type = t;
    s.n = v.size();
    s.p50_ns = percentile_sorted(v, 0.50) * ns_per_cycle;
    s.p90_ns = percentile_sorted(v, 0.90) * ns_per_cycle;
    s.p99_ns = percentile_sorted(v, 0.99) * ns_per_cycle;
    s.p999_ns = percentile_sorted(v, 0.999) * ns_per_cycle;
    out.push_back(s);
  }
  return out;
}

// Four buckets per octave over nanoseconds: fine enough to see a p50/p90 separation on a plot and
// coarse enough that the whole histogram is a few dozen rows of counts.
struct HistBucket {
  double lo_ns;
  uint64_t count;
};

std::vector<HistBucket> histogram_ns(const std::vector<uint64_t>& cycles, double ns_per_cycle) {
  constexpr int kSub = 4;
  constexpr int kMaxBucket = 27 * kSub;  // 2^27 ns is about 134 ms
  std::vector<uint64_t> counts(size_t(kMaxBucket) + 2, 0);
  for (uint64_t c : cycles) {
    const double ns = double(c) * ns_per_cycle;
    int b = 0;
    if (ns >= 1.0) {
      b = int(double(kSub) * std::log2(ns)) + 1;
      if (b > kMaxBucket + 1) b = kMaxBucket + 1;
    }
    ++counts[size_t(b)];
  }
  std::vector<HistBucket> out;
  for (size_t b = 0; b < counts.size(); ++b) {
    if (counts[b] == 0) continue;
    const double lo = b == 0 ? 0.0 : std::pow(2.0, double(b - 1) / double(kSub));
    out.push_back(HistBucket{lo, counts[b]});
  }
  return out;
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

struct SymbolRow {
  std::string symbol;
  uint64_t locate;
  uint64_t level_ops;
  uint64_t overflow_ops;
  bool seeded;
};

// --- the run ------------------------------------------------------------------------------------

template <class Book>
int run(const Args& args) {
  constexpr bool kIsWindow = IsWindowBook<Book>::value;

  lob::bench::PerfCtl perf_ctl;
  std::string err;
  if (!lob::bench::perf_ctl_open(args.perf_ctl, args.perf_ack, perf_ctl, err)) {
    std::cerr << "lob_bench: " << err << "\n";
    return 1;
  }

  Stream prefix, slice;
  const auto load_t0 = std::chrono::steady_clock::now();
  if (!load_stream(args.prefix, args.limit, prefix, err)) {
    std::cerr << "lob_bench: --prefix " << err << "\n";
    return 1;
  }
  if (!load_stream(args.slice, args.limit, slice, err)) {
    std::cerr << "lob_bench: --slice " << err << "\n";
    return 1;
  }
  const double load_secs =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - load_t0).count();

  Book book;

  long long seeds_loaded = 0;
  if constexpr (kIsWindow) {
    if (!args.seeds.empty()) {
      seeds_loaded = load_seeds(args.seeds, book, err);
      if (seeds_loaded < 0) {
        std::cerr << "lob_bench: --seeds " << err << "\n";
        return 1;
      }
    }
  }

  // Calibrated before the replay, while the machine is in the same state the slice will see.
  const double tsc_hz = measure_tsc_hz(kTscCalibrationMs);
  const uint64_t overhead_cycles = measure_timer_overhead(kTimerOverheadReps);
  const double ns_per_cycle = tsc_hz > 0.0 ? 1e9 / tsc_hz : 0.0;

  std::vector<std::string> names;
  const auto pre_t0 = std::chrono::steady_clock::now();
  replay_prefix(book, prefix, names);
  const double prefix_secs =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - pre_t0).count();

  // Counter snapshot: PREREG.md's E-P4 is about the timed slice, not about the prefix that built
  // the book, so the slice-only deltas are reported beside the whole-run totals.
  // m4: a rehash inside the timed hour is a cost the arm pays once and that nothing in the registered run
  // would have shown. The index capacity is sampled here -- after the prefix built the book, before
  // the clock starts -- and again after the slice; a change between the two IS a rehash.
  const size_t index_capacity_before = book.index_capacity();

  [[maybe_unused]] uint64_t pre_level_ops = 0, pre_overflow_ops = 0, pre_unseeded_ops = 0;
  [[maybe_unused]] std::vector<std::pair<uint64_t, uint64_t>> pre_symbol;
  if constexpr (kIsWindow) {
    pre_level_ops = book.level_ops();
    pre_overflow_ops = book.overflow_ops();
    pre_unseeded_ops = book.unseeded_ops();
    pre_symbol.resize(book.symbol_capacity());
    for (size_t l = 0; l < pre_symbol.size(); ++l) {
      const auto ops = book.symbol_ops(uint16_t(l));
      pre_symbol[l] = {ops.level_ops, ops.overflow_ops};
    }
  }

  uint64_t slice_ns = 0;
  uint64_t decode_ns = 0;
  bool decode_checksum_nonzero = false;
  std::vector<uint64_t> samples;
  std::vector<char> sample_types;
  std::vector<uint64_t> sample_idx;
  std::vector<TypeStats> per_type;
  uint64_t non_book_samples = 0;
  uint64_t bbo_sink = 0;
  uint64_t bbo_reads = 0;

  // --perf-ctl: enable/disable bracket exactly the timed region below and nothing else --
  // not load, not the prefix replay, not sample_idx's precomputation, not the post-slice
  // decode-only pass. With no --perf-ctl these are no-ops (lob::bench::PerfCtl::active() is
  // false), so the control flow here is identical to every run before this task.
  if (args.mode == "throughput") {
    if (!lob::bench::perf_ctl_enable(perf_ctl, err)) {
      std::cerr << "lob_bench: " << err << "\n";
      return 1;
    }
    slice_ns = args.bbo ? time_slice<Book, true>(book, slice, bbo_sink, bbo_reads)
                        : time_slice<Book, false>(book, slice, bbo_sink, bbo_reads);
    if (!lob::bench::perf_ctl_disable(perf_ctl, err)) {
      std::cerr << "lob_bench: " << err << "\n";
      return 1;
    }
    decode_ns = time_decode_only(slice, decode_checksum_nonzero);
  } else {
    sample_idx = sample_indices(slice.messages, kSampleStride, kSampleSeed);
    if (!lob::bench::perf_ctl_enable(perf_ctl, err)) {
      std::cerr << "lob_bench: " << err << "\n";
      return 1;
    }
    slice_ns = args.bbo ? time_sampled<Book, true>(book, slice, sample_idx, samples, sample_types,
                                                   non_book_samples, bbo_sink, bbo_reads)
                        : time_sampled<Book, false>(book, slice, sample_idx, samples, sample_types,
                                                    non_book_samples, bbo_sink, bbo_reads);
    if (!lob::bench::perf_ctl_disable(perf_ctl, err)) {
      std::cerr << "lob_bench: " << err << "\n";
      return 1;
    }
    // Computed before `samples` is sorted: the two vectors are parallel until then.
    per_type = per_type_stats(samples, sample_types, ns_per_cycle);
    std::sort(samples.begin(), samples.end());
  }
  lob::bench::perf_ctl_close(perf_ctl);

  const size_t index_capacity_after = book.index_capacity();
  const bool rehash_in_slice = index_capacity_after != index_capacity_before;
  const long long rss = peak_rss_bytes();

  // The sink leaves the process only here, and only under data/processed/ (parse_args refuses any
  // other destination). The run JSON gets whether it is non-zero and never the value: it is folded
  // from prices, and the data rule publishes counts and aggregates only. analysis.bench compares the
  // files between the arms of a round, which is rule 5.3's bench_bbo_checksum_agree.
  if (args.bbo && !args.bbo_sink.empty()) {
    std::string mkerr;
    if (!make_parent_dirs(args.bbo_sink, mkerr)) {
      std::cerr << "lob_bench: --bbo-sink " << mkerr << "\n";
      return 1;
    }
    std::ofstream sink_out(args.bbo_sink, std::ios::trunc);
    if (!sink_out) {
      std::cerr << "lob_bench: cannot open " << args.bbo_sink << "\n";
      return 1;
    }
    sink_out << bbo_sink << "\n";
    sink_out.close();
  }

  // --- per-symbol overflow (C-fast only) ---------------------------------------------------
  std::vector<SymbolRow> rows;
  if constexpr (kIsWindow) {
    for (size_t l = 0; l < book.symbol_capacity(); ++l) {
      const auto ops = book.symbol_ops(uint16_t(l));
      const uint64_t base_lv = l < pre_symbol.size() ? pre_symbol[l].first : 0;
      const uint64_t base_of = l < pre_symbol.size() ? pre_symbol[l].second : 0;
      const uint64_t lv = ops.level_ops - base_lv;
      if (lv == 0) continue;
      const std::string sym = l < names.size() ? names[l] : std::string();
      rows.push_back(SymbolRow{sym, uint64_t(l), lv, ops.overflow_ops - base_of, ops.seeded});
    }
    std::sort(rows.begin(), rows.end(), [](const SymbolRow& a, const SymbolRow& b) {
      return a.level_ops > b.level_ops;
    });
    if (args.top_symbols > 0 && rows.size() > size_t(args.top_symbols)) {
      rows.resize(size_t(args.top_symbols));
    }
  }

  // --- JSON --------------------------------------------------------------------------------
  // Written to <out>.tmp and renamed into place (rule 5.4: the WSL VM has restarted under memory
  // pressure, and a killed run must not leave a half file that a --resume would read as a finished
  // round). rename(2) inside one directory is atomic, so the path either does not exist or holds a
  // whole run; "complete": true is then a fact about the file rather than a hope.
  const std::string tmp_path = args.out + ".tmp";
  std::ofstream out(tmp_path, std::ios::trunc);
  if (!out) {
    std::cerr << "lob_bench: cannot open " << tmp_path << "\n";
    return 1;
  }
  out << std::setprecision(12);
  const double ns_per_msg = slice.messages ? double(slice_ns) / double(slice.messages) : 0.0;
  const double msg_per_s = slice_ns ? double(slice.messages) * 1e9 / double(slice_ns) : 0.0;

  out << "{\n";
  out << "  \"app\": \"lob_bench\",\n";
  out << "  \"complete\": true,\n";
  out << "  \"config\": \"" << args.config << "\",\n";
  out << "  \"mode\": \"" << args.mode << "\",\n";
  out << "  \"bbo_read\": " << (args.bbo ? "true" : "false") << ",\n";
  out << "  \"bbo_reads\": " << bbo_reads << ",\n";
  out << "  \"bbo_sink_path\": \"" << json_escape(args.bbo_sink) << "\",\n";
  // Whether, not what: the sink is folded from prices, so only this one bit of it is publishable --
  // and it is what proves the reads were not optimised away when no sink file was asked for.
  out << "  \"bbo_sink_nonzero\": " << (bbo_sink != 0 ? "true" : "false") << ",\n";
  // Whether perf's control fifos were used, not the fifo paths themselves (they are
  // per-job temp paths with no publishable meaning once the job ends).
  out << "  \"perf_ctl\": " << (args.perf_ctl.empty() ? "false" : "true") << ",\n";
  out << "  \"rehash_in_slice\": " << (rehash_in_slice ? "true" : "false") << ",\n";
  out << "  \"files\": {\"prefix\": \"" << json_escape(args.prefix) << "\", \"slice\": \""
      << json_escape(args.slice) << "\", \"seeds\": \"" << json_escape(args.seeds) << "\"},\n";
  out << "  \"limit\": " << (args.limit < 0 ? "null" : std::to_string(args.limit)) << ",\n";
  out << "  \"messages\": {\"prefix\": " << prefix.messages << ", \"slice\": " << slice.messages
      << "},\n";
  out << "  \"bytes_in_ram\": {\"prefix\": " << prefix.blob.size()
      << ", \"slice\": " << slice.blob.size() << "},\n";
  out << "  \"load_seconds\": " << load_secs << ",\n";
  out << "  \"prefix_replay_seconds\": " << prefix_secs << ",\n";
  out << "  \"seeds_loaded\": " << seeds_loaded << ",\n";

  out << "  \"slice_timing\": {\n";
  out << "    \"total_ns\": " << slice_ns << ",\n";
  out << "    \"ns_per_msg\": " << ns_per_msg << ",\n";
  out << "    \"msg_per_s\": " << msg_per_s << ",\n";
  out << "    \"instrumented\": " << (args.mode == "latency" ? "true" : "false") << "\n";
  out << "  },\n";

  if (args.mode == "throughput") {
    const double d_ns_per_msg = slice.messages ? double(decode_ns) / double(slice.messages) : 0.0;
    out << "  \"decode_only\": {\n";
    out << "    \"total_ns\": " << decode_ns << ",\n";
    out << "    \"ns_per_msg\": " << d_ns_per_msg << ",\n";
    out << "    \"share_of_timed_slice\": " << (slice_ns ? double(decode_ns) / double(slice_ns) : 0.0)
        << ",\n";
    out << "    \"checksum_nonzero\": " << (decode_checksum_nonzero ? "true" : "false") << ",\n";
    out << "    \"note\": \"separate pass AFTER the timed slice; the timed slice itself carries no"
           " instrumentation\"\n";
    out << "  },\n";
  } else {
    out << "  \"latency\": {\n";
    out << "    \"stride\": " << kSampleStride << ",\n";
    out << "    \"sample_seed\": " << kSampleSeed << ",\n";
    out << "    \"sample_plan\": \"stratified: one uniformly-chosen index per block of 256\",\n";
    out << "    \"samples\": " << samples.size() << ",\n";
    out << "    \"samples_not_book_mutating\": " << non_book_samples << ",\n";
    out << "    \"cycles\": {\n";
    out << "      \"p50\": " << percentile_sorted(samples, 0.50) << ",\n";
    out << "      \"p90\": " << percentile_sorted(samples, 0.90) << ",\n";
    out << "      \"p99\": " << percentile_sorted(samples, 0.99) << ",\n";
    out << "      \"p999\": " << percentile_sorted(samples, 0.999) << ",\n";
    out << "      \"min\": " << (samples.empty() ? 0 : samples.front()) << ",\n";
    out << "      \"max\": " << (samples.empty() ? 0 : samples.back()) << "\n";
    out << "    },\n";
    out << "    \"ns\": {\n";
    out << "      \"p50\": " << percentile_sorted(samples, 0.50) * ns_per_cycle << ",\n";
    out << "      \"p90\": " << percentile_sorted(samples, 0.90) * ns_per_cycle << ",\n";
    out << "      \"p99\": " << percentile_sorted(samples, 0.99) * ns_per_cycle << ",\n";
    out << "      \"p999\": " << percentile_sorted(samples, 0.999) * ns_per_cycle << "\n";
    out << "    },\n";
    const std::vector<HistBucket> hist = histogram_ns(samples, ns_per_cycle);
    out << "    \"histogram_ns\": {\n";
    out << "      \"buckets_per_octave\": 4,\n";
    out << "      \"rows\": [";
    for (size_t i = 0; i < hist.size(); ++i) {
      out << (i ? ",\n        " : "\n        ") << "{\"lo_ns\": " << hist[i].lo_ns
          << ", \"count\": " << hist[i].count << "}";
    }
    out << (hist.empty() ? "" : "\n      ") << "]\n";
    out << "    },\n";
    // M6: the same percentiles split by message type, raw nanoseconds, overhead not subtracted.
    // `n` is a count of samples, so a row with a small n is read as such rather than as a tail.
    out << "    \"per_type\": {\n";
    out << "      \"note\": \"raw ns per sampled message of that type; the rdtscp overhead above is"
           " NOT subtracted. n is a sample count, not a message count: the stride is 256.\",\n";
    out << "      \"rows\": [";
    for (size_t i = 0; i < per_type.size(); ++i) {
      out << (i ? ",\n        " : "\n        ") << "{\"type\": \"" << per_type[i].type
          << "\", \"n\": " << per_type[i].n << ", \"p50\": " << per_type[i].p50_ns
          << ", \"p90\": " << per_type[i].p90_ns << ", \"p99\": " << per_type[i].p99_ns
          << ", \"p999\": " << per_type[i].p999_ns << "}";
    }
    out << (per_type.empty() ? "" : "\n      ") << "]\n";
    out << "    }\n";
    out << "  },\n";
  }

  out << "  \"timer\": {\n";
  out << "    \"name\": \"" << timer_name() << "\",\n";
  out << "    \"tsc_hz\": " << tsc_hz << ",\n";
  out << "    \"calibration_ms\": " << kTscCalibrationMs << ",\n";
  out << "    \"overhead_cycles_median\": " << overhead_cycles << ",\n";
  out << "    \"overhead_ns_median\": " << double(overhead_cycles) * ns_per_cycle << ",\n";
  out << "    \"overhead_subtracted\": false\n";
  out << "  },\n";

  out << "  \"overflow\": {\n";
  if constexpr (kIsWindow) {
    const uint64_t lv = book.level_ops() - pre_level_ops;
    const uint64_t of = book.overflow_ops() - pre_overflow_ops;
    const uint64_t un = book.unseeded_ops() - pre_unseeded_ops;
    out << "    \"applicable\": true,\n";
    out << "    \"seeded_symbols\": " << book.seeded_symbols() << ",\n";
    out << "    \"run\": {\"level_ops\": " << book.level_ops()
        << ", \"overflow_ops\": " << book.overflow_ops()
        << ", \"unseeded_ops\": " << book.unseeded_ops() << "},\n";
    out << "    \"slice\": {\"level_ops\": " << lv << ", \"overflow_ops\": " << of
        << ", \"unseeded_ops\": " << un << "},\n";
    out << "    \"slice_share\": " << (lv ? double(of) / double(lv) : 0.0) << ",\n";
    out << "    \"slice_share_seeded_only\": "
        << ((lv - un) ? double(of - un) / double(lv - un) : 0.0) << ",\n";
    out << "    \"overflow_levels_at_end\": " << book.overflow_levels() << "\n";
  } else {
    out << "    \"applicable\": false,\n";
    out << "    \"note\": \"C-base and C-swap have no price window: every level is a std::map"
           " entry, so there is no overflow to report (C-fast and winstd share one window, so"
           " their overflow figures are the same measurement taken twice)\"\n";
  }
  out << "  },\n";

  out << "  \"per_symbol_overflow\": {\n";
  out << "    \"applicable\": " << (kIsWindow ? "true" : "false") << ",\n";
  out << "    \"scope\": \"timed slice only\",\n";
  out << "    \"top_symbols\": " << args.top_symbols << ",\n";
  out << "    \"rows_written\": " << rows.size() << ",\n";
  out << "    \"rows\": [";
  for (size_t i = 0; i < rows.size(); ++i) {
    out << (i ? ",\n      " : "\n      ") << "{\"symbol\": \"" << json_escape(rows[i].symbol)
        << "\", \"locate\": " << rows[i].locate << ", \"level_ops\": " << rows[i].level_ops
        << ", \"overflow_ops\": " << rows[i].overflow_ops
        << ", \"seeded\": " << (rows[i].seeded ? "true" : "false") << "}";
  }
  out << (rows.empty() ? "" : "\n    ") << "]\n";
  out << "  },\n";

  // m1: peak RSS cannot tell the arms apart -- it is dominated by the prefix and slice held in RAM
  // -- so each arm's own structures are reported instead. The index figure is exact (a capacity and
  // a slot size the container reports); the map-node figure is an ESTIMATE and says so, because a
  // std::_Rb_tree node's real size is an implementation detail: it is taken as the libstdc++ node
  // header (colour plus three pointers on x86-64) plus the stored pair, and the allocator's own
  // per-block overhead is not included.
  const size_t map_node_bytes =
      kMapNodeHeaderBytes + sizeof(std::pair<const uint32_t, lob::LevelAgg>);
  const size_t map_nodes = book.map_nodes();
  out << "  \"memory\": {\n";
  out << "    \"peak_rss_bytes\": " << rss << ",\n";
  out << "    \"order_slots\": " << book.order_slots() << ",\n";
  out << "    \"orders_live_at_end\": " << book.order_count() << ",\n";
  out << "    \"index_capacity_before_slice\": " << index_capacity_before << ",\n";
  out << "    \"index_capacity_after_slice\": " << index_capacity_after << ",\n";
  out << "    \"index_slot_bytes\": " << Book::index_slot_bytes() << ",\n";
  out << "    \"index_capacity_bytes\": " << index_capacity_after * Book::index_slot_bytes()
      << ",\n";
  out << "    \"rehash_in_slice\": " << (rehash_in_slice ? "true" : "false") << ",\n";
  out << "    \"map_nodes\": " << map_nodes << ",\n";
  out << "    \"map_node_bytes_estimate\": " << map_nodes * map_node_bytes << ",\n";
  out << "    \"map_node_bytes_each_estimate\": " << map_node_bytes << ",\n";
  out << "    \"map_nodes_are\": \""
      << (kIsWindow ? "overflow levels outside the price window"
                    : "every price level (std::map, both sides, all symbols)")
      << "\",\n";
  out << "    \"index_note\": \"capacity is array slots for OpenIndex and buckets for"
         " std::unordered_map; the std index also holds one node per live order"
         " (orders_live_at_end), which index_capacity_bytes does not include\",\n";
  if constexpr (kIsWindow) {
    out << "    \"window_slots\": " << book.window_slots() << ",\n";
    out << "    \"window_bytes\": " << book.window_bytes() << "\n";
  } else {
    out << "    \"window_bytes\": 0\n";
  }
  out << "  },\n";

  out << "  \"notes\": [\n";
  out << "    \"WSL2 laptop, shared with other jobs: development numbers, not the headline.\",\n";
  out << "    \"Nasdaq TotalView-ITCH 5.0 sample data.\",\n";
  out << "    \"The timed slice covers itch::decode plus book.apply"
      << (args.bbo ? " plus one best-bid/offer read of the message's own symbol after every"
                     " A F E C X D U"
                   : "")
      << " per message, from an in-RAM copy of the slice: no file or gzip work is inside it. The"
         " prefix is replayed untimed first, in this same process.\",\n";
  out << "    \"One configuration per process (PREREG.md timing hygiene). analysis/bench.py runs"
         " the rounds and interleaves the configurations.\",\n";
  if (args.bbo) {
    out << "    \"POST-HOC (follow-up pass): the timed region also"
           " reads best(locate,'B') and best(locate,'S') of the message's own symbol after every"
           " A F E C X D U, folded into a checksum written only under data/processed/. The"
           " registered E-P1..E-P4 numbers (r114-r120) were measured WITHOUT this read.\",\n";
    out << "    \"m3: best() bumps the window arms' own best_queries_/best_scan_words_ counters, so"
           " with --bbo those increments are inside C-fast's and winstd's timed loop and bias"
           " AGAINST them. They stay because the locked test_book_fast pins them, which makes the"
           " measured speedup conservative.\",\n";
  }
  out << "    \"Written to <out>.tmp and renamed, so this file is whole or absent (rule 5.4).\"\n";
  out << "  ]\n";
  out << "}\n";
  out.close();
  if (!out) {
    std::cerr << "lob_bench: write failed for " << tmp_path << "\n";
    return 1;
  }
  if (std::rename(tmp_path.c_str(), args.out.c_str()) != 0) {
    std::cerr << "lob_bench: cannot rename " << tmp_path << " to " << args.out << "\n";
    return 1;
  }

  std::cout << "config=" << args.config << " mode=" << args.mode << " bbo=" << (args.bbo ? 1 : 0)
            << " bbo_reads=" << bbo_reads << " prefix_messages=" << prefix.messages
            << " slice_messages=" << slice.messages << " ns_per_msg=" << ns_per_msg
            << " msg_per_s=" << msg_per_s;
  if (args.mode == "latency") {
    std::cout << " samples=" << samples.size()
              << " p50_ns=" << percentile_sorted(samples, 0.50) * ns_per_cycle
              << " p99_ns=" << percentile_sorted(samples, 0.99) * ns_per_cycle;
  }
  std::cout << " rehash_in_slice=" << (rehash_in_slice ? 1 : 0) << " peak_rss_bytes=" << rss
            << "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_bench --config base|fast|swap|winstd --prefix <f> --slice <f>"
                 " [--seeds <csv>] --mode throughput|latency [--limit N] [--top-symbols N]"
                 " [--bbo [--bbo-sink data/processed/<path>]]"
                 " [--perf-ctl <fifo> --perf-ack <fifo>] --out <json>\n";
    return 2;
  }
  if (args.config == "base") return run<lob::BaseBook>(args);
  if (args.config == "fast") return run<lob::FastBook>(args);
  if (args.config == "winstd") return run<lob::WinStdBook>(args);
  return run<lob::SwapBook>(args);
}
