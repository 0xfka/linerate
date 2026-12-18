#pragma once
#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

[[noreturn, gnu::cold, gnu::noinline]] inline void ln_check_fail(
    const char* file, int line, const char* expr) noexcept {
  std::fprintf(stderr, "%s:%d: %s failed\n", file, line, expr);
  std::abort();
}

[[noreturn, gnu::cold, gnu::noinline]] inline void ln_check_fail(
    const char* file, int line, const char* expr, int err) noexcept {
  if (err == 0) {
    std::fprintf(stderr, "%s:%d: %s failed (err=0)\n", file, line, expr);
  } else {
    const int code = (err < 0 && err != INT_MIN) ? -err : err;
    std::fprintf(stderr, "%s:%d: %s failed: %s (%d)\n", file, line, expr,
                 std::strerror(code), err);
  }
  std::abort();
}

#define LN_CHECK(cond, ...)                                               \
  do {                                                                    \
    if (!(cond)) [[unlikely]]                                             \
      ln_check_fail(__FILE__, __LINE__, #cond __VA_OPT__(, __VA_ARGS__)); \
  } while (0)
class ln_fd {
 private:
  const int fd;

 public:
  explicit ln_fd(const char* file_p) noexcept
      : fd(open(file_p, O_RDONLY | O_DIRECT)) {
    LN_CHECK(fd != -1, errno);
  }
  ~ln_fd() noexcept { close(fd); }
  explicit operator const int() const noexcept { return fd; }
  ln_fd(const ln_fd&) = delete;
  ln_fd& operator=(const ln_fd&) = delete;
  ln_fd(const ln_fd&&) = delete;
  ln_fd& operator=(const ln_fd&&) = delete;
};