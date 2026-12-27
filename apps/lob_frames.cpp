// lob_frames <file> --symbol SYM --from HH:MM[:SS] --to HH:MM[:SS] --every-ms N --levels N
//            --out <json> [--limit N]
//
// D3: my private, never-published single-symbol book replay (scope decisions D2-D3, see the RESULTS.md glossary).
// One streaming pass over an ITCH 5.0 day, from the start of the file (the book must be real,
// built from every order resting since the morning) through --to ET, that writes --out as a
// JSON file of periodic snapshots: up to --levels best bid/ask levels every --every-ms
// milliseconds, plus executions in the interval since the previous frame, plus a per-second
// message-count table (lob::StripTable, the same structure the counts app uses for the counts-only
// strip) for the replay viewer's messages-per-second sparkline.
//
// UNLIKE every other full-day app in this repo, this one does NOT apply every message to a
// shared multi-symbol book: only messages for the target symbol's locate are applied (decided
// below), since nothing else is ever read back. That keeps the book's memory at one symbol's
// live orders instead of the whole day's, and skips the index/level work for the other 8,848
// symbols entirely.
//
// PUBLISHING: this app's output is real book state and real prices for a named symbol -- exactly
// what PREREG.md's "Publishing" section and decisions D2/D3 forbid outside a written Nasdaq
// yes. --out must resolve under data/processed/private/ (gitignored, on E:); the app itself does
// not enforce the path (a relative --out is the caller's choice, matching every other app in
// this repo), but the intended invocation always points there, and analysis.page's docs/ check
// has nothing to do with this file because it never looks under data/processed/.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "lob/base_book.hpp"
#include "lob/counts.hpp"
#include "lob/itch.hpp"
#include "lob/reader.hpp"

namespace {

constexpr uint64_t kNsPerSec = 1000000000ULL;
constexpr uint16_t kNoLocate = 0xFFFFu;

struct Args {
  std::string file;
  std::string symbol;
  std::string out;
  std::string from = "15:50:00";
  std::string to = "17:30:00";
  long long every_ms = 250;
  long long levels = 10;
  long long limit = -1;  // -1 = unlimited
};

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 2) return false;
  a.file = argv[1];
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--symbol" && i + 1 < argc) {
      a.symbol = argv[++i];
    } else if (arg == "--from" && i + 1 < argc) {
      a.from = argv[++i];
    } else if (arg == "--to" && i + 1 < argc) {
      a.to = argv[++i];
    } else if (arg == "--every-ms" && i + 1 < argc) {
      a.every_ms = std::stoll(argv[++i]);
    } else if (arg == "--levels" && i + 1 < argc) {
      a.levels = std::stoll(argv[++i]);
    } else if (arg == "--out" && i + 1 < argc) {
      a.out = argv[++i];
    } else if (arg == "--limit" && i + 1 < argc) {
      a.limit = std::stoll(argv[++i]);
    } else {
      std::cerr << "unknown arg: " << arg << "\n";
      return false;
    }
  }
  return !a.symbol.empty() && !a.out.empty() && a.every_ms > 0 && a.levels > 0;
}

// "HH:MM" or "HH:MM:SS" ET, as ns since midnight. No timezone handling: every timestamp in this
// repo (ITCH, PREREG.md's window boundaries) is already ET-local ns-since-midnight.
bool parse_hms_ns(const std::string& s, uint64_t& out) {
  int h = 0, m = 0, sec = 0;
  int got = std::sscanf(s.c_str(), "%d:%d:%d", &h, &m, &sec);
  if (got < 2) return false;
  if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return false;
  out = (uint64_t(h) * 3600ULL + uint64_t(m) * 60ULL + uint64_t(sec)) * kNsPerSec;
  return true;
}

std::string trim_stock(const char stock[8]) {
  std::string s(stock, 8);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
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

std::string hms_label(uint64_t ns) {
  uint64_t total_ms = ns / 1000000ULL;
  uint64_t ms = total_ms % 1000;
  uint64_t total_s = total_ms / 1000;
  uint64_t s = total_s % 60;
  uint64_t total_m = total_s / 60;
  uint64_t m = total_m % 60;
  uint64_t h = total_m / 60;
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu.%03llu",
                (unsigned long long)h, (unsigned long long)m, (unsigned long long)s,
                (unsigned long long)ms);
  return std::string(buf);
}

