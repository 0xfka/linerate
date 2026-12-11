#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <string>
#include <thread>

#include "../src/bench_stats.hpp"

TEST(bench_stats, prints_parsable_line) {
  unsetenv("LINERATE_PERF_CTL");
  unsetenv("LINERATE_PERF_ACK");
  testing::internal::CaptureStderr();
  {
    ln_bench bench;
    bench.begin();
    bench.end(640, 40960);
  }
  const std::string out = testing::internal::GetCapturedStderr();
  EXPECT_EQ(out.rfind("linerate_stats packets=640 bytes=40960 ns=", 0), 0U)
      << out;
}

/* Plays perf's side of --control fifo:ctl,ack and checks the binary sends
   "enable" before the loop and "disable" after it, waiting for each ack. */
TEST(bench_stats, drives_perf_control_fifo) {
  const std::string dir = testing::TempDir();
  const std::string ctl = dir + "/ln_ctl";
  const std::string ack = dir + "/ln_ack";
  unlink(ctl.c_str());
  unlink(ack.c_str());
  ASSERT_EQ(mkfifo(ctl.c_str(), 0600), 0);
  ASSERT_EQ(mkfifo(ack.c_str(), 0600), 0);
  // Like perf: O_RDWR so neither side blocks on open.
  const int perf_ctl = open(ctl.c_str(), O_RDWR);
  const int perf_ack = open(ack.c_str(), O_RDWR);
  ASSERT_NE(perf_ctl, -1);
  ASSERT_NE(perf_ack, -1);
  setenv("LINERATE_PERF_CTL", ctl.c_str(), 1);
  setenv("LINERATE_PERF_ACK", ack.c_str(), 1);

  std::string received;
  std::thread perf([&] {
    for (int cmds = 0; cmds < 2;) {
      std::array<char, 64> buf{};
      const ssize_t n = read(perf_ctl, buf.data(), buf.size());
      ASSERT_GT(n, 0);
      for (ssize_t i = 0; i < n; ++i) {
        received += buf[i];
        if (buf[i] == '\n') {
          ++cmds;
          ASSERT_EQ(write(perf_ack, "ack\n", 5), 5);
        }
      }
    }
  });
  testing::internal::CaptureStderr();
  {
    ln_bench bench;
    bench.begin();
    bench.end(1, 1);
  }
  testing::internal::GetCapturedStderr();
  perf.join();
  EXPECT_EQ(received, "enable\ndisable\n");

  unsetenv("LINERATE_PERF_CTL");
  unsetenv("LINERATE_PERF_ACK");
  close(perf_ctl);
  close(perf_ack);
  unlink(ctl.c_str());
  unlink(ack.c_str());
}
