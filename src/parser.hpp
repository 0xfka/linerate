#include <span>

#include "pcapng.hpp"

constexpr std::uint8_t batch_pkt = 64;
// p_ = parser
struct pkt_data {
  std::span<std::byte> sp{};
  // temp for validating
  std::uint8_t truncated = 0;  // flag
  std::uint64_t file_offset = 0;
};

/* Enhanced packet block
   The main structure that holds the packet data.

   If returns 1, send batch via TX */
[[gnu::always_inline]] inline std::uint8_t p_epb(std::byte* p, pkt_data* pkts,
                                                 std::uint32_t& idx_pkt) {
  const auto* epb = std::start_lifetime_as<EnhancedPacketBlock>(p);
  pkts[idx_pkt].sp =
      std::span(p + sizeof(EnhancedPacketBlock), epb->captured_packet_length);
  return idx_pkt == batch_pkt;
}
