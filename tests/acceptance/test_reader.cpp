#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdio>
#include <string>

#include "itch_build.hpp"
#include "lob/reader.hpp"

static void write_file(const std::string& path, const itchb::Bytes& all, bool gz) {
  if (gz) { gzFile f = gzopen(path.c_str(), "wb"); gzwrite(f, all.data(), unsigned(all.size())); gzclose(f); }
  else { FILE* f = std::fopen(path.c_str(), "wb"); std::fwrite(all.data(), 1, all.size(), f); std::fclose(f); }
}

static itchb::Bytes stream() {
  itchb::Bytes all;
  for (auto& b : {itchb::S(1, 'O'), itchb::A(1, 2, 10, 'B', 100, "AAPL", 2000000), itchb::D(1, 3, 10)}) {
    auto f = itchb::framed(b); all.insert(all.end(), f.begin(), f.end());
  }
  return all;
}

TEST(Reader, GzipAndPlainGiveSameMessages) {
  for (bool gz : {true, false}) {
    std::string path = std::string("/tmp/lob_reader_test") + (gz ? ".gz" : ".bin");
    write_file(path, stream(), gz);
    lob::GzReader r(path);
    lob::itch::Msg m;
    ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'S');
    ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'A'); EXPECT_EQ(m.ref, 10u); EXPECT_EQ(r.raw_len(), 36u);
    ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'D');
    EXPECT_FALSE(r.next(m));
    EXPECT_EQ(r.count(), 3u);
    std::remove(path.c_str());
  }
}
