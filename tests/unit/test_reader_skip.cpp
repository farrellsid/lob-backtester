#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdio>
#include <string>

#include "itch_build.hpp"
#include "lob/reader.hpp"

using lob::itch::Msg;

static void write_file(const std::string& path, const itchb::Bytes& all, bool gz) {
  if (gz) { gzFile f = gzopen(path.c_str(), "wb"); gzwrite(f, all.data(), unsigned(all.size())); gzclose(f); }
  else { FILE* f = std::fopen(path.c_str(), "wb"); std::fwrite(all.data(), 1, all.size(), f); std::fclose(f); }
}

// 'Z' is not in lob::itch::body_len's switch (test_itch.cpp's RejectsUnknownAndShort already
// pins that), so this is a genuinely unknown record, not just an untested-but-known one like
// V/J in test_itch_extra.cpp.
static itchb::Bytes unknown_record(uint16_t loc, uint64_t ts, size_t extra_bytes) {
  auto b = itchb::hdr('Z', loc, ts);
  b.resize(b.size() + extra_bytes, 0xAB);
  return b;
}

static itchb::Bytes stream_with_unknown() {
  itchb::Bytes all;
  for (auto& b : {itchb::A(1, 2, 10, 'B', 100, "AAPL", 2000000), unknown_record(1, 3, 5),
                  itchb::D(1, 4, 20)}) {
    auto f = itchb::framed(b);
    all.insert(all.end(), f.begin(), f.end());
  }
  return all;
}

TEST(ReaderSkip, SkipsUnknownTypeByLengthAndCountsIt) {
  for (bool gz : {true, false}) {
    std::string path = std::string("/tmp/lob_reader_skip_test") + (gz ? ".gz" : ".bin");
    write_file(path, stream_with_unknown(), gz);

    lob::GzReader r(path);
    Msg m;
    ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'A'); EXPECT_EQ(m.ref, 10u);
    ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'D'); EXPECT_EQ(m.ref, 20u);
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.count(), 2u);
    EXPECT_EQ(r.unknown_skipped(), 1u);
    std::remove(path.c_str());
  }
}

TEST(ReaderSkip, TruncatedRecordLengthStillEndsStream) {
  itchb::Bytes all;
  auto known = itchb::framed(itchb::D(1, 2, 10));
  all.insert(all.end(), known.begin(), known.end());
  // A length prefix claiming more body bytes than actually follow in the file.
  itchb::Bytes bad_len{0, 20};
  all.insert(all.end(), bad_len.begin(), bad_len.end());

  std::string path = "/tmp/lob_reader_skip_trunc.bin";
  write_file(path, all, false);

  lob::GzReader r(path);
  Msg m;
  ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'D');
  EXPECT_FALSE(r.next(m));
  EXPECT_EQ(r.unknown_skipped(), 0u);
  std::remove(path.c_str());
}
