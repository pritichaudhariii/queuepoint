#pragma once
// Seeded synthetic order flow, written in the ITCH 5.0 wire format.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace qp {

struct FlowConfig {
  std::uint64_t seed = 1;
  std::size_t messages = 300'000;
  std::uint16_t symbols = 1;
  std::size_t live_orders = 400;        // resting orders per symbol the flow settles around
  std::uint64_t mean_gap_ns = 2'000'000;  // average time between messages
  double market_share = 0.02;           // share of events that are aggressive orders
  double fair_step = 0.002;             // chance per event that the fair value moves one tick
};

std::vector<std::byte> generate_flow(const FlowConfig& cfg);

}  // namespace qp
