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
int main(int argc, char* argv[]) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
