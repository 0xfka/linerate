#include <fcntl.h>
#include <liburing.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "common.hpp"
#include "harness.hpp"
#include "hist.hpp"
#include "io.hpp"
#include "memory.hpp"
#include "parser.hpp"
#include "pcapng.hpp"
#include "thread"
#include "uring.hpp"

/* arg1 : pcapng path */
int main(int argc, char* argv[]) {
  pin_to_thread(0);
  LN_CHECK(argc == 2);
  const int fd = open(argv[1], O_RDONLY | O_DIRECT);
  LN_CHECK(fd != -1, errno);
  double_map_hugepage memobj;
  std::byte* mem = memobj;
  const std::uint64_t file_sz = lseek(fd, 0, SEEK_END);
  if (file_sz == static_cast<std::uint64_t>(-1)) return errno;
  LN_CHECK(file_sz >= min_epb_file_sz);

  hugepage_2mib m_memobj;
  auto metadata_mem = static_cast<std::span<std::byte>>(m_memobj);
  auto bm_bytes = metadata_mem.subspan(0, sizeof(block_metadata) * BLOCK_CNT);
  auto pkts_bytes = metadata_mem.subspan(sizeof(block_metadata) * BLOCK_CNT,
                                         sizeof(pkt_data) * batch_pkt);
  telemetry* t_mem = ln_telemetry_map();
  t_mem->meta.magic = telemetry_magic;  // currently useless
  t_mem->meta.file_sz = file_sz;
  pid_t metric_pid = fork();  // probably use jthread,  fork is for learning
  LN_CHECK(metric_pid != -1, errno);
  if (metric_pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    pin_to_thread(3);
    while (t_mem->counters.bytes_processed != t_mem->meta.file_sz) {
      std::printf(
          "pkts=%lu bytes=%lu\n",
          t_mem->counters.total_pkts_found.load(std::memory_order_relaxed),
          t_mem->counters.bytes_processed.load(std::memory_order_relaxed));
      std::uint64_t n = 0;
      for (auto c : t_mem->hist.cycles) n += c;
      if (n) {
        auto total = 0;
        const auto p50_sample = (n * 50 / 100) + 1;
        const auto p99_sample = (n * 99 / 100) + 1;
        auto p50_bucket = 0;
        auto p99_bucket = 0;
        for (auto i = 0; i < HIST_BUCKET_CNT + 2; i++) {
          if (!p50_bucket && total + t_mem->hist.cycles.at(i) >= p50_sample) {
            p50_bucket = i;
          }
          if (!p99_bucket && total + t_mem->hist.cycles.at(i) >= p99_sample) {
            p99_bucket = i;
          }
          total += t_mem->hist.cycles.at(i);
          if (p50_bucket != 0 && p99_bucket != 0) break;
        }
        if (p50_bucket > HIST_BUCKET_CNT + 2 &&
            p99_bucket > HIST_BUCKET_CNT + 2) [[unlikely]]
          abort();
        // TODO: reverse thhe ln_hist_add_data to get the range from bucket
        // index, also report error margin by ±
        /*
        const auto p50 = (p50_bucket -1) >> k, ;
        const auto p99 = ;
        std::printf("p50=[%u, ] p99=[%u, ]\n", p50, 2*p50 -1,  p99, 2*p99 -1);
        */
        std::printf("samples=%lu mean=%lu cycles\n", n, t_mem->hist.total / n);
      }
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    std::printf(
        "pkts=%lu bytes=%lu\n",
        t_mem->counters.total_pkts_found.load(std::memory_order_relaxed),
        t_mem->counters.bytes_processed.load(std::memory_order_relaxed));
    std::uint64_t n = 0;
    for (auto c : t_mem->hist.cycles) n += c;
    if (n)
      std::printf("samples=%lu mean=%lu cycles\n", n, t_mem->hist.total / n);
    std::printf("end\n");
    exit(0);
  }
  auto* bm = reinterpret_cast<block_metadata*>(bm_bytes.data());
  auto* pkts = reinterpret_cast<pkt_data*>(pkts_bytes.data());
  std::uninitialized_value_construct_n(bm, BLOCK_CNT);
  std::uninitialized_value_construct_n(pkts, batch_pkt);

  uring_state Uring(fd, std::span<std::byte>(mem, hugepage_sz),
                    std::span<block_metadata>(bm, BLOCK_CNT));

  /* State machine, by components :
   I/O : REQUESTED/COMPLETED
   Invariants :
   - If received CQE for x block, x must be at REQUESTED state before writing
   completed.
   - If received data is not equal to 1 block len, it must be EOF.
   ...
   PARSER: Current parsed byte ( at hugepage, wraps around )
   We can switch to the second mapping for the remaining bytes required for
   one continuous data. After that, the curr can wrap around to hugepage size.
   To be more clear, it will physically wrap around and read/write to the start
   of the hugepage, with no operations required. Invariants :
   - If Current block != previous block after parsing 1 continuous data, it MUST
   mean we are at the next block.
   - If curr block is not equal to previous after parsing a block,
   the previous one MUST be at COMPLETED ( I/O ) state.
   NETWORK:
   For now, batching packets per block is planned.
   Cases to handle :
   - Packet can be in the block boundary ( first half at x, second at x + 1)
   ...  maybe more in the future.
    */
  std::uint32_t can_parse = 0;
  std::uint32_t parser_curr = 0;
  // TODO: keeping blocks instead of raw bytes should be more efficient
  std::uint64_t file_processed_curr = 0;
  std::uint32_t idx_pkt = 0;
  /* Block state counters. Better than counting with a for loop everytime we
   * need them.
   */
  std::uint16_t block_ct_processed = 0;

  /* received_cqes index is incremented on every uring completed and decremented
  on every increment on can_parse. This allows us to know how much of blocks we
  should check. an example scenario : parser_curr is in the middle of block
  index 5. We received 5 CQE's , 5 to 8, and 11, 13. We can go until 5 to 8.
  Last index is 8. The second CQ arrives. 3 CQE's. 9, 10, 12. Now if we do a
  loop on how many CQE's we received, we would stop at 8 (last index ) + 3(
  received cqe count ) */
  std::uint16_t received_cqes = 0;
  std::uint64_t total_pkts = 0;
  while (file_processed_curr < file_sz) {
    if (const int err = Uring.uring_batch_send_sqe(block_ct_processed); err < 0)
        [[unlikely]]
      return -err;
    received_cqes += Uring.uring_batch_receive_cqe();
    assert(received_cqes <= BLOCK_CNT);
    std::uint32_t parse_until = (can_parse + parser_curr) & (hugepage_sz - 1);
    if (parse_until ==
        0) {  // after this case the second would probably a hit, and if its a
              // miss then 15~ cycles are not a problem, but this branch is a
              // 100% data dependency for all the following work.
      if (block_ct_processed == 0 && can_parse == hugepage_sz) [[likely]] {
        parse_until = can_parse;
      }
    }
    std::uint16_t curr_block = parse_until / bytes_per_block;
    assert((parse_until & (bytes_per_block - 1)) == 0);
    const auto iter_cnt = received_cqes;
    for (auto i = 0; i < iter_cnt; i++) {
      if (bm[curr_block].state != block_state::URING_COMPLETED) {
        break;
      }
      can_parse += bm[curr_block].valid_bytes;
      ++curr_block &= (BLOCK_CNT - 1);
      --received_cqes;
    }

    while (1) {
      if (can_parse < sizeof(struct HeaderBlockPrefix)) break;
      const auto* const prefix =
          std::start_lifetime_as<struct HeaderBlockPrefix>(mem + parser_curr);
      LN_CHECK(prefix->block_total_length >= e_min_block_total_length &&
               (prefix->block_total_length & 3) == 0);
      if (prefix->block_total_length > can_parse) [[unlikely]] {
        LN_CHECK(prefix->block_total_length < hugepage_sz &&
                 "Block is bigger than hugepage");
        break;
      }
      const auto cycle_start = time_start();
      if (prefix->block_total_length <= can_parse) [[unlikely]] {
        std::uint32_t len_end = 0;
        memcpy(
            &len_end,
            (mem + parser_curr) + prefix->block_total_length - sizeof(len_end),
            sizeof(len_end));
        LN_CHECK(prefix->block_total_length == len_end);
      }
      const std::uint8_t block_index_before = parser_curr / bytes_per_block;
      assert(bm[block_index_before].state == block_state::URING_COMPLETED);
      assert(prefix->block_total_length <= can_parse);
      switch (prefix->block_type) {
        case e_shb_block_type:
        case e_idb_block_type:
          break;
        default:  // skipped by length below; invalid types abort
          LN_CHECK(registered_block_type(prefix->block_type) &&
                   prefix->block_type != e_pb_block_type &&
                   prefix->block_type != e_spb_block_type);
          break;
        case e_epb_block_type:
          p_epb(mem + parser_curr, pkts, idx_pkt);
          const auto* const epb =
              std::start_lifetime_as<EnhancedPacketBlock>(mem + parser_curr);
          epb->captured_packet_length != epb->original_packet_length
              ? pkts[idx_pkt].truncated = 1
              : 0;
          LN_CHECK(pkts[idx_pkt].truncated ==
                   0);  // Maybe drop truncated packet support in future ?
          assert(idx_pkt <= batch_pkt);
          pkts[idx_pkt].file_offset = file_processed_curr;
          ++idx_pkt;
          if (idx_pkt == batch_pkt) {
            /*  TODO: TX backend
             *  instead of a static integer, dynamicly batch and send to TX at
             * every block treshold, if all packets inside blocks are parsed. (
             * packet's other half can be at other block practically )
             */
            total_pkts += idx_pkt;
            t_mem->counters.total_pkts_found.store(total_pkts,
                                                   std::memory_order_relaxed);
            t_mem->counters.bytes_processed.store(
                file_processed_curr + prefix->block_total_length,
                std::memory_order_relaxed);
            idx_pkt = 0;
          }
          break;
      }
      parser_curr += prefix->block_total_length;
      parser_curr &= (hugepage_sz - 1);
      file_processed_curr += prefix->block_total_length;
      can_parse -= prefix->block_total_length;
      const std::uint8_t block_index_after = parser_curr / bytes_per_block;
      assert(((parser_curr & (bytes_per_block - 1)) != 0)
                 ? bm[block_index_after].state == block_state::URING_COMPLETED
                 : 1);
      assert(!(block_index_after != block_index_before &&
               block_index_after != (block_index_before + 1 & BLOCK_CNT - 1)) &&
             "index calculation is wrong");

      /* If batched, packets maybe and probably NOT sent ? Maybe batch per
         logical block, instead of a fixed count ? If we send all the packets of
         previous block, when a block boundary is passed, this design should fit
         us better since we don't need to track where the packets were, after
         the network OP is completed.  ?? maybe we have some packet truncated
         between them ? then maybe set a flag ? */
      /* For now, set every block as parsed without TX */
      block_index_after != block_index_before
          ? bm[block_index_before].state = block_state::PROCESSED
          : static_cast<block_state>(0);
      block_index_after != block_index_before ? ++block_ct_processed : 0;
      const auto cycles = time_stop() - cycle_start;
      ln_hist_add_data(cycles, &t_mem->hist);
      assert(block_ct_processed <= BLOCK_CNT);
      assert(can_parse <= hugepage_sz);
      if (Uring.eof_flag && file_processed_curr == file_sz) [[unlikely]] {
        // eof info will be used to send the current batch to TX, which normally
        // waits until next block
        // the last batch is usually partial, so its data is added here
        t_mem->counters.total_pkts_found.store(total_pkts + idx_pkt,
                                               std::memory_order_release);
        t_mem->counters.bytes_processed.store(file_processed_curr,
                                              std::memory_order_release);
        waitpid(metric_pid, nullptr, 0);
        return 0;
      }
      if (can_parse == 0) break;
      assert(file_processed_curr < file_sz);
    }
  }
  std::printf("return without EOF");
  return 255;
}
