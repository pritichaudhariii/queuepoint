#include <gtest/gtest.h>

#include <vector>

#include "qp/order_map.hpp"
#include "qp/rng.hpp"

using namespace qp;

// A small key range and a nearly full table force long clusters that wrap
// around the end of the array, which is where backward-shift deletion breaks.
TEST(OrderMap, FlatMatchesUnorderedMapUnderRandomOperations) {
  for (std::uint64_t seed = 1; seed <= 30; ++seed) {
    Rng rng(seed);
    const std::uint64_t keys = 8 + rng.below(200);
    StdOrderMap<std::uint64_t> expected;
    FlatOrderMap<std::uint64_t> actual;  // starts tiny, so it also has to grow
    for (int i = 0; i < 4'000; ++i) {
      const std::uint64_t key = rng.below(keys);  // includes the reserved key 0
      if (rng.chance(0.5)) {
        const std::uint64_t v = rng.next();
        ASSERT_EQ(actual.insert(key, v), expected.insert(key, v));
      } else {
        ASSERT_EQ(actual.erase(key), expected.erase(key));
      }
      ASSERT_EQ(actual.size(), expected.size());
      for (std::uint64_t k = 0; i % 50 == 0 && k < keys; ++k) {
        const auto* a = actual.find(k);
        const auto* e = expected.find(k);
        ASSERT_EQ(a == nullptr, e == nullptr) << "seed " << seed << " key " << k;
        if (a != nullptr) {
          ASSERT_EQ(*a, *e);
        }
      }
    }
  }
}

TEST(OrderMap, ChurnDoesNotGrowTheTable) {
  FlatOrderMap<int> m(1'000);
  const std::size_t capacity = m.capacity();
  for (std::uint64_t k = 1; k <= 200'000; ++k) {
    ASSERT_TRUE(m.insert(k, 1));
    if (k > 1'000) {
      ASSERT_TRUE(m.erase(k - 1'000));
    }
  }
  EXPECT_EQ(m.size(), 1'000u);
  EXPECT_EQ(m.capacity(), capacity);
}
