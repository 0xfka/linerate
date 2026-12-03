#pragma once
#include <linux/memfd.h>
#include <sys/mman.h>
#include <unistd.h>

#include <bit>
#include <cassert>
#include <cstddef>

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
    if (memfd == -1) {
      abort();
    }
    auto* virt_mapping = static_cast<std::byte*>(
        mmap(nullptr, 2UL * PageSz, PROT_READ | PROT_WRITE,
             MAP_ANONYMOUS | MAP_PRIVATE | MAP_HUGETLB | map_huge, -1, 0));
    if (virt_mapping == MAP_FAILED) {
      abort();
    }

    phy_mem = static_cast<std::byte*>(
        mmap(virt_mapping, PageSz, PROT_READ | PROT_WRITE,
             MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | map_huge,
             memfd, 0));
    auto* phy2 = static_cast<std::byte*>(
        mmap(virt_mapping + PageSz, PageSz, PROT_READ | PROT_WRITE,
             MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | map_huge,
             memfd, 0));
    if (phy_mem == MAP_FAILED || phy2 == MAP_FAILED) [[unlikely]] {
      abort();
    }
    virt_mem = virt_mapping;
  };
  operator std::byte*() const { return virt_mem; }
  ~double_map_hugepage() noexcept {
    if (close(memfd) != 0) [[unlikely]] {
      abort();
    }
    if (munmap(virt_mem, PageSz * 2UL) != 0) [[unlikely]] {
      abort();
    }
  }
  double_map_hugepage(const double_map_hugepage&) = delete;
  double_map_hugepage& operator=(const double_map_hugepage&) = delete;
  double_map_hugepage(double_map_hugepage&&) = delete;
  double_map_hugepage& operator=(double_map_hugepage&&) = delete;
};