/* pcapng generator for linerate FIFO-order validation.

   usage : pcapng_gen --size <GiB>
   output: ./generated_<MMDD>_<HHMM><UTC offset>.pcapng (local time)

   File : SHB | IDB | EPB | EPB | ...   (1 interface, Ethernet, snaplen 0xffff)
   Frame (EPB packet data), length uniform in [1500, 3000]:
     Eth(14) | IPv4(20) | UDP(8) | magic u32 | seq u64 | garbage | magic u32
   Everything that only depends on the frame length is built at compile time.

   Memory: one 16 MiB ring of 2 MiB ring pages (+1 spill page for the EPB
   crossing the ring end), in normal memory: the disk is the bottleneck, so
   hugepages aren't needed. Every full ring page is one write_fixed SQE; SQEs
   are submitted in batches while generation continues on the next pages. */
#include <fcntl.h>
#include <liburing.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "../src/common.hpp"
#include "../src/pcapng.hpp"
#include "../third_party/fastrange.h"

namespace {

/* ---- ring / io ---- */
constexpr std::uint32_t page_sz = 1U << 21;  // 2 MiB ring page, one write
constexpr std::uint32_t ring_pages = 8;      // 16 MiB ring
constexpr std::uint32_t batch_pages = 2;     // 4 MiB per submit
constexpr std::uint64_t ring_sz = std::uint64_t{page_sz} * ring_pages;
constexpr std::uint64_t map_sz = ring_sz + page_sz;  // + spill page
constexpr std::uint32_t dio_align = 4096;            // O_DIRECT len/offset
static_assert(std::has_single_bit(ring_pages));
static_assert(ring_pages % batch_pages == 0, "a batch never wraps the ring");

/* ---- packet ---- */
constexpr std::uint32_t min_frame = 1500;
constexpr std::uint32_t max_frame = 3000;
constexpr std::uint32_t frame_cnt = max_frame - min_frame + 1;
constexpr std::uint32_t pkt_magic = 0x54524E4C;  // "LNRT" in memory (LE)

constexpr std::uint32_t epb_hdr_sz = sizeof(EnhancedPacketBlock);
constexpr std::uint32_t eth_sz = 14;
constexpr std::uint32_t ipv4_sz = 20;
constexpr std::uint32_t udp_sz = 8;
constexpr std::uint32_t magic_off = epb_hdr_sz + eth_sz + ipv4_sz + udp_sz;
constexpr std::uint32_t seq_off = magic_off + sizeof(pkt_magic);
constexpr std::uint32_t prefix_sz = seq_off;  // compile-time part of an EPB

static_assert(sizeof(SectionHeaderBlock) == 24);
static_assert(sizeof(InterfaceDescriptionBlock) == 16);
static_assert(sizeof(EnhancedPacketBlock) == 28);
static_assert(seq_off + sizeof(std::uint64_t) + sizeof(pkt_magic) <=
              min_frame + epb_hdr_sz);

// EPB: header | frame padded to 4 | trailing block_total_length
[[gnu::always_inline]] constexpr std::uint32_t epb_total(
    std::uint32_t frame) noexcept {
  return epb_hdr_sz + ((frame + 3) & ~3U) + sizeof(std::uint32_t);
}
constexpr std::uint32_t max_epb = epb_total(max_frame);
static_assert(max_epb < page_sz, "an EPB crosses at most one page boundary");

/* ---- compile-time byte builders ---- */
consteval void put_le16(std::uint8_t* p, std::uint16_t v) {
  p[0] = v & 0xff;
  p[1] = v >> 8;
}
consteval void put_le32(std::uint8_t* p, std::uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (v >> (8 * i)) & 0xff;
}
consteval void put_be16(std::uint8_t* p, std::uint16_t v) {
  p[0] = v >> 8;
  p[1] = v & 0xff;
}

constexpr std::uint32_t shb_sz = sizeof(SectionHeaderBlock) + 4;
constexpr std::uint32_t idb_sz = sizeof(InterfaceDescriptionBlock) + 4;
constexpr std::uint32_t file_hdr_sz = shb_sz + idb_sz;

// SHB + IDB, no options.
consteval std::array<std::uint8_t, file_hdr_sz> make_file_hdr() {
  std::array<std::uint8_t, file_hdr_sz> b{};
  std::uint8_t* shb = b.data();
  put_le32(shb + 0, e_shb_block_type);
  put_le32(shb + 4, shb_sz);
  put_le32(shb + 8, e_byte_order_magic);
  put_le16(shb + 12, 1);                        // major
  put_le16(shb + 14, 0);                        // minor
  for (int i = 16; i < 24; i++) shb[i] = 0xff;  // section length -1
  put_le32(shb + 24, shb_sz);

  std::uint8_t* idb = shb + shb_sz;
  put_le32(idb + 0, e_idb_block_type);
  put_le32(idb + 4, idb_sz);
  put_le16(idb + 8, 1);  // LINKTYPE_ETHERNET
  put_le16(idb + 10, 0);
  put_le32(idb + 12, 0x0000ffff);  // snaplen
  put_le32(idb + 16, idb_sz);
  return b;
}
constexpr auto file_hdr = make_file_hdr();

consteval std::uint16_t ipv4_csum(const std::uint8_t* ip) {
  std::uint32_t sum = 0;
  for (std::uint32_t i = 0; i < ipv4_sz; i += 2)
    sum += (ip[i] << 8) | ip[i + 1];
  while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
  return static_cast<std::uint16_t>(~sum);
}

// EPB header | Eth | IPv4 | UDP | start magic, for one frame length.
consteval std::array<std::uint8_t, prefix_sz> make_prefix(std::uint32_t frame) {
  std::array<std::uint8_t, prefix_sz> b{};
  put_le32(&b[0], e_epb_block_type);
  put_le32(&b[4], epb_total(frame));
  // interface id 0, timestamp 0
  put_le32(&b[20], frame);  // captured length
  put_le32(&b[24], frame);  // original length

  std::uint8_t* eth = &b[epb_hdr_sz];
  constexpr std::uint8_t dst[6] = {0x02, 0, 0, 0, 0, 0x02};  // locally admin.
  constexpr std::uint8_t src[6] = {0x02, 0, 0, 0, 0, 0x01};
  for (int i = 0; i < 6; i++) eth[i] = dst[i];
  for (int i = 0; i < 6; i++) eth[6 + i] = src[i];
  put_be16(eth + 12, 0x0800);  // IPv4

  std::uint8_t* ip = eth + eth_sz;
  ip[0] = 0x45;  // v4, IHL 5
  put_be16(ip + 2, frame - eth_sz);
  ip[8] = 64;  // TTL
  ip[9] = 17;  // UDP
  constexpr std::uint8_t ip_src[4] = {10, 0, 0, 1};
  constexpr std::uint8_t ip_dst[4] = {10, 0, 0, 2};
  for (int i = 0; i < 4; i++) ip[12 + i] = ip_src[i];
  for (int i = 0; i < 4; i++) ip[16 + i] = ip_dst[i];
  put_be16(ip + 10, ipv4_csum(ip));

  std::uint8_t* udp = ip + ipv4_sz;
  put_be16(udp + 0, 9000);  // src port
  put_be16(udp + 2, 9001);  // dst port
  put_be16(udp + 4, frame - eth_sz - ipv4_sz);
  // UDP checksum 0: "not computed", valid for IPv4 (payload is garbage).

  put_le32(&b[magic_off], pkt_magic);
  return b;
}

constexpr auto epb_prefix = [] {
  std::array<std::array<std::uint8_t, prefix_sz>, frame_cnt> t{};
  for (std::uint32_t i = 0; i < frame_cnt; i++)
    t[i] = make_prefix(min_frame + i);
  return t;
}();

/* ---- hot path ---- */
[[gnu::always_inline]] inline std::uint64_t splitmix64(
    std::uint64_t& s) noexcept {
  std::uint64_t z = (s += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

// Writes one EPB at p, returns its block_total_length.
[[gnu::always_inline]] inline std::uint32_t emit_epb(
    std::byte* p, std::uint64_t seq, std::uint32_t frame) noexcept {
  constexpr std::uint32_t zero = 0;
  const std::uint32_t total = epb_total(frame);
  std::byte* const frame_end = p + epb_hdr_sz + frame;
  std::memcpy(p, epb_prefix[frame - min_frame].data(), prefix_sz);
  std::memcpy(p + seq_off, &seq, sizeof(seq));
  std::memcpy(frame_end - sizeof(pkt_magic), &pkt_magic, sizeof(pkt_magic));
  // 0-3 pad bytes; the trailer store below overwrites any overlap.
  std::memcpy(frame_end, &zero, sizeof(zero));
  std::memcpy(p + total - sizeof(total), &total, sizeof(total));
  return total;
}

/* ---- io_uring writer: per-page in-flight state ---- */
class uring_writer {
 private:
  io_uring ring{};
  std::byte* const mem;
  std::uint64_t file_off = 0;
  std::uint32_t in_flight = 0;
  std::uint32_t pending = 0;  // full pages generated, not yet submitted
  std::array<std::uint8_t, ring_pages> busy{};

  // user_data = len << 32 | page
  [[gnu::always_inline]] inline void prep_write(std::uint32_t page,
                                                std::uint32_t len) noexcept {
    io_uring_sqe* sqe = io_uring_get_sqe(&ring);
    assert(sqe != nullptr && "SQ smaller than ring pages");
    assert(busy[page] == 0);
    io_uring_prep_write_fixed(sqe, 0, mem + std::uint64_t{page} * page_sz, len,
                              file_off, 0);
    io_uring_sqe_set_flags(sqe, IOSQE_FIXED_FILE);
    io_uring_sqe_set_data64(sqe, (std::uint64_t{len} << 32) | page);
    file_off += len;
    busy[page] = 1;
    ++in_flight;
  }
  [[gnu::always_inline]] inline void complete(io_uring_cqe* cqe) noexcept {
    const std::uint32_t page = cqe->user_data & 0xffffffff;
    const std::uint32_t len = cqe->user_data >> 32;
    LN_CHECK(cqe->res >= 0, cqe->res);
    LN_CHECK(static_cast<std::uint32_t>(cqe->res) == len);
    assert(busy[page] == 1);
    busy[page] = 0;
    --in_flight;
    io_uring_cqe_seen(&ring, cqe);
  }
  void reap_ready() noexcept {
    std::array<io_uring_cqe*, ring_pages> cqes{};
    const unsigned n = io_uring_peek_batch_cqe(&ring, cqes.data(), ring_pages);
    for (unsigned i = 0; i < n; i++) complete(cqes[i]);
  }
  void wait_one() noexcept {
    io_uring_cqe* cqe = nullptr;
    const int rc = io_uring_wait_cqe(&ring, &cqe);
    LN_CHECK(rc == 0, rc);
    complete(cqe);
  }

 public:
  uring_writer(const int fd, std::byte* ring_mem) noexcept : mem(ring_mem) {
    io_uring_params conf = {};
    // Same setup as linerate's reader (src/uring.hpp).
    conf.flags = IORING_SETUP_SQPOLL | IORING_SETUP_SQ_AFF |
#ifdef NDEBUG
                 IORING_SETUP_IOPOLL |
#endif  // requires grub configuration and supported FS to run.
                 IORING_SETUP_SINGLE_ISSUER;
    conf.sq_thread_cpu = 2;
    conf.sq_thread_idle = UINT32_MAX;
    int rc = io_uring_queue_init_params(ring_pages, &ring, &conf);
    LN_CHECK(rc == 0, rc);
    rc = io_uring_register_files(&ring, &fd, 1);
    LN_CHECK(rc == 0, rc);
    iovec iov = {.iov_base = mem, .iov_len = map_sz};
    rc = io_uring_register_buffers(&ring, &iov, 1);
    LN_CHECK(rc == 0, rc);
  }
  ~uring_writer() noexcept {
    io_uring_unregister_buffers(&ring);
    io_uring_unregister_files(&ring);
    io_uring_queue_exit(&ring);
  }
  uring_writer(const uring_writer&) = delete;
  uring_writer& operator=(const uring_writer&) = delete;
  uring_writer(uring_writer&&) = delete;
  uring_writer& operator=(uring_writer&&) = delete;

  // Blocks only if the page's previous write hasn't completed yet.
  [[gnu::always_inline]] inline void wait_free(std::uint32_t page) noexcept {
    if (busy[page] == 0) [[likely]]
      return;
    reap_ready();
    while (busy[page] != 0) wait_one();
  }

  // Page is fully generated; submits once batch_pages are pending.
  [[gnu::always_inline]] inline void page_done(std::uint32_t page) noexcept {
    if (++pending != batch_pages) return;
    reap_ready();
    for (std::uint32_t i = 0; i < batch_pages; i++)
      prep_write(page + 1 - batch_pages + i, page_sz);
    // SQPOLL: returns SQEs not yet consumed by the SQ thread, not the count
    // queued here (the spinning thread may already have taken some).
    const int rc = io_uring_submit(&ring);
    LN_CHECK(rc >= 0, rc);
    pending = 0;
  }

  /* Submits pending pages + the last partial page (len may run into the next
     page/spill), rounded up to dio_align, then waits for every write. */
  void finish(std::uint32_t page, std::uint32_t len) noexcept {
    assert(page >= pending);
    for (std::uint32_t i = 0; i < pending; i++)
      prep_write(page - pending + i, page_sz);
    prep_write(page, (len + dio_align - 1) & ~(dio_align - 1));
    const int rc = io_uring_submit(&ring);
    LN_CHECK(rc >= 0, rc);
    pending = 0;
    while (in_flight != 0) wait_one();
  }
};

}  // namespace

int main(int argc, char* argv[]) {
  char* end = nullptr;
  const std::uint64_t gib = argc == 3 && std::strcmp(argv[1], "--size") == 0
                                ? std::strtoull(argv[2], &end, 10)
                                : 0;
  if (gib == 0 || *end != '\0' || gib > (UINT64_MAX >> 30)) {
    std::fprintf(stderr, "usage: %s --size <GiB>\n", argv[0]);
    return 1;
  }
  const std::uint64_t target = gib << 30;

  timespec now{};
  LN_CHECK(clock_gettime(CLOCK_REALTIME, &now) == 0, errno);
  std::tm local{};
  LN_CHECK(localtime_r(&now.tv_sec, &local) != nullptr, errno);
  char fname[64];
  LN_CHECK(std::strftime(fname, sizeof(fname), "generated_%m%d_%H%M%z.pcapng",
                         &local) != 0);
  const int fd = open(fname, O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
  LN_CHECK(fd != -1, errno);

  auto* mem = static_cast<std::byte*>(
      mmap(nullptr, map_sz, PROT_READ | PROT_WRITE,
           MAP_ANONYMOUS | MAP_PRIVATE | MAP_POPULATE, -1, 0));
  LN_CHECK(mem != MAP_FAILED, errno);

  std::uint64_t seq = 0;
  std::uint64_t file_sz = 0;
  {
    uring_writer writer(fd, mem);
    // Seed: unrelated entropy we already have.
    std::uint64_t rng = static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000 +
                        static_cast<std::uint64_t>(now.tv_nsec);

    std::memcpy(mem, file_hdr.data(), file_hdr_sz);
    std::uint64_t lap = 0;  // file offset of ring byte 0
    std::uint64_t pos = file_hdr_sz;
    std::uint32_t page = 0;
    for (;;) {
      // An EPB started in `page` can end in the next one.
      writer.wait_free((page + 1) & (ring_pages - 1));
      const std::uint64_t page_end = std::uint64_t{page + 1} * page_sz;
      const std::uint64_t stop =
          target - lap < page_end ? target - lap : page_end;
      while (pos < stop) {
        const std::uint32_t frame =
            min_frame +
            fastrange32(static_cast<std::uint32_t>(splitmix64(rng) >> 32),
                        frame_cnt);
        pos += emit_epb(mem + pos, seq++, frame);
      }
      if (lap + pos >= target) break;
      writer.page_done(page);
      if (page == ring_pages - 1) {
        // Spilled EPB tail -> ring start (page 0 was waited above).
        std::memcpy(mem, mem + ring_sz, pos - ring_sz);
        pos -= ring_sz;
        lap += ring_sz;
      }
      page = (page + 1) & (ring_pages - 1);
    }
    file_sz = lap + pos;
    writer.finish(
        page, static_cast<std::uint32_t>(pos - std::uint64_t{page} * page_sz));
  }
  // Last write was padded to dio_align. IOPOLL rings reject non-polled ops
  // (fsync/ftruncate), so these two run as plain syscalls, once.
  LN_CHECK(ftruncate(fd, static_cast<off_t>(file_sz)) == 0, errno);
  LN_CHECK(fsync(fd) == 0, errno);
  LN_CHECK(close(fd) == 0, errno);
  LN_CHECK(munmap(mem, map_sz) == 0, errno);
  std::printf("%s: %llu bytes, %llu packets\n", fname,
              static_cast<unsigned long long>(file_sz),
              static_cast<unsigned long long>(seq));
  return 0;
}
