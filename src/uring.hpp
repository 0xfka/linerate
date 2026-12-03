#pragma once
#include <liburing.h>
#include <liburing/io_uring.h>

#include <boost/align/is_aligned.hpp>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "io.hpp"
class uring_state {
 private:
  const std::uint64_t f_sz = 0;
  std::span<std::byte> mem;
  std::span<block_metadata> bm;  // sz 128 struct
  const std::uint32_t block_sz;
  io_uring ring{};
  io_uring_sqe* sqe = nullptr;
  std::uint16_t block_ct_init = 0;

  // maybe hold block ID for following ;
  std::uint32_t last_requested = 0;  // inside mem
  std::uint64_t file_req_curr = 0;

 public:
  explicit uring_state(const int fd, std::span<std::byte> virt,
                       std::uint32_t block_cnt,
                       std::span<block_metadata> block_meta)
      : f_sz(lseek(fd, 0, SEEK_END)),
        mem(virt),
        bm(block_meta),
        block_sz(virt.size_bytes() / block_cnt),
        block_ct_init(block_cnt) {
    assert(boost::alignment::is_aligned(mem.data(), 4096));
    io_uring_params conf = {};
    // IOPOLL polls which core will receive the CQ. Because the SQ is sent by
    // our polling core, this core also polls for IO.
    conf.flags =
        IORING_SETUP_SQPOLL /* Poll SQ instead of waiting for a syscall
                                to pick up */
        | IORING_SETUP_SQ_AFF /* affinity */ |
        IORING_SETUP_IOPOLL /* TODO(doc): Maybe document IOPOLL requirements,
                               such as filesystem. BTRFS was not supported and
                               XFS is used for the pcap file.*/
        | IORING_SETUP_SINGLE_ISSUER;
    conf.sq_thread_cpu = 2;
    conf.sq_thread_idle = UINT32_MAX;
    int err = io_uring_queue_init_params(BLOCK_CNT, &ring, &conf);
    if (err != 0) [[unlikely]] {
      abort();
    }
    if (io_uring_register_files(&ring, &fd, 1) != 0) [[unlikely]] {
      abort();
    }
    iovec iovecs = {.iov_base = mem.data(), .iov_len = mem.size() * 2};
    err = io_uring_register_buffers(&ring, &iovecs, 1);
    if (err != 0) [[unlikely]] {
      abort();
    }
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
  [[gnu::always_inline]] void uring_batch_send_cqe(
      std::uint16_t block_ct_processed) noexcept {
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
      assert((last_requested & (block_sz - 1)) == 0 &&
             "Request offset is not on a block boundary");
      io_uring_prep_read_fixed(sqe, 0, mem.data() + last_requested, block_sz,
                               file_req_curr, 0);
      file_req_curr += block_sz;
      const std::uint16_t block_idx = last_requested / block_sz;
      bm[block_idx].state == block_state::INIT ? block_ct_init-- : 0;
      bm[block_idx].state == block_state::PROCESSED ? block_ct_processed-- : 0;
      bm[block_idx].state = block_state::URING_REQUESTED;

      assert(last_requested + block_sz < (mem.size_bytes() * 2) &&
             "Read request out of memory boundary");
      last_requested += block_sz;
      last_requested &= (mem.size_bytes() - 1);
      io_uring_sqe_set_flags(sqe, IOSQE_FIXED_FILE);
      io_uring_sqe_set_data64(sqe, block_idx);
    }
    io_uring_submit(&ring);
  }
  // Returns valid CQE count
  [[gnu::always_inline]] inline std::uint16_t uring_batch_receive_cqe() {
    // Check available CQ's
    const std::uint16_t cnt_cqe = io_uring_cq_ready(&ring);
    std::array<io_uring_cqe*, BLOCK_CNT> batch_cqes{};
    const std::uint16_t num =
        io_uring_peek_batch_cqe(&ring, batch_cqes.data(), cnt_cqe);
    assert(num >= 0);
    assert(num == cnt_cqe || num < BLOCK_CNT && "CQ count doesn't match");

    /* Problem : Given sz is 1 GiB, and 1 read is 32 MiB, since
       CQE's are async, following scenario is possible :
       cqe[1] = start offset : 32 MiB stop offset : 64 MiB, ready to process.
       cqe[2] = start offset : 0 MiB, stop offset : 32 MiB, ''
       In this case, the parse should be end of second block, but to keep the
       track, we have metadata for every block.
       The loop needs to increase until it sees a byte not ready to parse,
       which can happen because ;
       valid bytes != block capacity. only legal on EOF.
       The second block is NOT at completed state.
     */
    for (std::uint32_t i = 0; i < cnt_cqe; i++) {
      const unsigned int curr_block_idx = batch_cqes[i]->user_data;
      assert(batch_cqes[i]->res > 0);
      assert(bm[curr_block_idx].state == block_state::URING_REQUESTED);
      bm[curr_block_idx].state = block_state::URING_COMPLETED;
      bm[curr_block_idx].valid_bytes = batch_cqes[i]->res;
      assert(bm[curr_block_idx].valid_bytes != block_sz
                 ? !(bm[curr_block_idx + 1 & (BLOCK_CNT - 1)].valid_bytes > 0)
                 : 1 && "Block after EOF has valid data");
      assert(batch_cqes[i]->res < block_sz
                 ? file_req_curr + batch_cqes[i]->res == f_sz
                 : 1);
      io_uring_cqe_seen(&ring, batch_cqes[i]);
    }
    return cnt_cqe;
  }
};