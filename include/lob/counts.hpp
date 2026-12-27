#pragma once
// Per-ticker counts for the SEC MIDAS reconciliation and the counts-only
// earnings-night strip (AAPL, AMD). Pure ITCH accounting over one decoded message, plus, for an
// execution (E/C) only, the shares its order had left just before the message is applied -- the
// one pre-registered quantity that cannot be read off the message alone. Everything else here
// (symbol names, the book, I/O) stays in apps/lob_counts.cpp; this header takes no book and does
// no I/O, so it is unit-testable directly against tests/acceptance/itch_build.hpp messages.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "lob/itch.hpp"

namespace lob {

// An odd-lot trade: fewer than 100 shares. Zero is excluded on purpose: an execution the oracle
// would have clamped to nothing (an unknown reference, counted separately by O5) traded no
// shares at all, and counting it as an odd lot would invent a trade that never happened.
inline bool is_odd_lot(uint64_t shares) { return shares > 0 && shares < 100; }

// An E/C's stated shares, clamped to what the order actually had left -- the same clamp
// MapBookT::reduce applies (the base book's rule: "over-execute are clamped"), so the volume
// counted here is the volume the book actually removed, not a feed anomaly's inflated claim. No
// live order at all (an unknown reference) executes zero.
inline uint32_t clamp_exec_shares(uint32_t msg_shares, bool order_found, uint32_t order_shares) {
  if (!order_found) return 0;
  return msg_shares < order_shares ? msg_shares : order_shares;
}

// One ticker's running counts. Column names match PREREG.md "SEC MIDAS reconciliation"'s
// mappings: Cancels (X, D, U), Trades/LitTrades (E, C, C-printable, P, Q-with-shares>0, and the
// three Trades mappings EC / ECP / ECPQ), OddLots (one counter per trade mapping), OrderVol
// (A+F shares, U new shares), TradeVol (executed shares per Trades mapping).
struct TickerCounts {
  uint64_t msgs_X = 0;
  uint64_t msgs_D = 0;
  uint64_t msgs_U = 0;
  uint64_t msgs_E = 0;
  uint64_t msgs_C = 0;
  uint64_t msgs_C_printable = 0;
  uint64_t msgs_P = 0;
  uint64_t msgs_Q_shares_gt0 = 0;

  uint64_t shares_AF = 0;       // OrderVol vs A+F
  uint64_t shares_U_new = 0;    // OrderVol vs A+F+U new shares

  uint64_t exec_shares_EC = 0;    // TradeVol vs Trades(E+C)
  uint64_t exec_shares_ECP = 0;   // TradeVol vs Trades(E+C+P)
  uint64_t exec_shares_ECPQ = 0;  // TradeVol vs Trades(E+C+P+Q-with-shares>0)

