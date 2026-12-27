#pragma once
// Encodes ITCH 5.0 message bodies byte by byte from the Nasdaq spec, so the
// tests do not depend on the decoder they test. Big-endian; header = type(1) locate(2)
// tracking(2) timestamp(6, ns since midnight).
#include <cstdint>
#include <string>
#include <vector>

namespace itchb {
using Bytes = std::vector<uint8_t>;
inline void put(Bytes& b, uint64_t v, int n) { for (int i = n - 1; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i))); }
inline void stock(Bytes& b, const std::string& s) { for (int i = 0; i < 8; ++i) b.push_back(i < int(s.size()) ? uint8_t(s[i]) : uint8_t(' ')); }
inline Bytes hdr(char t, uint16_t loc, uint64_t ts, uint16_t trk = 0) { Bytes b{uint8_t(t)}; put(b, loc, 2); put(b, trk, 2); put(b, ts, 6); return b; }

inline Bytes S(uint64_t ts, char ev) { auto b = hdr('S', 0, ts); b.push_back(uint8_t(ev)); return b; }
inline Bytes H(uint16_t loc, uint64_t ts, const std::string& stk, char state) {
  auto b = hdr('H', loc, ts); stock(b, stk); b.push_back(uint8_t(state)); b.push_back(' '); put(b, 0x20202020, 4); return b; }
inline Bytes R(uint16_t loc, uint64_t ts, const std::string& stk, uint32_t round_lot) {
  auto b = hdr('R', loc, ts); stock(b, stk); b.push_back('Q'); b.push_back('N'); put(b, round_lot, 4);
  b.push_back('N'); b.push_back('C'); b.push_back('Z'); b.push_back(' '); b.push_back('P'); b.push_back('N');
  b.push_back('N'); b.push_back('1'); b.push_back('N'); put(b, 0, 4); b.push_back('N'); return b; }
inline Bytes A(uint16_t loc, uint64_t ts, uint64_t ref, char side, uint32_t sh, const std::string& stk, uint32_t px) {
  auto b = hdr('A', loc, ts); put(b, ref, 8); b.push_back(uint8_t(side)); put(b, sh, 4); stock(b, stk); put(b, px, 4); return b; }
inline Bytes F(uint16_t loc, uint64_t ts, uint64_t ref, char side, uint32_t sh, const std::string& stk, uint32_t px, const std::string& mpid) {
  auto b = A(loc, ts, ref, side, sh, stk, px); b[0] = 'F'; for (int i = 0; i < 4; ++i) b.push_back(uint8_t(mpid[i])); return b; }
inline Bytes E(uint16_t loc, uint64_t ts, uint64_t ref, uint32_t sh, uint64_t match) {
  auto b = hdr('E', loc, ts); put(b, ref, 8); put(b, sh, 4); put(b, match, 8); return b; }
inline Bytes C(uint16_t loc, uint64_t ts, uint64_t ref, uint32_t sh, uint64_t match, char printable, uint32_t px) {
  auto b = hdr('C', loc, ts); put(b, ref, 8); put(b, sh, 4); put(b, match, 8); b.push_back(uint8_t(printable)); put(b, px, 4); return b; }
inline Bytes X(uint16_t loc, uint64_t ts, uint64_t ref, uint32_t sh) { auto b = hdr('X', loc, ts); put(b, ref, 8); put(b, sh, 4); return b; }
inline Bytes D(uint16_t loc, uint64_t ts, uint64_t ref) { auto b = hdr('D', loc, ts); put(b, ref, 8); return b; }
inline Bytes U(uint16_t loc, uint64_t ts, uint64_t oref, uint64_t nref, uint32_t sh, uint32_t px) {
  auto b = hdr('U', loc, ts); put(b, oref, 8); put(b, nref, 8); put(b, sh, 4); put(b, px, 4); return b; }
inline Bytes P(uint16_t loc, uint64_t ts, uint64_t ref, char side, uint32_t sh, const std::string& stk, uint32_t px, uint64_t match) {
  auto b = hdr('P', loc, ts); put(b, ref, 8); b.push_back(uint8_t(side)); put(b, sh, 4); stock(b, stk); put(b, px, 4); put(b, match, 8); return b; }
inline Bytes Q(uint16_t loc, uint64_t ts, uint64_t sh, const std::string& stk, uint32_t px, uint64_t match, char ct) {
  auto b = hdr('Q', loc, ts); put(b, sh, 8); stock(b, stk); put(b, px, 4); put(b, match, 8); b.push_back(uint8_t(ct)); return b; }
inline Bytes framed(const Bytes& body) { Bytes b; put(b, body.size(), 2); b.insert(b.end(), body.begin(), body.end()); return b; }
}  // namespace itchb
