#pragma once
#include <linux/memfd.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>

#include "common.hpp"
#include "hist.hpp"
#include "io.hpp"
/* supports 2 MiB for testing purposes, which allows us to go parallel on tests
   & more likely to run on GitHub hosted CI */
template <std::size_t PageSz = hugepage_sz>
class double_map_hugepage {
  static_assert(PageSz == (1UL << 21) || PageSz == (1UL << 30),
                "only 2 MiB and 1 GiB hugepages are supported");
  static constexpr int page_shift = std::countr_zero(PageSz);
  static constexpr int mfd_huge = page_shift << MFD_HUGE_SHIFT;
  static constexpr int map_huge = page_shift << MAP_HUGE_SHIFT;

 private:
  int memfd;
  std::byte* phy_mem;
  std::byte* virt_mem;

 public:
  double_map_hugepage() noexcept
      : memfd(memfd_create("inf", MFD_HUGETLB | mfd_huge)) {
    LN_CHECK(memfd != -1, errno);
    auto* virt_mapping = static_cast<std::byte*>(mmap(
        nullptr, 2UL * PageSz, PROT_READ | PROT_WRITE,
        MAP_ANONYMOUS | MAP_PRIVATE | MAP_HUGETLB | map_huge | MAP_NORESERVE,
        -1, 0));
    LN_CHECK(virt_mapping != MAP_FAILED, errno);

    phy_mem = static_cast<std::byte*>(
        mmap(virt_mapping, PageSz, PROT_READ | PROT_WRITE,
             MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | map_huge,
             memfd, 0));
    LN_CHECK(phy_mem != MAP_FAILED, errno);
    auto* phy2 = static_cast<std::byte*>(
        mmap(virt_mapping + PageSz, PageSz, PROT_READ | PROT_WRITE,
             MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | map_huge,
             memfd, 0));
    LN_CHECK(phy2 != MAP_FAILED, errno);
    virt_mem = virt_mapping;
  };
  operator std::byte*() const { return virt_mem; }
  ~double_map_hugepage() noexcept {
    LN_CHECK(close(memfd) == 0, errno);
    LN_CHECK(munmap(virt_mem, PageSz * 2UL) == 0, errno);
  }
  double_map_hugepage(const double_map_hugepage&) = delete;
  double_map_hugepage& operator=(const double_map_hugepage&) = delete;
  double_map_hugepage(double_map_hugepage&&) = delete;
  double_map_hugepage& operator=(double_map_hugepage&&) = delete;
};

class hugepage_2mib {
  std::byte* ptr;

 public:
  hugepage_2mib() noexcept
      : ptr(static_cast<std::byte*>(mmap(
            nullptr, 1 << 21, PROT_READ | PROT_WRITE,
            MAP_ANONYMOUS | MAP_PRIVATE | MAP_HUGETLB | MAP_HUGE_2MB, -1, 0))) {
    LN_CHECK(ptr != MAP_FAILED, errno);
  }
  ~hugepage_2mib() noexcept { LN_CHECK(munmap(ptr, 1 << 21) == 0, errno); }
  hugepage_2mib(const hugepage_2mib&) = delete;
  hugepage_2mib& operator=(const hugepage_2mib&) = delete;
  hugepage_2mib(hugepage_2mib&&) = delete;
  hugepage_2mib& operator=(hugepage_2mib&&) = delete;
  operator std::span<std::byte>() const noexcept { return {ptr, 1 << 21}; }
};

constexpr std::uint32_t telemetry_magic = 0x91929234;
struct telemetry_meta {
  std::uint32_t magic;
  std::uint64_t file_sz;
};
struct telemetry_counters {
  std::atomic<std::uint64_t> bytes_processed = 0;
  std::atomic<std::uint64_t> total_pkts_found = 0;
  std::atomic<std::uint64_t> tx_total_sent = 0;
};
struct telemetry {
  telemetry_meta meta{};
  telemetry_counters counters{};
  hist hist{};
};

/* The main loop writes metrics here and another core reads them. Same process,
  so no name or fd is needed. Never unmapped: the kernel does it at exit. */
inline telemetry* ln_telemetry_map() noexcept {
  void* p = mmap(nullptr, sizeof(telemetry), PROT_READ | PROT_WRITE,
                 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  LN_CHECK(p != MAP_FAILED);
  return new (p) telemetry{};
}
