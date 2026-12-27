#pragma once
// Nasdaq TotalView-ITCH 5.0 message decoder. Big-endian wire format; every message starts
// with type(1) locate(2) tracking(2) timestamp(6, ns since midnight) (tests/acceptance/
// itch_build.hpp builds messages byte-for-byte from the same spec this decodes).
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace lob::itch {

inline uint16_t be16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }

inline uint32_t be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline uint64_t be48(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 6; ++i) v = (v << 8) | p[i];
  return v;
}

inline uint64_t be64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}

struct Msg {
  char type = 0;
  uint16_t locate = 0;
  uint16_t tracking = 0;
  uint64_t ts = 0;
  uint64_t ref = 0;      // order reference (A/F/E/C/X/D; U: old reference)
  uint64_t new_ref = 0;  // U: new order reference
  char side = 0;         // A/F/P
  uint32_t shares = 0;   // A/F/E/C/X/U
  char stock[8] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};  // A/F/R/H/P/Q
  uint32_t price = 0;    // A/F/C/U/P/Q
  uint64_t match = 0;    // E/C/P/Q
  char printable = 0;    // C
  char event = 0;        // S
  char state = 0;        // H
  uint32_t round_lot = 0;      // R
  uint64_t cross_shares = 0;   // Q
  char cross_type = 0;         // Q
};

// Total message length in bytes, including the 1-byte type field (the length Nasdaq's spec
// table lists for each message). 0 means an unknown/unsupported type.
//
// 'V' and 'J' are not in tests/acceptance/test_itch.cpp's locked list (that test only checks
// the 16 types itch_build.hpp can build) but both occur in data/raw/profile_07302019.json's
// per-type counts for this sample day (1 and 2 messages respectively). Without them, decode()
// would reject those two records and GzReader::next() would read them as EOF, silently
// truncating every message after the first one — a correctness bug that would only show up on
// the real file, not in any locked test.
inline uint16_t body_len(char type) {
  switch (type) {
    case 'S': return 12;
    case 'R': return 39;
    case 'H': return 25;
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    case 'P': return 44;
    case 'Q': return 40;
    case 'I': return 50;
    case 'L': return 26;
    case 'Y': return 20;
    case 'B': return 19;
    case 'V': return 35;  // MWCB Decline Level
    case 'J': return 35;  // LULD Auction Collar
    default: return 0;
  }
}

// Decodes one message body (type byte first, no length prefix). Returns false if the type is
// unknown or len is shorter than the spec's body length for that type.
inline bool decode(const uint8_t* data, size_t len, Msg& m) {
  if (len < 1) return false;
  char type = char(data[0]);
  uint16_t blen = body_len(type);
  if (blen == 0 || len < blen) return false;

  m = Msg{};
  m.type = type;
  m.locate = be16(data + 1);
  m.tracking = be16(data + 3);
  m.ts = be48(data + 5);

  switch (type) {
    case 'S':
      m.event = char(data[11]);
      break;
    case 'R':
      std::memcpy(m.stock, data + 11, 8);
      m.round_lot = be32(data + 21);
      break;
    case 'H':
      std::memcpy(m.stock, data + 11, 8);
      m.state = char(data[19]);
      break;
    case 'A':
    case 'F':
      m.ref = be64(data + 11);
      m.side = char(data[19]);
      m.shares = be32(data + 20);
      std::memcpy(m.stock, data + 24, 8);
      m.price = be32(data + 32);
      break;
    case 'E':
      m.ref = be64(data + 11);
      m.shares = be32(data + 19);
      m.match = be64(data + 23);
      break;
    case 'C':
      m.ref = be64(data + 11);
      m.shares = be32(data + 19);
      m.match = be64(data + 23);
      m.printable = char(data[31]);
      m.price = be32(data + 32);
      break;
    case 'X':
      m.ref = be64(data + 11);
      m.shares = be32(data + 19);
      break;
    case 'D':
      m.ref = be64(data + 11);
      break;
    case 'U':
      m.ref = be64(data + 11);
      m.new_ref = be64(data + 19);
      m.shares = be32(data + 27);
      m.price = be32(data + 31);
      break;
    case 'P':
      m.ref = be64(data + 11);
      m.side = char(data[19]);
      m.shares = be32(data + 20);
      std::memcpy(m.stock, data + 24, 8);
      m.price = be32(data + 32);
      m.match = be64(data + 36);
      break;
    case 'Q':
      m.cross_shares = be64(data + 11);
      std::memcpy(m.stock, data + 19, 8);
      m.price = be32(data + 27);
      m.match = be64(data + 31);
      m.cross_type = char(data[39]);
      break;
    case 'I':
    case 'L':
    case 'Y':
    case 'B':
    case 'V':
    case 'J':
    default:
      // Header-only for now: no test or downstream consumer (the day profile, the base book) reads
      // their body fields, and body_len already bounds-checks the record.
      break;
  }
  return true;
}

}  // namespace lob::itch
