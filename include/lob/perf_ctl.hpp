#ifndef LOB_PERF_CTL_HPP
#define LOB_PERF_CTL_HPP

// Follow-up pass (finding M4/m2): the control-fifo half of
// `perf stat --delay=-1 --control fifo:ctl,ack` (`man perf-stat`). With `--delay=-1`, perf starts
// every counter OFF and only turns them on/off when it reads "enable\n" / "disable\n" off the
// control fifo, acking each one on the ack fifo. Before this task, narval/bench.sbatch ran a plain
// `perf stat` around the whole lob_bench process -- load, the prefix replay and the post-slice
// decode-only pass included -- which answers "how expensive is reading 4 GB of ITCH into RAM" more
// than "how expensive is the timed slice" (M4). Wrapping only the timed region in enable/disable
// is what fixes that, without changing what the region itself does.
//
// Both fds are opened by the caller (apps/lob_bench.cpp, from --perf-ctl/--perf-ack paths) rather
// than by this header, so the protocol -- which is just read()/write() on two fds -- stays
// testable with a pair of anonymous pipes standing in for the named FIFOs perf itself opens;
// tests/unit/test_perf_ctl.cpp never needs mkfifo or a real perf process.
#include <fcntl.h>
#include <unistd.h>

#include <string>

namespace lob::bench {

struct PerfCtl {
  int ctl_fd = -1;
  int ack_fd = -1;
  bool active() const { return ctl_fd >= 0 && ack_fd >= 0; }
};

// Opens the two FIFO paths named by --perf-ctl/--perf-ack. Empty paths (no --perf-ctl given) leave
// `p` inactive and return true without touching the filesystem: "with no --perf-ctl nothing is
// written" starts here, before perf_ctl_enable/disable are ever called.
inline bool perf_ctl_open(const std::string& ctl_path, const std::string& ack_path, PerfCtl& p,
                           std::string& err) {
  if (ctl_path.empty() || ack_path.empty()) return true;
  p.ctl_fd = ::open(ctl_path.c_str(), O_WRONLY);
  if (p.ctl_fd < 0) {
    err = "perf-ctl: cannot open " + ctl_path;
    return false;
  }
  p.ack_fd = ::open(ack_path.c_str(), O_RDONLY);
  if (p.ack_fd < 0) {
    err = "perf-ctl: cannot open " + ack_path;
    return false;
  }
  return true;
}

inline void perf_ctl_close(PerfCtl& p) {
  if (p.ctl_fd >= 0) ::close(p.ctl_fd);
  if (p.ack_fd >= 0) ::close(p.ack_fd);
  p.ctl_fd = -1;
  p.ack_fd = -1;
}

// Writes `cmd + "\n"` to the control fd, then blocks reading the ack fd one byte at a time until a
// newline. Inactive (no --perf-ctl) is a silent no-op -- the one branch where this never writes a
// byte. `cmd` is always "enable" or "disable" in practice (perf_ctl_enable/disable below), but the
// write/wait pairing is identical for both, so it lives once here.
inline bool perf_ctl_command(PerfCtl& p, const std::string& cmd, std::string& err) {
  if (!p.active()) return true;
  const std::string line = cmd + "\n";
  if (::write(p.ctl_fd, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
    err = "perf-ctl: write(" + cmd + ") failed";
    return false;
  }
  std::string ack;
  char c = 0;
  while (ack.size() < 31) {
    const ssize_t got = ::read(p.ack_fd, &c, 1);
    if (got != 1) {
      err = "perf-ctl: read(ack) failed after " + cmd;
      return false;
    }
    ack.push_back(c);
    if (c == '\n') break;
  }
  if (ack != "ack\n") {
    err = "perf-ctl: unexpected ack \"" + ack + "\" after " + cmd;
    return false;
  }
  return true;
}

inline bool perf_ctl_enable(PerfCtl& p, std::string& err) {
  return perf_ctl_command(p, "enable", err);
}

inline bool perf_ctl_disable(PerfCtl& p, std::string& err) {
  return perf_ctl_command(p, "disable", err);
}

}  // namespace lob::bench

#endif  // LOB_PERF_CTL_HPP
