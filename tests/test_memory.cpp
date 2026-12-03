#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "../src/memory.hpp"

constexpr std::size_t page_sz = 1UL << 21;

static_assert(!std::is_copy_constructible_v<double_map_hugepage<page_sz>>);
static_assert(!std::is_copy_assignable_v<double_map_hugepage<page_sz>>);
static_assert(!std::is_move_constructible_v<double_map_hugepage<page_sz>>);
static_assert(!std::is_move_assignable_v<double_map_hugepage<page_sz>>);

TEST(memory, wraparound) {
  const double_map_hugepage<page_sz> obj;
  std::byte* mem = obj;
  assert(mem != nullptr);
  constexpr std::array<unsigned char, 4> arr{1, 2, 3, 4};
  std::memcpy(mem + (page_sz - 2), &arr, 4);
  std::array<unsigned char, 2> result_arr{0, 0};
  std::memcpy(&result_arr, mem, 2);
  constexpr std::array<unsigned char, 2> expect{3, 4};
  EXPECT_EQ(expect, result_arr);
}

// Writes through the first view must show up in the second view.
TEST(memory, head_visible_in_tail) {
  const double_map_hugepage<page_sz> obj;
  std::byte* mem = obj;
  constexpr std::array<unsigned char, 4> arr{0xAA, 0xBB, 0xCC, 0xDD};
  std::memcpy(mem, &arr, arr.size());
  std::array<unsigned char, 4> result{};
  std::memcpy(&result, mem + page_sz, result.size());
  EXPECT_EQ(arr, result);
}

TEST(memory, views_alias_at_offsets) {
  const double_map_hugepage<page_sz> obj;
  std::byte* mem = obj;
  constexpr std::array<std::size_t, 5> offsets{0, 1, page_sz / 2,
                                               page_sz - 4096, page_sz - 1};
  for (const std::size_t off : offsets) {
    mem[off + page_sz] = std::byte{0xAA};
    EXPECT_EQ(mem[off], std::byte{0xAA});
    mem[off] = std::byte{0xBB};
    EXPECT_EQ(mem[off + page_sz], std::byte{0xBB});
  }
}

TEST(memory, read_across_boundary) {
  const double_map_hugepage<page_sz> obj;
  std::byte* mem = obj;
  constexpr std::array<unsigned char, 2> tail{1, 2};
  constexpr std::array<unsigned char, 2> head{3, 4};
  std::memcpy(mem + (page_sz - 2), &tail, tail.size());
  std::memcpy(mem, &head, head.size());
  std::array<unsigned char, 4> result{};
  std::memcpy(&result, mem + (page_sz - 2), result.size());
  constexpr std::array<unsigned char, 4> expect{1, 2, 3, 4};
  EXPECT_EQ(expect, result);
}

TEST(memory, construct_destroy_repeatedly) {
  for (int i = 0; i < 4096; ++i) {
    double_map_hugepage<page_sz> obj;
    std::byte* mem = obj;
    mem[page_sz + 1] = std::byte{1};
    ASSERT_EQ(mem[1], std::byte{1});
  }
}

int main(int argc, char* argv[]) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
