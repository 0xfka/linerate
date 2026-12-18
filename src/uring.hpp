#pragma once
#include <liburing.h>
#include <liburing/io_uring.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common.hpp"
#include "io.hpp"
class uring_state {
 private:
  const std::uint64_t f_sz = 0;
  std::span<std::byte> mem;
  std::span<block_metadata> bm;  // sz 128 struct
  io_uring ring{};
  io_uring_sqe* sqe = nullptr;
  std::uint16_t block_ct_init = BLOCK_CNT;

  std::uint8_t next_block_to_request = 0;
  std::uint64_t file_req_curr = 0;

 public:
  std::uint8_t eof_flag = 0;
  explicit uring_state(const int fd, std::span<std::byte> virt,
                       std::span<block_metadata> block_meta)
      : f_sz(lseek(fd, 0, SEEK_END)), mem(virt), bm(block_meta) {
    LN_CHECK(f_sz != static_cast<std::uint64_t>(-1), errno);
    assert((reinterpret_cast<std::uintptr_t>(mem.data()) & (4096 - 1)) == 0);
    io_uring_params conf = {};
    conf.flags = IORING_SETUP_SQPOLL /* Poll SQ instead of waiting for a syscall
                                         to pick up */
                 | IORING_SETUP_SQ_AFF /* affinity */ |
#ifdef NDEBUG
                 // busy-poll for completions instead of waiting for IRQs
                 IORING_SETUP_IOPOLL |
#endif  // requires grub configuration and supported FS to run.
                 IORING_SETUP_SINGLE_ISSUER;
    conf.sq_thread_cpu = 2;
    conf.sq_thread_idle = UINT32_MAX;
    int err = io_uring_queue_init_params(BLOCK_CNT, &ring, &conf);
    LN_CHECK(err == 0, err);
    err = io_uring_register_files(&ring, &fd, 1);
    LN_CHECK(err == 0, err);
    iovec iovecs = {.iov_base = mem.data(), .iov_len = mem.size()};
    err = io_uring_register_buffers(&ring, &iovecs, 1);
    LN_CHECK(err == 0, err);
  }
  ~uring_state() noexcept {
    io_uring_unregister_buffers(&ring);
    io_uring_unregister_files(&ring);
    io_uring_queue_exit(&ring);
  }
  uring_state(const uring_state&) = delete;
  uring_state& operator=(const uring_state&) = delete;
  uring_state(uring_state&&) = delete;
  uring_state& operator=(uring_state&&) = delete;
  // Returns 0, or -errno if io_uring_submit fails
  [[gnu::always_inline]] int uring_batch_send_sqe(
      std::uint16_t& block_ct_processed) noexcept {
    if (eof_flag) [[unlikely]]
      return 0;
    const std::uint32_t sq_left = io_uring_sq_space_left(&ring);
    const std::uint32_t required_sqe_cnt = block_ct_processed + block_ct_init;
    assert(required_sqe_cnt <= BLOCK_CNT &&
           "Calculated SQ cannot be bigger than total block count");

    const std::uint32_t iter =
        sq_left >= required_sqe_cnt ? required_sqe_cnt : 0;
    for (std::uint32_t i = 0; i < iter; i++) {
      sqe = io_uring_get_sqe(&ring);
      assert(sqe != nullptr &&
             "SQE is NULL. Required SQ count doesn't matches the iteration.");
      io_uring_prep_read_fixed(
          sqe, 0, mem.data() + (next_block_to_request * bytes_per_block),
          bytes_per_block, file_req_curr, 0);
      file_req_curr += file_req_curr + bytes_per_block < f_sz
                           ? bytes_per_block
                           : f_sz - file_req_curr;
      file_req_curr == f_sz ? ++eof_flag : 0;  // TODO: Handle EOF
      assert(eof_flag == 1 || eof_flag == 0);
      bm[next_block_to_request].state == block_state::INIT ? block_ct_init--
                                                           : 0;
      bm[next_block_to_request].state == block_state::PROCESSED
          ? block_ct_processed--
          : 0;
      bm[next_block_to_request].state = block_state::URING_REQUESTED;
      io_uring_sqe_set_data64(sqe, next_block_to_request);
      // INCREMENT MUST BE AFTER EVERYTHING THAT REQUIRES THE INDEX.
      ++next_block_to_request;
      next_block_to_request &= (BLOCK_CNT - 1);
      io_uring_sqe_set_flags(sqe, IOSQE_FIXED_FILE);
      if (eof_flag) [[unlikely]] {
        break;
      }
    }
    const int ret = io_uring_submit(&ring);
    return ret < 0 ? ret : 0;
  }
  // Returns valid CQE count
  [[gnu::always_inline]] inline std::uint16_t uring_batch_receive_cqe() {
    // Check available CQ's
    const std::uint16_t cnt_cqe = io_uring_cq_ready(&ring);
    std::array<io_uring_cqe*, BLOCK_CNT> batch_cqes{};
    const std::uint16_t num =
        io_uring_peek_batch_cqe(&ring, batch_cqes.data(), cnt_cqe);
    assert(num == cnt_cqe || num < BLOCK_CNT && "CQ count doesn't match");

    /* Problem : Given 1 read is 1 block, since
       CQE's are async, following scenario is possible :
       cqe[1] = block 1, ready to process.
       cqe[2] = block 0, ''
       In this case, the parse should be end of second block, but to keep the
       track, we have metadata for every block.
       The loop needs to increase until it sees a byte not ready to parse,
       which can happen because ;
       valid bytes != block capacity. only legal on EOF.
       The second block is NOT at completed state.
     */
    for (std::uint32_t i = 0; i < cnt_cqe; i++) {
      const unsigned int curr_block_idx = batch_cqes[i]->user_data;
      LN_CHECK(batch_cqes[i]->res > 0, batch_cqes[i]->res);
      assert(bm[curr_block_idx].state == block_state::URING_REQUESTED);
      bm[curr_block_idx].state = block_state::URING_COMPLETED;
      bm[curr_block_idx].valid_bytes = batch_cqes[i]->res;
      io_uring_cqe_seen(&ring, batch_cqes[i]);
    }
    return cnt_cqe;
  }
};