// lob_counts <file> [--limit N] --outdir <dir>
//
// One streaming pass over an ITCH 5.0 day with the C-base book that writes, under
// <dir>:
//   itch_counts_by_ticker.csv  one row per locate seen via an 'R' Stock Directory message
//                              (the same symbol-universe definition apps/lob_profile.cpp and
//                              apps/lob_split.cpp use), with every quantity PREREG.md's "SEC
//                              MIDAS reconciliation" needs (see include/lob/counts.hpp).
//   strip_AAPL.csv, strip_AMD.csv  per-second (15:50:00-17:30:00 ET) message counts by type
//                              and executed volume: the counts-only earnings-night strip
//                              (decision D2). Symbols not seen in this run (e.g. a short
//                              --limit smoke, which never reaches the afternoon) still get a
//                              file, with every bucket at zero.
//
// Counts only: no price, book state or real-derived fixture is written (PREREG.md "Publishing").
// The full, unlimited run is a separate compute job (full-day passes stream, never load the
// day into RAM).
//
// The only reason this needs a live book at all: an execution (E/C) must be checked against the
// order's remaining shares BEFORE it is applied, so that an over-execute (clamped by the book,
// per the base book's rule) is counted at the shares actually removed rather than at whatever
// the message claims (include/lob/counts.hpp's clamp_exec_shares). Every other pre-registered
// quantity is read straight off the message.
#include <chrono>
#include <cstdint>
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

// ITCH timestamps are ns since midnight ET (PREREG.md). The earnings-night strip runs
// 15:50:00-17:30:00 ET (decision D2).
constexpr uint64_t kStripStartNs = 57000ULL * 1000000000ULL;  // 15:50:00
constexpr uint64_t kStripEndNs = 63000ULL * 1000000000ULL;    // 17:30:00

constexpr uint16_t kNoLocate = 0xFFFFu;

struct Args {
  std::string file;
  std::string outdir;
  long long limit = -1;  // -1 = unlimited
};

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 2) return false;
  a.file = argv[1];
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--limit" && i + 1 < argc) {
      a.limit = std::stoll(argv[++i]);
    } else if (arg == "--outdir" && i + 1 < argc) {
      a.outdir = argv[++i];
    } else {
      std::cerr << "unknown arg: " << arg << "\n";
      return false;
    }
  }
  return !a.outdir.empty();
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

