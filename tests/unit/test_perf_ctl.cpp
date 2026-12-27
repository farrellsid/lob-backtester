// Follow-up pass (finding M4/m2): the perf stat `--control fifo:ctl,ack` protocol lob_bench must
// speak so Narval's perf times the timed slice only. Before this task narval/bench.sbatch wrapped
// a plain `perf stat` around the WHOLE lob_bench process -- load, the prefix replay and the
// post-slice decode-only pass included (M4) -- which answers "how expensive is reading 4 GB of
// ITCH into RAM" more than "how expensive is the timed slice". `perf stat --delay=-1 --control
// fifo:ctl,ack` starts every counter OFF and leaves it to the monitored program to say when to
// start/stop counting, by writing "enable"/"disable" to the control fifo and waiting for an "ack"
// line back on the ack fifo each time (see `man perf-stat`, "CSV FORMAT" / "CONTROL FIFO").
//
// This file pins include/lob/perf_ctl.hpp's half of that protocol with a pair of anonymous pipes
// standing in for the two named FIFOs perf itself would open: a pipe shares read()/write()
// semantics with a FIFO for this purpose, so no mkfifo and no real perf process is needed.
#include <gtest/gtest.h>

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "lob/perf_ctl.hpp"

namespace {

// ctl_write/ack_read are the ends lob_bench itself holds (PerfCtl); ctl_read/ack_write are the
// ends a real perf process would hold on the other side of the two named FIFOs.
struct FakeFifoPair {
  int ctl_read = -1, ctl_write = -1;
  int ack_read = -1, ack_write = -1;

  FakeFifoPair() {
    int ctl[2] = {-1, -1};
    int ack[2] = {-1, -1};
    if (::pipe(ctl) != 0 || ::pipe(ack) != 0) std::abort();
    ctl_read = ctl[0];
    ctl_write = ctl[1];
    ack_read = ack[0];
    ack_write = ack[1];
  }
  ~FakeFifoPair() {
    for (int fd : {ctl_read, ctl_write, ack_read, ack_write}) {
      if (fd >= 0) ::close(fd);
    }
  }
  FakeFifoPair(const FakeFifoPair&) = delete;
  FakeFifoPair& operator=(const FakeFifoPair&) = delete;

  lob::bench::PerfCtl as_perf_ctl() const {
    lob::bench::PerfCtl p;
    p.ctl_fd = ctl_write;
    p.ack_fd = ack_read;
    return p;
  }
};

std::string read_line(int fd) {
  std::string out;
  char c = 0;
  while (out.size() < 64 && ::read(fd, &c, 1) == 1) {
    out.push_back(c);
    if (c == '\n') break;
  }
  return out;
}

void write_all(int fd, const std::string& s) {
  const ssize_t wrote = ::write(fd, s.data(), s.size());
  (void)wrote;
}

}  // namespace

TEST(PerfCtl, EnableWritesEnableAndWaitsForAck) {
  FakeFifoPair fifo;
  lob::bench::PerfCtl p = fifo.as_perf_ctl();
  ASSERT_TRUE(p.active());

  // The stand-in "perf" side only acks after a delay, so a helper that returned before the ack
  // arrived would pass a test that never actually blocked.
  std::thread acker([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    write_all(fifo.ack_write, "ack\n");
  });

  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(lob::bench::perf_ctl_enable(p, err)) << err;
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  acker.join();

  EXPECT_GE(elapsed, std::chrono::milliseconds(30))
      << "perf_ctl_enable must block on the ack, not return as soon as it writes \"enable\"";
  EXPECT_EQ(read_line(fifo.ctl_read), "enable\n");
}

TEST(PerfCtl, DisableWritesDisableAndWaitsForAck) {
  FakeFifoPair fifo;
  lob::bench::PerfCtl p = fifo.as_perf_ctl();

  std::thread acker([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    write_all(fifo.ack_write, "ack\n");
  });

  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(lob::bench::perf_ctl_disable(p, err)) << err;
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  acker.join();

  EXPECT_GE(elapsed, std::chrono::milliseconds(30))
      << "perf_ctl_disable must block on the ack too";
  EXPECT_EQ(read_line(fifo.ctl_read), "disable\n");
}

// The exact bracket the timed slice gets in apps/lob_bench.cpp: enable, (the slice happens here,
// no perf-ctl traffic), disable -- each a write of its command plus a wait for one ack.
TEST(PerfCtl, EnableThenDisableBracketTheSliceInOrder) {
  FakeFifoPair fifo;
  lob::bench::PerfCtl p = fifo.as_perf_ctl();
  std::string err;

  write_all(fifo.ack_write, "ack\n");
  ASSERT_TRUE(lob::bench::perf_ctl_enable(p, err)) << err;
  EXPECT_EQ(read_line(fifo.ctl_read), "enable\n");

  // "the timed slice" would run here; nothing is written to either fifo while it does.

  write_all(fifo.ack_write, "ack\n");
  ASSERT_TRUE(lob::bench::perf_ctl_disable(p, err)) << err;
  EXPECT_EQ(read_line(fifo.ctl_read), "disable\n");
}

TEST(PerfCtl, AnUnexpectedAckLineFails) {
  FakeFifoPair fifo;
  lob::bench::PerfCtl p = fifo.as_perf_ctl();
  write_all(fifo.ack_write, "nope\n");
  std::string err;
  EXPECT_FALSE(lob::bench::perf_ctl_enable(p, err));
  EXPECT_FALSE(err.empty());
}

// --perf-ctl/--perf-ack absent: perf_ctl_open with empty paths leaves the struct inactive, and
// neither command writes a byte anywhere -- the one case where the helper touches no fd at all.
TEST(PerfCtl, WithNoPerfCtlNothingIsWritten) {
  lob::bench::PerfCtl p;
  std::string err;
  EXPECT_TRUE(lob::bench::perf_ctl_open("", "", p, err));
  EXPECT_FALSE(p.active());
  EXPECT_TRUE(lob::bench::perf_ctl_enable(p, err));
  EXPECT_TRUE(lob::bench::perf_ctl_disable(p, err));
}

TEST(PerfCtl, OpenFailsCleanlyOnAMissingFifoPath) {
  lob::bench::PerfCtl p;
  std::string err;
  EXPECT_FALSE(lob::bench::perf_ctl_open("data/processed/no_such_ctl_fifo",
                                         "data/processed/no_such_ack_fifo", p, err));
  EXPECT_FALSE(err.empty());
  EXPECT_FALSE(p.active());
}
