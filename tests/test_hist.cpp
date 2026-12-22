#include <gtest/gtest.h>

#include "../src/hist.hpp"
TEST(hist, underflow) {
  hist hist{};
  ln_hist_add_data(HIST_MIN_VAL / 2, &hist);
  EXPECT_EQ(hist.cycles.at(0), 1);
}
TEST(hist, overflow) {
  hist hist{};
  ln_hist_add_data(HIST_MAX_VAL + 1, &hist);
  EXPECT_EQ(hist.cycles.at(HIST_BUCKET_CNT + 1), 1);
}
TEST(hist, calculation) {
  hist hist{};
  ln_hist_add_data(135, &hist);
  EXPECT_EQ(hist.cycles.at(68), 1);
}
TEST(hist, main_bucket_edges) {
  hist hist{};
  ln_hist_add_data(HIST_MIN_VAL - 1, &hist);  // last underflow
  ln_hist_add_data(64, &hist);                // main bucket 0, first
  ln_hist_add_data(127, &hist);               // main bucket 0, last
  ln_hist_add_data(128, &hist);               // main bucket 1, first
  ln_hist_add_data(HIST_MAX_VAL - 1, &hist);  // main bucket 7, last
  ln_hist_add_data(HIST_MAX_VAL, &hist);      // first overflow
  EXPECT_EQ(hist.cycles.at(0), 1);
  EXPECT_EQ(hist.cycles.at(1), 1);
  EXPECT_EQ(hist.cycles.at(64), 1);
  EXPECT_EQ(hist.cycles.at(65), 1);
  EXPECT_EQ(hist.cycles.at(HIST_BUCKET_CNT), 1);
  EXPECT_EQ(hist.cycles.at(HIST_BUCKET_CNT + 1), 1);
}
/* Adds every value once. A sub bucket of main bucket n covers 1 << n values, so
   any wrong index shows up as a wrong count. */
TEST(hist, every_value_once) {
  hist hist{};
  for (std::uint64_t v = 0; v <= HIST_MAX_VAL; ++v) ln_hist_add_data(v, &hist);
  EXPECT_EQ(hist.cycles.at(0), HIST_MIN_VAL);
  for (std::uint32_t i = 0; i < HIST_BUCKET_CNT; ++i) {
    EXPECT_EQ(hist.cycles.at(i + 1), 1U << (i >> k)) << "sub bucket " << i;
  }
  EXPECT_EQ(hist.cycles.at(HIST_BUCKET_CNT + 1), 1);
  EXPECT_EQ(hist.total, HIST_MAX_VAL * (HIST_MAX_VAL + 1) / 2);
}
TEST(hist, total_is_64_bit) {
  hist hist{};
  ln_hist_add_data(UINT32_MAX, &hist);
  ln_hist_add_data(UINT32_MAX, &hist);
  EXPECT_EQ(hist.total, 2 * std::uint64_t{UINT32_MAX});
}
int main(int argc, char* argv[]) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