std::string trim_stock(const char stock[8]) {
  std::string s(stock, 8);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

void write_strip_csv(const std::filesystem::path& path, const lob::StripTable& strip) {
  std::ofstream csv(path.string(), std::ios::trunc);
  csv << "second,ts_ns,msgs_A,msgs_F,msgs_E,msgs_C,msgs_X,msgs_D,msgs_U,msgs_P,msgs_Q,msgs_H,"
         "exec_shares_ECP\n";
  for (size_t i = 0; i < strip.size(); ++i) {
    const lob::StripBucket& b = strip.at(i);
    csv << i << "," << (strip.start_ns() + i * 1000000000ULL) << "," << b.msgs_A << ","
        << b.msgs_F << "," << b.msgs_E << "," << b.msgs_C << "," << b.msgs_X << "," << b.msgs_D
        << "," << b.msgs_U << "," << b.msgs_P << "," << b.msgs_Q << "," << b.msgs_H << ","
        << b.exec_shares_ECP << "\n";
  }
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_counts <file> [--limit N] --outdir <dir>\n";
    return 2;
  }

  std::filesystem::path outdir(args.outdir);
  {
    std::error_code ec;
    std::filesystem::create_directories(outdir, ec);
  }

  lob::BaseBook book;
  std::vector<lob::TickerCounts> counts;
  std::vector<std::string> symbol_names;
  std::vector<bool> seen;

  // Same geometric growth as book_types.hpp's symbol table and window_seed.hpp's seed table:
  // the locate code is already a dense handle, and locates arrive roughly in order through the
  // morning, so growing by one element at a time would move every table ~8,849 times.
  auto ensure_capacity = [&](uint16_t locate) {
    if (locate >= counts.size()) {
      const size_t want = size_t(locate) + 1;
      const size_t doubled = counts.size() * 2;
      const size_t newsize = want > doubled ? want : doubled;
      counts.resize(newsize);
      symbol_names.resize(newsize);
      seen.resize(newsize, false);
    }
  };

  lob::StripTable aapl_strip(kStripStartNs, kStripEndNs);
  lob::StripTable amd_strip(kStripStartNs, kStripEndNs);
  uint16_t aapl_locate = kNoLocate;
  uint16_t amd_locate = kNoLocate;

  long long n = 0;
  double secs = 0.0;

  try {
    lob::GzReader reader(args.file);
    lob::itch::Msg m;
    const auto t0 = std::chrono::steady_clock::now();
    while ((args.limit < 0 || n < args.limit) && reader.next(m)) {
      ++n;
      ensure_capacity(m.locate);

      if (m.type == 'R') {
        seen[m.locate] = true;
        symbol_names[m.locate] = trim_stock(m.stock);
        if (symbol_names[m.locate] == "AAPL") {
          aapl_locate = m.locate;
        } else if (symbol_names[m.locate] == "AMD") {
          amd_locate = m.locate;
        }
      }

      // The one place this app looks at the book: an execution's actual effect, before it is
      // applied, so an over-execute is counted at what the book will really remove rather than
      // at the message's possibly-inflated claim.
      uint32_t exec_shares = 0;
      if (m.type == 'E' || m.type == 'C') {
        const std::optional<lob::OrderView> ov = book.find(m.ref);
        exec_shares = lob::clamp_exec_shares(m.shares, ov.has_value(),
                                              ov.has_value() ? ov->shares : 0);
      }

      lob::record_counts(counts[m.locate], m, exec_shares);

      if (m.ts >= kStripStartNs && m.ts < kStripEndNs) {
        if (m.locate == aapl_locate) {
          aapl_strip.record(m.ts, m, exec_shares);
        } else if (m.locate == amd_locate) {
          amd_strip.record(m.ts, m, exec_shares);
        }
      }

      book.apply(m);
    }
    const auto t1 = std::chrono::steady_clock::now();
    secs = std::chrono::duration<double>(t1 - t0).count();
  } catch (const std::exception& e) {
    std::cerr << "lob_counts: " << e.what() << "\n";
    return 1;
  }
  const double mmsg_per_s = secs > 0 ? (double(n) / secs) / 1e6 : 0.0;

  // --- itch_counts_by_ticker.csv --------------------------------------------------------------
  {
    std::ofstream csv((outdir / "itch_counts_by_ticker.csv").string(), std::ios::trunc);
    csv << "locate,symbol,msgs_X,msgs_D,msgs_U,msgs_E,msgs_C,msgs_C_printable,msgs_P,"
           "msgs_Q_shares_gt0,shares_AF,shares_U_new,exec_shares_EC,exec_shares_ECP,"
           "exec_shares_ECPQ,oddlot_EC,oddlot_ECP,oddlot_ECPQ,oddlot_EC_printable\n";
    for (size_t locate = 0; locate < counts.size(); ++locate) {
      if (!seen[locate]) continue;
      const lob::TickerCounts& t = counts[locate];
      csv << locate << "," << symbol_names[locate] << "," << t.msgs_X << "," << t.msgs_D << ","
          << t.msgs_U << "," << t.msgs_E << "," << t.msgs_C << "," << t.msgs_C_printable << ","
          << t.msgs_P << "," << t.msgs_Q_shares_gt0 << "," << t.shares_AF << "," << t.shares_U_new
          << "," << t.exec_shares_EC << "," << t.exec_shares_ECP << "," << t.exec_shares_ECPQ
          << "," << t.oddlot_EC << "," << t.oddlot_ECP << "," << t.oddlot_ECPQ << ","
          << t.oddlot_EC_printable << "\n";
    }
  }

  // --- strip_AAPL.csv / strip_AMD.csv ---------------------------------------------------------
  write_strip_csv(outdir / "strip_AAPL.csv", aapl_strip);
  write_strip_csv(outdir / "strip_AMD.csv", amd_strip);

  // --- counts_summary.json: diagnostics, not a pre-registered output ---------------------------
  {
    std::ofstream out((outdir / "counts_summary.json").string(), std::ios::trunc);
    long long tickers_seen = 0;
    for (bool s : seen) {
      if (s) ++tickers_seen;
    }
    out << "{\n";
    out << "  \"app\": \"lob_counts\",\n";
    out << "  \"file\": \"" << json_escape(args.file) << "\",\n";
    out << "  \"outdir\": \"" << json_escape(args.outdir) << "\",\n";
    out << "  \"limit\": " << (args.limit < 0 ? "null" : std::to_string(args.limit)) << ",\n";
    out << "  \"messages\": " << n << ",\n";
    out << "  \"seconds\": " << secs << ",\n";
    out << "  \"mmsg_per_s\": " << mmsg_per_s << ",\n";
    out << "  \"tickers_seen\": " << tickers_seen << ",\n";
    out << "  \"aapl_found\": " << (aapl_locate != kNoLocate ? "true" : "false") << ",\n";
    out << "  \"amd_found\": " << (amd_locate != kNoLocate ? "true" : "false") << ",\n";
    out << "  \"notes\": [\n";
    out << "    \"Counts only: no price, book state or real-derived fixture is written"
           " (PREREG.md Publishing).\",\n";
    out << "    \"Executed shares for E/C are clamped to what the order actually had left"
           " (include/lob/counts.hpp clamp_exec_shares), matching the book's own over-execute"
           " clamp, not the raw message field.\",\n";
    out << "    \"The strip files always exist, with every bucket at zero if the symbol was"
           " never seen in this run (e.g. a short --limit smoke that never reaches the"
           " afternoon); the full, unlimited run is a separate compute job.\",\n";
    out << "    \"WSL2 laptop, shared with other jobs: development numbers, not the headline.\"\n";
    out << "  ]\n";
    out << "}\n";
  }

  std::cout << "messages=" << n << " tickers_seen=";
  {
    long long tickers_seen = 0;
    for (bool s : seen) {
      if (s) ++tickers_seen;
    }
    std::cout << tickers_seen;
  }
  std::cout << " aapl_found=" << (aapl_locate != kNoLocate) << " amd_found="
            << (amd_locate != kNoLocate) << " mmsg_per_s=" << mmsg_per_s << "\n";
  return 0;
}