  uint64_t oddlot_EC = 0;             // OddLots vs Trades(E+C) and vs LitTrades(E+C)
  uint64_t oddlot_ECP = 0;            // OddLots vs Trades(E+C+P)
  uint64_t oddlot_ECPQ = 0;           // OddLots vs Trades(E+C+P+Q-with-shares>0)
  uint64_t oddlot_EC_printable = 0;   // OddLots vs LitTrades(E+C, printable only)
};

// Folds one decoded message into a ticker's counts. exec_shares is the actual shares an E/C
// removed from the book (clamp_exec_shares); it is ignored for every other message type. An 'E'
// carries no printable field and is always against a displayed order, so it is always lit; a 'C'
// is lit only when its own printable flag is 'Y'.
inline void record_counts(TickerCounts& t, const itch::Msg& m, uint32_t exec_shares) {
  switch (m.type) {
    case 'X':
      ++t.msgs_X;
      break;
    case 'D':
      ++t.msgs_D;
      break;
    case 'U':
      ++t.msgs_U;
      t.shares_U_new += m.shares;
      break;
    case 'A':
    case 'F':
      t.shares_AF += m.shares;
      break;
    case 'E':
      ++t.msgs_E;
      t.exec_shares_EC += exec_shares;
      t.exec_shares_ECP += exec_shares;
      t.exec_shares_ECPQ += exec_shares;
      if (is_odd_lot(exec_shares)) {
        ++t.oddlot_EC;
        ++t.oddlot_ECP;
        ++t.oddlot_ECPQ;
        ++t.oddlot_EC_printable;
      }
      break;
    case 'C':
      ++t.msgs_C;
      t.exec_shares_EC += exec_shares;
      t.exec_shares_ECP += exec_shares;
      t.exec_shares_ECPQ += exec_shares;
      if (is_odd_lot(exec_shares)) {
        ++t.oddlot_EC;
        ++t.oddlot_ECP;
        ++t.oddlot_ECPQ;
      }
      if (m.printable == 'Y') {
        ++t.msgs_C_printable;
        if (is_odd_lot(exec_shares)) ++t.oddlot_EC_printable;
      }
      break;
    case 'P':
      ++t.msgs_P;
      t.exec_shares_ECP += m.shares;
      t.exec_shares_ECPQ += m.shares;
      if (is_odd_lot(m.shares)) {
        ++t.oddlot_ECP;
        ++t.oddlot_ECPQ;
      }
      break;
    case 'Q':
      if (m.cross_shares > 0) {
        ++t.msgs_Q_shares_gt0;
        t.exec_shares_ECPQ += m.cross_shares;
        if (is_odd_lot(m.cross_shares)) ++t.oddlot_ECPQ;
      }
      break;
    default:
      break;
  }
}

// One second's activity for one symbol, over the counts-only earnings-night strip (D2): message
// counts by type and executed volume. No price field -- the publishing rule (PREREG.md) allows
// counts and aggregates only.
struct StripBucket {
  uint64_t msgs_A = 0;
  uint64_t msgs_F = 0;
  uint64_t msgs_E = 0;
  uint64_t msgs_C = 0;
  uint64_t msgs_X = 0;
  uint64_t msgs_D = 0;
  uint64_t msgs_U = 0;
  uint64_t msgs_P = 0;
  uint64_t msgs_Q = 0;
  uint64_t msgs_H = 0;
  uint64_t exec_shares_ECP = 0;  // E+C (clamped) + P executed shares, this second
};

// Per-second buckets for one symbol over [start_ns, end_ns). A message outside that range is
// dropped by record(): the caller (apps/lob_counts.cpp) also uses start/end to decide whether to
// call record() at all, so this is a second line of defence, not the only check.
class StripTable {
 public:
  StripTable(uint64_t start_ns, uint64_t end_ns)
      : start_(start_ns),
        buckets_(end_ns > start_ns ? size_t((end_ns - start_ns + kNs - 1) / kNs) : 0) {}

  size_t size() const { return buckets_.size(); }
  const StripBucket& at(size_t i) const { return buckets_[i]; }
  uint64_t start_ns() const { return start_; }

  void record(uint64_t ts, const itch::Msg& m, uint32_t exec_shares) {
    if (ts < start_) return;
    const size_t idx = size_t((ts - start_) / kNs);
    if (idx >= buckets_.size()) return;
    StripBucket& b = buckets_[idx];
    switch (m.type) {
      case 'A': ++b.msgs_A; break;
      case 'F': ++b.msgs_F; break;
      case 'E': ++b.msgs_E; b.exec_shares_ECP += exec_shares; break;
      case 'C': ++b.msgs_C; b.exec_shares_ECP += exec_shares; break;
      case 'X': ++b.msgs_X; break;
      case 'D': ++b.msgs_D; break;
      case 'U': ++b.msgs_U; break;
      case 'P': ++b.msgs_P; b.exec_shares_ECP += m.shares; break;
      case 'Q': ++b.msgs_Q; break;
      case 'H': ++b.msgs_H; break;
      default: break;
    }
  }

 private:
  static constexpr uint64_t kNs = 1000000000ULL;
  uint64_t start_;
  std::vector<StripBucket> buckets_;
};

}  // namespace lob
