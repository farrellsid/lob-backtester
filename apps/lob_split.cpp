// lob_split <file> [--limit N] --outdir <dir>
//
// One streaming pass over an ITCH 5.0 day (gzip or plain) that writes, under <dir>:
//   prefix.itch       every message with ts < 10:00:00 ET, framed exactly as in the source
//   slice.itch        every message with 10:00:00 <= ts < 11:00:00 ET, same framing
//   window_seeds.csv  per-locate (locate, center, source) by PREREG.md's "Windows (no
//                      hindsight)" rule, computed from prefix messages only
//   split.json        message counts per file, and seeded/unseeded locate counts
//
// Nothing after 11:00:00 ET is read unless --limit stops the pass first: neither the two files
// nor the window seeds need it, and skipping it keeps the full, unlimited run well under
// the rest of the day's message count. The window-seed precedence and "first one wins" rules
// live in lob/window_seed.hpp, unit-tested on their own; this app only supplies the facts (a
// cross price, a best-bid/best-ask pair, an add price) already filtered to the right message
// type and time window, and reuses lob::BaseBook for book state rather than re-deriving best
// bid/ask some other way.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "lob/base_book.hpp"
#include "lob/itch.hpp"
#include "lob/reader.hpp"
#include "lob/window_seed.hpp"

namespace {

// ITCH timestamps are ns since midnight ET (PREREG.md). 09:30:00 is the earliest a mid/add seed
// may be taken from (no hindsight before the regular session starts); 10:00:00 ends the untimed
// prefix; 11:00:00 ends the timed slice, past which this pass reads nothing it needs.
constexpr uint64_t kMarketOpenNs = 34200ULL * 1000000000ULL;
constexpr uint64_t kPrefixEndNs = 36000ULL * 1000000000ULL;
constexpr uint64_t kSliceEndNs = 39600ULL * 1000000000ULL;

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

// A/F/E/C/X/D/U are the only message types book_types.hpp's apply_msg routes to an order
// mutation (book_types.hpp); only these can make a symbol's best bid/ask change, so only these
// are worth re-checking for the "first two-sided displayed quote" mid-seed.
bool mutates_book(char type) {
  switch (type) {
    case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U':
      return true;
    default:
      return false;
  }
}

void write_frame(std::ofstream& out, const uint8_t* body, uint16_t len) {
  uint8_t len_buf[2] = {uint8_t(len >> 8), uint8_t(len & 0xFF)};
  out.write(reinterpret_cast<const char*>(len_buf), 2);
  out.write(reinterpret_cast<const char*>(body), len);
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_split <file> [--limit N] --outdir <dir>\n";
    return 2;
  }

  std::filesystem::path outdir(args.outdir);
  {
    std::error_code ec;
    std::filesystem::create_directories(outdir, ec);
  }

  // A large explicit buffer (set before open(), since pubsetbuf is a no-op once a filebuf is
  // associated with a file) cuts the write() syscall count enormously versus libstdc++'s small
  // default: this file is written one small frame (2-byte length + ~20-50 byte body) at a time,
  // and data/ is a junction onto a Windows drive (E:), where each cross-filesystem syscall costs
  // more than on the WSL-native build tree.
  constexpr size_t kStreamBufBytes = 1 << 20;
  std::vector<char> prefix_buf(kStreamBufBytes), slice_buf(kStreamBufBytes);
  std::ofstream prefix_out;
  prefix_out.rdbuf()->pubsetbuf(prefix_buf.data(), prefix_buf.size());
  prefix_out.open((outdir / "prefix.itch").string(), std::ios::binary | std::ios::trunc);
  std::ofstream slice_out;
  slice_out.rdbuf()->pubsetbuf(slice_buf.data(), slice_buf.size());
  slice_out.open((outdir / "slice.itch").string(), std::ios::binary | std::ios::trunc);
  if (!prefix_out || !slice_out) {
    std::cerr << "lob_split: cannot open output files under " << args.outdir << "\n";
    return 1;
  }

  lob::BaseBook book;
  lob::WindowSeedTable seeds;

  long long n = 0;
  long long prefix_count = 0;
  long long slice_count = 0;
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
      if (m.ts >= kSliceEndNs) {
        stopped_reason = "slice_end";
        break;
      }

