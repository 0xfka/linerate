#include <liburing.h>
#include <liburing/io_uring.h>

#include <cstdint>
#include <cstdlib>

#include "io.hpp"
inline void init_uring(const int fd, io_uring& ring, std::uint8_t* virt) {
  io_uring_params conf = {};
  // IOPOLL polls which core will receive the CQ. Because the SQ is sent by
  // our polling core, this core also polls for IO.
  conf.flags =
      IORING_SETUP_SQPOLL /* Poll SQ instead of waiting for a syscall
                              to pick up */
      | IORING_SETUP_SQ_AFF /* affinity */ |
      IORING_SETUP_IOPOLL /* TODO(doc): Maybe document IOPOLL requirements, such
                             as filesystem. BTRFS was not supported and XFS is
                             used for the pcap file.*/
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
  iovec iovecs = {.iov_base = virt, .iov_len = hugepage_sz * 2};
  err = io_uring_register_buffers(&ring, &iovecs, 1);
  if (err != 0) [[unlikely]] {
    abort();
  }
}