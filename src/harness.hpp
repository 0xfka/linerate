#pragma once

#include <pthread.h>
#include <sched.h>
#include <x86intrin.h>

#include <cstdint>

[[gnu::always_inline]] inline unsigned long long time_start(void) noexcept {
  _mm_lfence();
  /* Theoretically rdtsc has no guarantee for preventing forward out of order
     execution ?
     TODO: Maybe needs a little bit more research about it
   */
  return __builtin_ia32_rdtsc();
}

[[gnu::always_inline]] inline unsigned long long time_stop(void) noexcept {
  std::uint32_t aux;
  std::uint64_t t = __builtin_ia32_rdtscp(&aux);
  /* Rdtscp has no guraantee for forward execution, because of that we are
     running lfence. lfence prevents forward and backward out-of-order
     execution.
   */
  _mm_lfence();
  return t;
}

inline void pin_to_thread(const int thread) noexcept {
  cpu_set_t cpuset;
  CPU_ZERO(&cpuset);
  CPU_SET(thread, &cpuset);
  pthread_t t = pthread_self();
  const int err = pthread_setaffinity_np(t, sizeof(cpuset), &cpuset);
  if (err != 0) [[unlikely]] {
    abort();
  }
}