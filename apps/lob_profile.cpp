// lob_profile <file> [--limit N] [--expect profile.json] --out <json>
// Streams an ITCH 5.0 file (gzip or plain), reporting total message count, per-type counts and
// the stock-directory symbol universe. With --expect, compares per-type counts against a prior
// profile.json and exits 1 on any mismatch.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "lob/itch.hpp"
#include "lob/reader.hpp"

namespace {

struct Args {
  std::string file;
  std::string out;
  std::string expect;
  long long limit = -1;  // -1 = unlimited
};

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 2) return false;
  a.file = argv[1];
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--limit" && i + 1 < argc) {
      a.limit = std::stoll(argv[++i]);
    } else if (arg == "--expect" && i + 1 < argc) {
      a.expect = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      a.out = argv[++i];
    } else {
      std::cerr << "unknown arg: " << arg << "\n";
      return false;
    }
  }
  return !a.out.empty();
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

std::string trim_stock(const char* stock8) {
  std::string s(stock8, 8);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

// Minimal reader for a top-level {"<key>": {"<type>": <count>, ...}} object. Tries "types"
// first (data/raw/profile_07302019.json's key, the authoritative per-type profile for the real
// day), then "counts_per_type" (this app's own --out schema, for comparing two of its runs).
// No JSON library is an approved dependency; this is enough for --expect's one
// job: a map from single-character type to an integer count.
std::map<std::string, long long> parse_counts_per_type(const std::string& path, bool& ok) {
  std::map<std::string, long long> result;
  std::ifstream in(path);
  if (!in) {
    ok = false;
    return result;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  std::string text = ss.str();
  ok = true;
  size_t pos = text.find("\"types\"");
  if (pos == std::string::npos) pos = text.find("\"counts_per_type\"");
  if (pos == std::string::npos) return result;
  size_t brace = text.find('{', pos);
  size_t end = text.find('}', brace == std::string::npos ? 0 : brace);
  if (brace == std::string::npos || end == std::string::npos) return result;
  std::string body = text.substr(brace + 1, end - brace - 1);
  size_t i = 0;
  while (i < body.size()) {
    size_t q1 = body.find('"', i);
    if (q1 == std::string::npos) break;
    size_t q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) break;
    std::string key = body.substr(q1 + 1, q2 - q1 - 1);
    size_t colon = body.find(':', q2);
    if (colon == std::string::npos) break;
    size_t numstart = colon + 1;
    size_t numend = body.find_first_of(",}", numstart);
    if (numend == std::string::npos) numend = body.size();
    std::string numstr = body.substr(numstart, numend - numstart);
    try {
      result[key] = std::stoll(numstr);
    } catch (...) {
    }
    i = numend + 1;
  }
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) {
    std::cerr << "usage: lob_profile <file> [--limit N] [--expect profile.json] --out <json>\n";
    return 2;
  }

  std::map<char, long long> counts_per_type;
  std::set<std::string> symbols;
  long long n = 0;
  double secs = 0.0;
  uint64_t unknown_types_skipped = 0;

  try {
    lob::GzReader reader(args.file);
    lob::itch::Msg m;
    auto t0 = std::chrono::steady_clock::now();
    while ((args.limit < 0 || n < args.limit) && reader.next(m)) {
      ++n;
      counts_per_type[m.type]++;
      if (m.type == 'R') symbols.insert(trim_stock(m.stock));
    }
    auto t1 = std::chrono::steady_clock::now();
    secs = std::chrono::duration<double>(t1 - t0).count();
    unknown_types_skipped = reader.unknown_skipped();
  } catch (const std::exception& e) {
    std::cerr << "lob_profile: " << e.what() << "\n";
    return 1;
  }
  double mmsg_per_s = secs > 0 ? (double(n) / secs) / 1e6 : 0.0;

  bool mismatch = false;
  if (!args.expect.empty()) {
    bool ok = false;
    auto expected = parse_counts_per_type(args.expect, ok);
    if (!ok) {
      std::cerr << "cannot read --expect file: " << args.expect << "\n";
      return 1;
    }
    for (auto& [type_str, exp_count] : expected) {
      if (type_str.size() != 1) continue;
      char t = type_str[0];
      auto it = counts_per_type.find(t);
      long long got = (it == counts_per_type.end()) ? 0 : it->second;
      if (got != exp_count) {
        std::cerr << "MISMATCH type '" << t << "': got " << got << " expected " << exp_count << "\n";
        mismatch = true;
      }
    }
  }

  std::filesystem::path out_path(args.out);
  if (out_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
  }
  std::ofstream out(args.out);
  if (!out) {
    std::cerr << "lob_profile: cannot open --out file: " << args.out << "\n";
    return 1;
  }
  out << "{\n";
  out << "  \"file\": \"" << json_escape(args.file) << "\",\n";
  out << "  \"limit\": " << (args.limit < 0 ? "null" : std::to_string(args.limit)) << ",\n";
  out << "  \"message_count\": " << n << ",\n";
  out << "  \"decode_seconds\": " << secs << ",\n";
  out << "  \"decode_mmsg_per_s\": " << mmsg_per_s << ",\n";
  out << "  \"unknown_types_skipped\": " << unknown_types_skipped << ",\n";
  out << "  \"symbol_count\": " << symbols.size() << ",\n";
  out << "  \"symbols\": [";
  {
    bool first = true;
    for (auto& s : symbols) {
      if (!first) out << ", ";
      first = false;
      out << "\"" << json_escape(s) << "\"";
    }
  }
  out << "],\n";
  out << "  \"counts_per_type\": {";
  {
    bool first = true;
    for (auto& [t, c] : counts_per_type) {
      if (!first) out << ", ";
      first = false;
      out << "\"" << t << "\": " << c;
    }
  }
  out << "},\n";
  out << "  \"expect_file\": \"" << json_escape(args.expect) << "\",\n";
  out << "  \"expect_mismatch\": " << (mismatch ? "true" : "false") << "\n";
  out << "}\n";
  out.close();

  std::cout << "messages=" << n << " decode_mmsg_per_s=" << mmsg_per_s << " symbols=" << symbols.size() << "\n";

  return mismatch ? 1 : 0;
}
