#pragma once
#include <cstdint>
#ifdef NDEBUG
constexpr std::uint32_t hugepage_sz = 1 << 30;
#else
constexpr std::uint32_t hugepage_sz = 1 << 21;
#endif

enum class block_state : std::uint8_t {
  INIT,
  PROCESSED,
  URING_REQUESTED,
  URING_COMPLETED
};

// Each block is hugepage_sz / BLOCK_CNT bytes, filled by one io_uring read.
struct block_metadata {
  block_state state = block_state::INIT;
  std::uint32_t valid_bytes = 0;
};
/* We can go up to queue depth * max sector with 1 PCIe operation to NVMe per
   MQ. Because the core we are using doesn't have any job but polling io_uring
   SQ and hardware CQ from NVMe, we should be able to saturate it to it's %100.
   This aims to amortize PCIe latency of talking to the hardware.
   // hardcoded NVMe specs because fetching that values at runtime will prevent
   the compiler from hardcoding them to binary.
 */

// io uring queue depth should be enough to keep all the SQE's even if total
// requested data is equal to the size of total memory.
constexpr std::uint32_t BLOCK_CNT = 128;  // placeholder
constexpr std::uint32_t max_sectors_bytes =
    128 * 1024;  // /sys/block/<device>/queue/max_sectors_kb
constexpr std::uint32_t nr_tags = 255;  // Rb size between NVMe and software
constexpr std::uint32_t max_read_per_pcie_req =
    max_sectors_bytes *
    nr_tags;  // max request size that can made per passing pcie
constexpr std::uint32_t bytes_per_block = hugepage_sz / BLOCK_CNT;
static_assert((bytes_per_block & 4095) == 0,
              "max read not aligned to NVMe sectors"); /* nvme sectors are
typically 512 or 4096 */
static_assert((hugepage_sz % bytes_per_block) == 0,
              "read is not a multiple of hugepage");
static_assert(bytes_per_block < max_read_per_pcie_req,
              "request size higher than 1 pcie operation can fetch in flight");
