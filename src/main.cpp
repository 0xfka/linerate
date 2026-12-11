#include <errno.h>
#include <fcntl.h>
#include <liburing.h>  // TODO: we really need 2 of io_uring libs ?
#include <liburing/io_uring.h>
#include <linux/memfd.h>
#include <stdio.h>  // fopen syscall
#include <string.h>
#include <sys/mman.h>  // hugepages
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <print>

#include "bench_stats.hpp"
#include "common.hpp"
#include "io.hpp"
#include "memory.cpp"
#include "parser.hpp"
#include "pcapng.hpp"
#include "uring.hpp"

/* arg1 : pcapng path */
int main(int argc, char* argv[]) {
  if (argc != 2) [[unlikely]] {
    return EINVAL;
  }
  const int fd = open(argv[1], O_RDONLY | O_DIRECT);
  if (fd == -1) [[unlikely]] {
    return errno;
  }
  std::uint8_t* virt = nullptr;
  double_map_hugepage(virt);

  const ulong file_sz = lseek(fd, 0, SEEK_END);
  if (file_sz == (ulong)-1) return errno;
  io_uring ring{};
  init_uring(fd, ring, virt);
  ln_bench bench;
  std::uint64_t pkt_cnt = 0;
  bench.begin();
  sqe = io_uring_get_sqe(&ring);
  ulong read;
  std::uint32_t file_curr = 0;
  read = hugepage_sz + file_curr > file_sz ? file_sz - file_curr : hugepage_sz;
  io_uring_prep_read_fixed(sqe, 0, mem, read, file_curr, 0);
  file_curr += read;
  io_uring_sqe_set_flags(sqe, IOSQE_FIXED_FILE);
  io_uring_submit(&ring);
  err = io_uring_wait_cqe(&ring, &cqe);
  if (err != 0) [[unlikely]] {
    return err;  // if not zero, res is invalid.
  }
  if (cqe->res < 0) [[unlikely]] {
    return -cqe->res;
  }
  std::array<std::span<const uint8_t>, 64> pkts;
  std::uint32_t truncated_pkt_cnt = 0;
  std::uint8_t idx_pkt = 0;  //  batch idx, if 64, send to TX
  // is this generated a jump table ?
  HeaderBlockPrefix*& prefix = (HeaderBlockPrefix*&)p;
  switch (prefix->block_type) {
    case e_shb_block_type:
      p += prefix->block_total_length;
      break;
    case e_idb_block_type:
      p += prefix->block_total_length;
      break;
    case e_epb_block_type:
      std::uint8_t send = p_epb(p, pkts, truncated_pkt_cnt, idx_pkt);
      ++pkt_cnt;
      EnhancedPacketBlock* epb = (EnhancedPacketBlock*)p;
      p += epb->block_total_length;
      /* This check cannot be branchless because writing to TX of a NIC cannot
         safely execute. This path will only be true at every 64 packets, at the
         exact 64th iter. Leftover packets after all the pcapng is parsed can be
         handled at another check. This code should be easy to predict for the
         branch predictor after learned, there's no compiler hints that says
         "enter this branch every 64th time you saw it" as researched.
      */
      if (send == 1) {
        // Send the packets to TX
        idx_pkt = 0;
      }
  }
  bench.end(pkt_cnt, file_sz);
  return 0;
}
