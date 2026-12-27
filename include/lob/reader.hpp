#pragma once
// Streams [2-byte big-endian length][body] ITCH records from a file via zlib's gzFile. zlib's
// gz* functions transparently pass through a non-gzip file unchanged, so one reader handles
// both the raw (test) and gzip-compressed (real data) inputs without a format flag.
#include <zlib.h>

#include <cstdint>
#include <stdexcept>
#include <string>

#include "lob/itch.hpp"

namespace lob {

class GzReader {
 public:
  explicit GzReader(const std::string& path, unsigned gzbuffer_size = 1u << 20) {
    file_ = gzopen(path.c_str(), "rb");
    if (!file_) throw std::runtime_error("GzReader: cannot open " + path);
    gzbuffer(file_, gzbuffer_size);
  }
  ~GzReader() {
    if (file_) gzclose(file_);
  }
  GzReader(const GzReader&) = delete;
  GzReader& operator=(const GzReader&) = delete;

  // Reads and decodes the next record into m. An unknown type is skipped by its 2-byte length
  // prefix and counted (unknown_skipped()), not treated as end of stream. Returns false on
  // clean EOF or a record whose length runs past the end of the input.
  bool next(itch::Msg& m) {
    for (;;) {
      uint8_t len_buf[2];
      int n = gzread(file_, len_buf, 2);
      if (n != 2) return false;
      uint16_t blen = uint16_t((uint16_t(len_buf[0]) << 8) | len_buf[1]);
      if (blen == 0) return false;  // body_ is sized to uint16_t's full range, so no upper check
      int r = gzread(file_, body_, blen);
      if (r != int(blen)) return false;
      raw_len_ = blen;
      if (!itch::decode(body_, blen, m)) {
        // decode() only fails here when body_len(type) == 0 (unknown type): blen bytes were
        // already requested and fully read, so the "len < blen" branch never fires.
        ++unknown_skipped_;
        continue;
      }
      ++count_;
      return true;
    }
  }

  size_t raw_len() const { return raw_len_; }
  uint64_t count() const { return count_; }
  uint64_t unknown_skipped() const { return unknown_skipped_; }

  // The exact body bytes of the last successful next() (before any length prefix), valid until
  // the next call. Lets a re-framing pass (apps/lob_split.cpp) write out the identical bytes it
  // read rather than re-encoding them from the decoded Msg, which would risk losing a field
  // itch::decode() does not parse.
  const uint8_t* raw() const { return body_; }

 private:
  gzFile file_ = nullptr;
  uint8_t body_[65536];
  size_t raw_len_ = 0;
  uint64_t count_ = 0;
  uint64_t unknown_skipped_ = 0;
};

}  // namespace lob
