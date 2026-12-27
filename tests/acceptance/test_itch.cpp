#include <gtest/gtest.h>

#include "itch_build.hpp"
#include "lob/itch.hpp"

using lob::itch::Msg;
using lob::itch::decode;

static Msg dec(const itchb::Bytes& b) { Msg m; EXPECT_TRUE(decode(b.data(), b.size(), m)); return m; }

TEST(Itch, BodyLengthsMatchSpec) {
  using lob::itch::body_len;
  EXPECT_EQ(body_len('S'), 12u); EXPECT_EQ(body_len('R'), 39u); EXPECT_EQ(body_len('H'), 25u);
  EXPECT_EQ(body_len('A'), 36u); EXPECT_EQ(body_len('F'), 40u); EXPECT_EQ(body_len('E'), 31u);
  EXPECT_EQ(body_len('C'), 36u); EXPECT_EQ(body_len('X'), 23u); EXPECT_EQ(body_len('D'), 19u);
  EXPECT_EQ(body_len('U'), 35u); EXPECT_EQ(body_len('P'), 44u); EXPECT_EQ(body_len('Q'), 40u);
  EXPECT_EQ(body_len('I'), 50u); EXPECT_EQ(body_len('L'), 26u); EXPECT_EQ(body_len('Y'), 20u);
  EXPECT_EQ(body_len('B'), 19u); EXPECT_EQ(body_len('Z'), 0u);
  EXPECT_EQ(itchb::A(1, 2, 3, 'B', 4, "X", 5).size(), 36u);
  EXPECT_EQ(itchb::U(1, 2, 3, 4, 5, 6).size(), 35u);
  EXPECT_EQ(itchb::P(1, 2, 3, 'B', 4, "X", 5, 6).size(), 44u);
}

TEST(Itch, HeaderAndTimestamp48) {
  uint64_t ts = 0x0000123456789ABCULL;  // fits in 48 bits
  Msg m = dec(itchb::D(513, ts, 7));
  EXPECT_EQ(m.type, 'D'); EXPECT_EQ(m.locate, 513); EXPECT_EQ(m.ts, ts); EXPECT_EQ(m.ref, 7u);
}

TEST(Itch, AddOrderAndAttributed) {
  Msg a = dec(itchb::A(13, 34200000000000ULL, 0x0102030405060708ULL, 'S', 250, "AAPL", 2081500));
  EXPECT_EQ(a.type, 'A'); EXPECT_EQ(a.ref, 0x0102030405060708ULL); EXPECT_EQ(a.side, 'S');
  EXPECT_EQ(a.shares, 250u); EXPECT_EQ(a.price, 2081500u);
  EXPECT_EQ(std::string(a.stock, 8), "AAPL    ");
  Msg f = dec(itchb::F(13, 1, 9, 'B', 100, "AMD", 340000, "GSCO"));
  EXPECT_EQ(f.type, 'F'); EXPECT_EQ(f.ref, 9u); EXPECT_EQ(f.price, 340000u);
}

TEST(Itch, ExecCancelDeleteReplace) {
  Msg e = dec(itchb::E(1, 1, 11, 40, 999)); EXPECT_EQ(e.ref, 11u); EXPECT_EQ(e.shares, 40u); EXPECT_EQ(e.match, 999u);
  Msg c = dec(itchb::C(1, 1, 12, 30, 1000, 'Y', 123456)); EXPECT_EQ(c.shares, 30u); EXPECT_EQ(c.printable, 'Y'); EXPECT_EQ(c.price, 123456u);
  Msg x = dec(itchb::X(1, 1, 13, 5)); EXPECT_EQ(x.ref, 13u); EXPECT_EQ(x.shares, 5u);
  Msg u = dec(itchb::U(1, 1, 14, 15, 77, 4321)); EXPECT_EQ(u.ref, 14u); EXPECT_EQ(u.new_ref, 15u); EXPECT_EQ(u.shares, 77u); EXPECT_EQ(u.price, 4321u);
}

TEST(Itch, TradesSystemAndState) {
  Msg p = dec(itchb::P(2, 1, 0, 'B', 300, "SPY", 2990000, 55)); EXPECT_EQ(p.shares, 300u); EXPECT_EQ(p.price, 2990000u); EXPECT_EQ(p.match, 55u);
  Msg q = dec(itchb::Q(2, 1, 5000000000ULL, "SPY", 2985000, 56, 'O')); EXPECT_EQ(q.cross_shares, 5000000000ULL); EXPECT_EQ(q.price, 2985000u); EXPECT_EQ(q.cross_type, 'O');
  Msg s = dec(itchb::S(1, 'Q')); EXPECT_EQ(s.event, 'Q');
  Msg h = dec(itchb::H(2, 1, "SPY", 'T')); EXPECT_EQ(h.state, 'T'); EXPECT_EQ(std::string(h.stock, 3), "SPY");
  Msg r = dec(itchb::R(2, 1, "SPY", 100)); EXPECT_EQ(r.round_lot, 100u);
}

TEST(Itch, RejectsUnknownAndShort) {
  Msg m;
  itchb::Bytes z{uint8_t('Z'), 0, 0};
  EXPECT_FALSE(decode(z.data(), z.size(), m));
  auto a = itchb::A(1, 1, 1, 'B', 1, "A", 1);
  EXPECT_FALSE(decode(a.data(), a.size() - 1, m));
}