void write_levels(std::ofstream& out, const std::vector<lob::LevelView>& levels) {
  out << "[";
  for (size_t i = 0; i < levels.size(); ++i) {
    if (i != 0) out << ", ";
    out << "[" << levels[i].price << ", " << levels[i].shares << ", " << levels[i].count << "]";
  }
  out << "]";
}

struct Frame {
  uint64_t t_ns;
  std::vector<lob::LevelView> bids;
  std::vector<lob::LevelView> asks;
  uint64_t executions;
  uint64_t exec_shares;
};

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_frames <file> --symbol SYM --from HH:MM[:SS] --to HH:MM[:SS]"
                 " --every-ms N --levels N --out <json> [--limit N]\n";
    return 2;
  }
  uint64_t from_ns = 0, to_ns = 0;
  if (!parse_hms_ns(args.from, from_ns) || !parse_hms_ns(args.to, to_ns) || to_ns <= from_ns) {
    std::cerr << "lob_frames: bad --from/--to\n";
    return 2;
  }
  const uint64_t step_ns = uint64_t(args.every_ms) * 1000000ULL;
  const size_t levels_n = size_t(args.levels);

  std::filesystem::path out_path(args.out);
  if (out_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
  }

  lob::BaseBook book;
  lob::StripTable strip(from_ns, to_ns);
  uint16_t target_locate = kNoLocate;
  bool found = false;

  std::vector<Frame> frames;
  uint64_t next_frame_ns = from_ns;
  uint64_t pending_exec = 0;
  uint64_t pending_exec_shares = 0;

  auto emit_frame = [&](uint64_t t_ns) {
    Frame f;
    f.t_ns = t_ns;
    if (found) {
      f.bids = book.top_levels(target_locate, 'B', levels_n);
      f.asks = book.top_levels(target_locate, 'S', levels_n);
    }
    f.executions = pending_exec;
    f.exec_shares = pending_exec_shares;
    frames.push_back(std::move(f));
    pending_exec = 0;
    pending_exec_shares = 0;
  };

  long long n = 0;
  std::string stopped_reason;
  double secs = 0.0;

  try {
    lob::GzReader reader(args.file);
    lob::itch::Msg m;
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
      if (args.limit >= 0 && n >= args.limit) {
        stopped_reason = "limit";
        break;
      }
      if (!reader.next(m)) {
        stopped_reason = "eof";
        break;
      }
      ++n;
      if (m.ts >= to_ns) {
        stopped_reason = "to_time";
        break;
      }

      if (m.type == 'R' && !found) {
        if (trim_stock(m.stock) == args.symbol) {
          target_locate = m.locate;
          found = true;
        }
      }

      const bool is_target = found && m.locate == target_locate;

      // Clamp E/C to the order's actual remaining shares (include/lob/counts.hpp, the same rule
      // the book itself applies to an over-execute: the base book's rule), read BEFORE apply().
      uint32_t exec_shares = 0;
      if (is_target && (m.type == 'E' || m.type == 'C')) {
        const std::optional<lob::OrderView> ov = book.find(m.ref);
        exec_shares = lob::clamp_exec_shares(m.shares, ov.has_value(),
                                              ov.has_value() ? ov->shares : 0);
      }

      // Only the target symbol's orders (and messages, including its own 'H') are ever applied;
      // 'S' is system-wide and costs nothing extra. Everything else is decoded but never
      // inserted: memory and CPU this app never reads back (see header comment).
      if (is_target || m.type == 'S') {
        book.apply(m);
      }

      // Gated to the window: a pre-market execution (the book is built from the start of the
      // file, long before --from) must not be attributed to the first frame as "since the
      // previous frame" activity, and the strip (the messages-per-second sparkline) is defined
      // only over [from, to) in the first place.
      if (is_target && m.ts >= from_ns) {
        strip.record(m.ts, m, exec_shares);
        if (m.type == 'E' || m.type == 'C') {
          pending_exec += 1;
          pending_exec_shares += exec_shares;
        }
      }

      while (next_frame_ns <= m.ts) {
        emit_frame(next_frame_ns);
        next_frame_ns += step_ns;
      }
    }
    const auto t1 = std::chrono::steady_clock::now();
    secs = std::chrono::duration<double>(t1 - t0).count();
  } catch (const std::exception& e) {
    std::cerr << "lob_frames: " << e.what() << "\n";
    return 1;
  }
  while (next_frame_ns <= to_ns) {
    emit_frame(next_frame_ns);
    next_frame_ns += step_ns;
  }
  const double mmsg_per_s = secs > 0 ? (double(n) / secs) / 1e6 : 0.0;

  std::ofstream out(args.out, std::ios::trunc);
  if (!out) {
    std::cerr << "lob_frames: cannot open --out file: " << args.out << "\n";
    return 1;
  }
  out << "{\n";
  out << "  \"app\": \"lob_frames\",\n";
  out << "  \"file\": \"" << json_escape(args.file) << "\",\n";
  out << "  \"symbol\": \"" << json_escape(args.symbol) << "\",\n";
  out << "  \"symbol_found\": " << (found ? "true" : "false") << ",\n";
  out << "  \"locate\": " << (found ? static_cast<long long>(target_locate) : -1) << ",\n";
  out << "  \"window\": {\n";
  out << "    \"from\": \"" << json_escape(args.from) << "\",\n";
  out << "    \"to\": \"" << json_escape(args.to) << "\",\n";
  out << "    \"from_ns\": " << from_ns << ",\n";
  out << "    \"to_ns\": " << to_ns << ",\n";
  out << "    \"every_ms\": " << args.every_ms << ",\n";
  out << "    \"levels\": " << args.levels << "\n";
  out << "  },\n";
  out << "  \"messages_read\": " << n << ",\n";
  out << "  \"stopped_reason\": \"" << stopped_reason << "\",\n";
  out << "  \"seconds\": " << secs << ",\n";
  out << "  \"mmsg_per_s\": " << mmsg_per_s << ",\n";
  out << "  \"frame_count\": " << frames.size() << ",\n";
  out << "  \"frames\": [\n";
  for (size_t i = 0; i < frames.size(); ++i) {
    const Frame& f = frames[i];
    out << "    {\"t_ns\": " << f.t_ns << ", \"t\": \"" << hms_label(f.t_ns) << "\", \"bids\": ";
    write_levels(out, f.bids);
    out << ", \"asks\": ";
    write_levels(out, f.asks);
    out << ", \"executions\": " << f.executions << ", \"exec_shares\": " << f.exec_shares << "}"
        << (i + 1 < frames.size() ? "," : "") << "\n";
  }
  out << "  ],\n";
  out << "  \"msgs_per_second\": [\n";
  for (size_t i = 0; i < strip.size(); ++i) {
    const lob::StripBucket& b = strip.at(i);
    out << "    {\"second\": " << i << ", \"ts_ns\": " << (strip.start_ns() + i * kNsPerSec)
        << ", \"A\": " << b.msgs_A << ", \"F\": " << b.msgs_F << ", \"E\": " << b.msgs_E
        << ", \"C\": " << b.msgs_C << ", \"X\": " << b.msgs_X << ", \"D\": " << b.msgs_D
        << ", \"U\": " << b.msgs_U << ", \"P\": " << b.msgs_P << ", \"Q\": " << b.msgs_Q
        << ", \"H\": " << b.msgs_H << ", \"exec_shares\": " << b.exec_shares_ECP << "}"
        << (i + 1 < strip.size() ? "," : "") << "\n";
  }
  out << "  ],\n";
  out << "  \"notes\": [\n";
  out << "    \"Private replay (decisions D1-D3): real book state and real prices for a named"
         " symbol. Never committed to docs/ or results/; lives only under"
         " data/processed/private/ (gitignored) until Nasdaq replies yes in writing.\",\n";
  out << "    \"Only the target symbol's own messages are applied to the book; every other"
         " symbol's orders are decoded (to read type/locate/timestamp) but never inserted, so"
         " this app's memory is one symbol's live orders, not the whole day's.\",\n";
  out << "    \"Each frame is the book state after every message with ts <= the frame's time;"
         " 'executions'/'exec_shares' are the lit E/C activity strictly between the previous"
         " frame and this one, clamped to what the order actually had left.\",\n";
  out << "    \"msgs_per_second reuses lob::StripTable (the counts-only strip's table), one row per"
         " second over [from, to).\",\n";
  out << "    \"WSL2 laptop, shared with other jobs: development numbers, not the headline.\"\n";
  out << "  ]\n";
  out << "}\n";
  out.close();

  std::cout << "messages=" << n << " stopped=" << stopped_reason << " symbol=" << args.symbol
            << " found=" << found << " frame_count=" << frames.size()
            << " mmsg_per_s=" << mmsg_per_s << "\n";
  return 0;
}
