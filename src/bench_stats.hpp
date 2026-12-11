#pragma once
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "common.hpp"

/* Measures only the hot loop, never setup (hugepage mmap, io_uring init).

   bench/run.sh starts the binary under
     perf stat -D -1 --control fifo:<ctl>,<ack>
   with LINERATE_PERF_CTL / LINERATE_PERF_ACK set to those FIFO paths, so the
   perf counters start disabled and only count between begin() and end().
   Without those variables only the wall clock is taken.

   end() prints one line to stderr that bench/compare.py parses:
     linerate_stats packets=<n> bytes=<n> ns=<n> */
class ln_bench {
 private:
  int ctl = -1;
  int ack = -1;
  timespec t0{};

  static int open_env(const char* name, int flags) noexcept {
    const char* path = std::getenv(name);
    if (path == nullptr) return -1;
    const int fd = open(path, flags);
    LN_CHECK(fd != -1);
    return fd;
  }
  void perf_cmd(const char* cmd) const noexcept {
    if (ctl == -1) return;
    const auto len = static_cast<ssize_t>(std::strlen(cmd));
    LN_CHECK(write(ctl, cmd, len) == len);
    if (ack == -1) return;
    constexpr std::size_t ack_len = 8;  // perf writes "ack\n\0"
    std::array<char, ack_len> buf{};
    LN_CHECK(read(ack, buf.data(), buf.size()) > 0);
  }

 public:
  ln_bench() noexcept
      : ctl(open_env("LINERATE_PERF_CTL", O_WRONLY)),
        ack(open_env("LINERATE_PERF_ACK", O_RDONLY)) {}
  ~ln_bench() noexcept {
    if (ctl != -1) close(ctl);
    if (ack != -1) close(ack);
  }
  ln_bench(const ln_bench&) = delete;
  ln_bench& operator=(const ln_bench&) = delete;
  ln_bench(ln_bench&&) = delete;
  ln_bench& operator=(ln_bench&&) = delete;

  void begin() noexcept {
    perf_cmd("enable\n");
    clock_gettime(CLOCK_MONOTONIC_RAW, &t0);
  }
  void end(std::uint64_t packets, std::uint64_t bytes) const noexcept {
    timespec t1{};
    clock_gettime(CLOCK_MONOTONIC_RAW, &t1);
    perf_cmd("disable\n");
    constexpr std::int64_t ns_per_s = 1'000'000'000;
    const auto ns = static_cast<std::uint64_t>(
        ((t1.tv_sec - t0.tv_sec) * ns_per_s) + (t1.tv_nsec - t0.tv_nsec));
    std::fprintf(stderr, "linerate_stats packets=%llu bytes=%llu ns=%llu\n",
                 static_cast<unsigned long long>(packets),
                 static_cast<unsigned long long>(bytes),
                 static_cast<unsigned long long>(ns));
  }
};
