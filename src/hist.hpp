#pragma once
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>

constexpr std::uint8_t k = 6;
constexpr std::uint64_t HIST_MIN_VAL = 1 << k;
constexpr std::uint64_t HIST_MAX_VAL = 1 << 14;
constexpr std::uint32_t HIST_BUCKET_CNT =
    std::countr_zero(HIST_MAX_VAL / HIST_MIN_VAL) * (1 << k);
constexpr auto HIST_MEM_BYTES = sizeof(std::uint32_t) * HIST_BUCKET_CNT;
static_assert(HIST_MEM_BYTES < 4096);  // better not pass 1 page

struct alignas(4096) hist {
  std::array<std::uint32_t, HIST_BUCKET_CNT + 2>
      cycles{};             // 2 bucket for underflow and overflow
  std::uint64_t total = 0;  // calculate mean
};

[[gnu::always_inline]] inline void ln_hist_add_data(unsigned long v,
                                                    hist* hist) {
  hist->total += v;
  if (v < HIST_MIN_VAL) {
    hist->cycles[0]++;
    return;
  }
  if (v >= HIST_MAX_VAL) {
    hist->cycles[HIST_BUCKET_CNT + 1]++;
    return;
  }
  const unsigned int msb = 63 - __builtin_clzl(v);
  const unsigned int shift = msb - k;
  assert(msb >= k);
  const unsigned int bucket = shift;
  const unsigned int sub = (v >> shift) & ((1 << k) - 1);
  ++hist->cycles[(bucket << k | sub) + 1];  // + 1 for [0, min) bucket.
  return;
}