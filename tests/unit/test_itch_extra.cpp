#include <gtest/gtest.h>

#include <cstdio>
#include <string>

#include "itch_build.hpp"
#include "lob/itch.hpp"
#include "lob/reader.hpp"

using lob::itch::body_len;
using lob::itch::decode;
using lob::itch::Msg;

// Header-only types: not covered by tests/acceptance/test_itch.cpp (itch_build.hpp has no
// builder for them), but they appear in the real sample day's profile (I, L, Y, B directly;
// V and J are the two types the locked test's body_len list omits entirely — see
// include/lob/itch.hpp's comment on body_len). A header + zero-padding to body_len must decode
// without touching bytes past the message.
static itchb::Bytes header_only(char type, uint16_t loc, uint64_t ts) {
  auto b = itchb::hdr(type, loc, ts);
  b.resize(body_len(type), 0);
  return b;
}

TEST(ItchExtra, HeaderOnlyTypesDecodeHeaderFields) {
  for (char t : {'I', 'L', 'Y', 'B', 'V', 'J'}) {
    auto b = header_only(t, 42, 0x0000123456789ULL);
    Msg m;
    ASSERT_TRUE(decode(b.data(), b.size(), m)) << "type " << t;
    EXPECT_EQ(m.type, t);
    EXPECT_EQ(m.locate, 42);
    EXPECT_EQ(m.ts, 0x0000123456789ULL);
  }
}

TEST(ItchExtra, HeaderOnlyTypesRejectTruncatedBuffer) {
  for (char t : {'I', 'L', 'Y', 'B', 'V', 'J'}) {
    auto b = header_only(t, 1, 1);
    b.pop_back();
    Msg m;
    EXPECT_FALSE(decode(b.data(), b.size(), m)) << "type " << t;
  }
}

TEST(ReaderExtra, StreamsHeaderOnlyTypesWithoutTruncatingTheRest) {
  itchb::Bytes all;
  for (auto& body : {itchb::S(1, 'O'), header_only('V', 3, 2), header_only('J', 4, 3),
                      itchb::D(1, 5, 10)}) {
    auto f = itchb::framed(body);
    all.insert(all.end(), f.begin(), f.end());
  }
  std::string path = "/tmp/lob_itch_extra_test.bin";
  { FILE* f = std::fopen(path.c_str(), "wb"); std::fwrite(all.data(), 1, all.size(), f); std::fclose(f); }

  lob::GzReader r(path);
  Msg m;
  ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'S');
  ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'V'); EXPECT_EQ(r.raw_len(), body_len('V'));
  ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'J'); EXPECT_EQ(r.raw_len(), body_len('J'));
  ASSERT_TRUE(r.next(m)); EXPECT_EQ(m.type, 'D'); EXPECT_EQ(m.ref, 10u);
  EXPECT_FALSE(r.next(m));
  EXPECT_EQ(r.count(), 4u);
  std::remove(path.c_str());
}
