#include <linux/memfd.h>
#include <sys/mman.h>

#include <cstdint>
#include <cstdlib>

#include "io.hpp"
void double_map_hugepage(std::uint8_t*& virt) {
  int memfd = memfd_create("inf", MFD_HUGETLB | MFD_HUGE_1GB);
  if (memfd == -1) {
    abort();
  }
  virt = static_cast<std::uint8_t*>(
      mmap(nullptr, 2 * hugepage_sz, PROT_NONE,
           MAP_ANONYMOUS | MAP_PRIVATE | MAP_HUGETLB | MAP_HUGE_1GB, -1, 0));
  if (virt == MAP_FAILED) {
    abort();
  }

  auto* mem = static_cast<std::uint8_t*>(
      mmap(virt, hugepage_sz, PROT_READ | PROT_WRITE,
           MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | MAP_HUGE_1GB,
           memfd, 0));
  void* mem2 =
      mmap(virt + hugepage_sz, hugepage_sz, PROT_READ | PROT_WRITE,
           MAP_FIXED | MAP_SHARED | MAP_POPULATE | MAP_HUGETLB | MAP_HUGE_1GB,
           memfd, 0);
  if (mem == MAP_FAILED || mem2 == MAP_FAILED) [[unlikely]] {
    abort();
  }
}