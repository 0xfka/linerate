#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>

#include "../src/common.hpp"
#include "../src/io.hpp"
#include "../src/memory.hpp"
#include "../src/uring.hpp"

/* uring_state uses IOPOLL, which needs O_DIRECT on a filesystem that supports
 polled I/O, which can be c checked at struct file_operations under
 fs/<filesystem>/<filesystem>_file.c at kernel source code. Iopoll is NOT
 defined if not supported.  and the file is required for init. Will probably
 self-host CI for tests of io_uring. */
static const char* uring_test_file() {
  return std::getenv("LINERATE_URING_FILE");
}

constexpr std::size_t page_sz = 1UL << 21;
constexpr std::size_t block_sz = page_sz / BLOCK_CNT;

class uring_test : public ::testing::Test {
 protected:
  int fd = -1;
  std::uint64_t file_sz = 0;
  std::optional<double_map_hugepage<page_sz>> memobj;
  std::byte* mem = nullptr;
  std::array<block_metadata, BLOCK_CNT> bm{};
  std::optional<uring_state> ring;

  void SetUp() override {
    if (uring_test_file() == nullptr) {
      GTEST_SKIP() << "LINERATE_URING_FILE is not set";
    }
    fd = open(uring_test_file(), O_RDONLY | O_DIRECT);
    if (fd == -1) {
      GTEST_SKIP() << "cannot open " << uring_test_file();
    }
    file_sz = lseek(fd, 0, SEEK_END);
    if (file_sz < page_sz) {
      GTEST_SKIP() << uring_test_file() << " is smaller than one full buffer";
    }
    memobj.emplace();
    mem = *memobj;
    ring.emplace(fd, std::span<std::byte>(mem, page_sz), BLOCK_CNT,
                 std::span<block_metadata>(bm));
  }

  std::uint32_t wait_for_completions(const std::uint32_t expect_cqe_cnt,
                                     const std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::uint32_t received_cqe_cnt = 0;
    while (received_cqe_cnt < expect_cqe_cnt &&
           std::chrono::steady_clock::now() < deadline) {
      received_cqe_cnt += ring->uring_batch_receive_cqe();
    }
    return received_cqe_cnt == expect_cqe_cnt;
  }
};

TEST_F(uring_test, first_send_requests_all_blocks) {
  std::uint16_t block_ct_processed = 0;
  ring->uring_batch_send_sqe(block_ct_processed);
  ASSERT_EQ(wait_for_completions(BLOCK_CNT, std::chrono::seconds(2)), 1);
}

TEST_F(uring_test, all_blocks_complete_and_match_file) {
  std::uint16_t block_ct_processed = 0;
  ring->uring_batch_send_sqe(block_ct_processed);
  ASSERT_EQ(wait_for_completions(BLOCK_CNT, std::chrono::seconds(2)), 1);

  const ln_fd fdobj(uring_test_file());
  const auto plain = static_cast<const int>(fdobj);
  ASSERT_NE(plain, -1);
  static std::array<std::byte, block_sz> expect_storage;
  std::span<std::byte> expect(expect_storage);
  std::memset(expect.data(), 9, expect.size_bytes());
  for (std::uint64_t idx = 0; idx < BLOCK_CNT; ++idx) {
    EXPECT_EQ(bm[idx].state, block_state::URING_COMPLETED);
    EXPECT_EQ(bm[idx].valid_bytes, expect.size_bytes());
    ASSERT_EQ(pread(plain, expect.data(), expect.size_bytes(),
                    idx * expect.size_bytes()),
              block_sz);
    EXPECT_EQ(
        std::memcmp(mem + (idx * block_sz), expect.data(), expect.size_bytes()),
        0);
  }
  close(plain);
}
