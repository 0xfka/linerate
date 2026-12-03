#pragma once
#include <fcntl.h>

#include <boost/align/detail/aligned_alloc_posix.hpp>
#include <cassert>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <span>

#define LN_ASSUME(...)         \
  do {                         \
    assert((__VA_ARGS__));     \
    [[assume((__VA_ARGS__))]]; \
  } while (0)
#define LN_CHECK(...)                \
  do {                               \
    if (!(__VA_ARGS__)) [[unlikely]] \
      std::abort();                  \
  } while (0)
class ln_alloc {
 private:
  std::byte* ptr = nullptr;
  std::size_t sz;

 public:
  ln_alloc(const std::size_t alignment, const std::size_t sz)
      : ptr(static_cast<std::byte*>(
            boost::alignment::aligned_alloc(alignment, sz))),
        sz(sz) {};
  ~ln_alloc() noexcept { boost::alignment::aligned_free(ptr); }
  explicit operator std::span<std::byte>() noexcept { return {ptr, sz}; }
  ln_alloc(const ln_alloc&) = delete;
  ln_alloc& operator=(const ln_alloc&) = delete;
  ln_alloc(const ln_alloc&&) = delete;
  ln_alloc& operator=(const ln_alloc&&) = delete;
};
class ln_fd {
 private:
  const int fd;

 public:
  explicit ln_fd(const char* file_p) noexcept
      : fd(open(file_p, O_RDONLY | O_DIRECT)) {
    LN_CHECK(fd != -1);
  }
  ~ln_fd() noexcept { close(fd); }
  explicit operator const int() const noexcept { return fd; }
  ln_fd(const ln_fd&) = delete;
  ln_fd& operator=(const ln_fd&) = delete;
  ln_fd(const ln_fd&&) = delete;
  ln_fd& operator=(const ln_fd&&) = delete;
};