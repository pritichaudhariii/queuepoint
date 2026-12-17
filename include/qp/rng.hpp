#pragma once
// splitmix64. Standard library distributions differ between implementations,
// and seeded runs here must match on macOS and Linux.
#include <cstdint>

namespace qp {

class Rng {
 public:
  explicit Rng(std::uint64_t seed) : state_(seed) {}
  std::uint64_t next() {
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }
  std::uint64_t below(std::uint64_t n) { return next() % n; }
  bool chance(double p) { return static_cast<double>(next() >> 11) * 0x1.0p-53 < p; }
  // Failures before the first success; capped so a tail draw cannot run away.
  std::uint32_t geometric(double p, std::uint32_t cap) {
    std::uint32_t n = 0;
    while (n < cap && !chance(p)) ++n;
    return n;
  }

 private:
  std::uint64_t state_;
};

}  // namespace qp