      if (m.ts < kPrefixEndNs) {
        write_frame(prefix_out, reader.raw(), uint16_t(reader.raw_len()));
        ++prefix_count;

        if (m.type == 'R') seeds.mark_seen(m.locate);
        book.apply(m);

        if (m.type == 'Q' && m.cross_type == 'O') {
          seeds.note_cross(m.locate, m.price);
        } else if (m.ts >= kMarketOpenNs) {
          if (m.type == 'A' || m.type == 'F') seeds.note_add(m.locate, m.price);
          if (mutates_book(m.type)) {
            const lob::LevelView bid = book.best(m.locate, 'B');
            const lob::LevelView ask = book.best(m.locate, 'S');
            if (bid.count > 0 && ask.count > 0) seeds.note_mid(m.locate, bid.price, ask.price);
          }
        }
      } else {
        write_frame(slice_out, reader.raw(), uint16_t(reader.raw_len()));
        ++slice_count;
      }
    }
    const auto t1 = std::chrono::steady_clock::now();
    secs = std::chrono::duration<double>(t1 - t0).count();
  } catch (const std::exception& e) {
    std::cerr << "lob_split: " << e.what() << "\n";
    return 1;
  }
  prefix_out.close();
  slice_out.close();
  const double mmsg_per_s = secs > 0 ? (double(n) / secs) / 1e6 : 0.0;

  // --- window_seeds.csv: one row per locate seen via an 'R' Stock Directory message in the
  // prefix (the same symbol-universe definition apps/lob_profile.cpp uses), center blank when
  // the locate has no seed at all.
  long long seeded_cross = 0, seeded_mid = 0, seeded_add = 0, unseeded = 0, total_seen = 0;
  {
    std::ofstream csv((outdir / "window_seeds.csv").string(), std::ios::trunc);
    csv << "locate,center,source\n";
    for (size_t locate = 0; locate < seeds.capacity(); ++locate) {
      const lob::WindowSeed* s = seeds.find(uint16_t(locate));
      if (s == nullptr || !s->seen) continue;
      ++total_seen;
      const lob::SeedSource src = s->source();
      csv << locate << ",";
      if (src == lob::SeedSource::kNone) {
        ++unseeded;
      } else {
        csv << s->center();
        if (src == lob::SeedSource::kCross) ++seeded_cross;
        else if (src == lob::SeedSource::kMid) ++seeded_mid;
        else ++seeded_add;
      }
      csv << "," << lob::seed_source_name(src) << "\n";
    }
  }
  const long long seeded = seeded_cross + seeded_mid + seeded_add;

  std::ofstream out((outdir / "split.json").string(), std::ios::trunc);
  if (!out) {
    std::cerr << "lob_split: cannot open split.json under " << args.outdir << "\n";
    return 1;
  }
  out << "{\n";
  out << "  \"app\": \"lob_split\",\n";
  out << "  \"file\": \"" << json_escape(args.file) << "\",\n";
  out << "  \"outdir\": \"" << json_escape(args.outdir) << "\",\n";
  out << "  \"limit\": " << (args.limit < 0 ? "null" : std::to_string(args.limit)) << ",\n";
  out << "  \"messages_read\": " << n << ",\n";
  out << "  \"stopped_reason\": \"" << stopped_reason << "\",\n";
  out << "  \"windows\": {\n";
  out << "    \"market_open_ns\": " << kMarketOpenNs << ",\n";
  out << "    \"prefix_end_ns\": " << kPrefixEndNs << ",\n";
  out << "    \"slice_end_ns\": " << kSliceEndNs << "\n";
  out << "  },\n";
  out << "  \"files\": {\n";
  out << "    \"prefix_messages\": " << prefix_count << ",\n";
  out << "    \"slice_messages\": " << slice_count << "\n";
  out << "  },\n";
  out << "  \"seconds\": " << secs << ",\n";
  out << "  \"mmsg_per_s\": " << mmsg_per_s << ",\n";
  out << "  \"locates\": {\n";
  out << "    \"seen\": " << total_seen << ",\n";
  out << "    \"seeded\": " << seeded << ",\n";
  out << "    \"unseeded\": " << unseeded << ",\n";
  out << "    \"by_source\": {\"cross\": " << seeded_cross << ", \"mid\": " << seeded_mid
      << ", \"add\": " << seeded_add << ", \"none\": " << unseeded << "}\n";
  out << "  },\n";
  out << "  \"notes\": [\n";
  out << "    \"Window seed rule: PREREG.md Windows -- opening cross price,"
         " else midpoint of the first two-sided displayed quote at or after 09:30:00, else the"
         " first displayed add at or after 09:30:00, else none. All seeds come from messages"
         " before 10:00:00 ET.\",\n";
  out << "    \"'seen' locates are those named by an 'R' Stock Directory message in the prefix,"
         " the same universe apps/lob_profile.cpp counts.\",\n";
  out << "    \"The +/-10% / 4096-tick window sizing is C-fast's, not this app's: this file"
         " reports only the seed center and its source.\",\n";
  out << "    \"WSL2 laptop, shared with other jobs: development numbers, not the headline.\"\n";
  out << "  ]\n";
  out << "}\n";
  out.close();

  std::cout << "messages=" << n << " stopped=" << stopped_reason
            << " prefix_messages=" << prefix_count << " slice_messages=" << slice_count
            << " locates_seen=" << total_seen << " seeded=" << seeded
            << " unseeded=" << unseeded << " mmsg_per_s=" << mmsg_per_s << "\n";
  return 0;
}
