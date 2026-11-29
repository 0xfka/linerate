#pragma once
#include <cstdint>
constexpr std::uint32_t hugepage_sz = 1 << 30;  // 1 GiB

enum class block_state {
  EMPTY,      // init state
  PROCESSED,  // TODO: match data processed if parser processed all
  URING_REQUESTED,
  URING_COMPLETED
};
struct bitmap {
  block_state state = block_state::EMPTY;
  std::uint32_t valid_bytes = 0;
};
/* We can go up to queue depth * max sector with 1 PCIe operation to NVMe per
   MQ. Because the core we using doesn't have any job but polling io_uring SQ
   and hardware CQ from NVMe, we should be able to saturate it to it's %100.
   This aism to amortize PCIe latency of talking to the hardware.
 */
constexpr std::uint32_t max_sectors_bytes =
    128 * 1024;  // /sys/block/<device>/queue/max_sectors_kb
constexpr std::uint32_t nr_tags = 255;  // Rb size between NVMe and software
constexpr std::uint32_t max_read_bytes =
    max_sectors_bytes *
    nr_tags;  // max request size that can made per passing pcie
static_assert((max_read_bytes & 4095) == 0,
              "max read not aligned to NVMe sectors"); /* nvme sectors are
typically 512 or 4096 */

// io uring queue depth should be enough to keep all the SQE's even if total
// requested data is equal to the size of total memory.
constexpr unsigned int BLOCK_SZ = ((1UL << 30) / max_read_bytes);