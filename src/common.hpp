#pragma once
#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cstdlib>

#define LN_CHECK(...)                \
  do {                               \
    if (!(__VA_ARGS__)) [[unlikely]] \
      std::abort();                  \
  } while (0)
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