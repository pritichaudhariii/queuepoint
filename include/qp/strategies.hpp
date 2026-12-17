#pragma once
#include <cstdint>
#include <vector>

#include "qp/simulator.hpp"

namespace qp {

// Buys `child_shares` per slice: posts at the best bid, and at the end of the
// slice cancels and crosses the spread for whatever is left. Child orders never
// depend on earlier fills, so both fill models see exactly the same ones.
class Twap : public Strategy {
 public:
  struct Config {
    std::uint64_t warmup_ns = 10'000'000'000;
    std::uint64_t slice_ns = 5'000'000'000;
    std::uint32_t slices = 100;
    std::uint32_t child_shares = 300;
  };
  explicit Twap(Config cfg) : cfg_(cfg) {}
  void on_market(Simulator& sim) override;

 private:
  Config cfg_;
  std::uint64_t next_slice_ = 0;
  std::uint32_t started_ = 0;
  std::uint64_t resting_ = 0;           // id of the current child, 0 if none
  std::vector<std::uint64_t> closing_;  // children whose cancel is in flight
};

// Keeps one order at the best bid and one at the best ask, requotes when the
// touch moves, and stops quoting a side at the inventory limit.
class MarketMaker : public Strategy {
 public:
  struct Config {
    std::uint64_t warmup_ns = 10'000'000'000;
    std::uint32_t quote_shares = 100;
    std::int64_t max_inventory = 1000;
  };
  explicit MarketMaker(Config cfg) : cfg_(cfg) {}
  void on_market(Simulator& sim) override;

  std::int64_t inventory() const { return inventory_; }
  // Cash plus inventory marked at the mid, in dollars, before fees.
  double pnl(const Simulator& sim) const;

 private:
  struct Quote {
    std::uint64_t id = 0;
    bool cancelling = false;
  };
  void take_fills(const Simulator& sim);
  void quote(Simulator& sim, Side side, Quote& q);

  Config cfg_;
  std::uint64_t start_ = 0;
  std::size_t fills_seen_ = 0;
  std::int64_t inventory_ = 0;
  std::int64_t cash_ = 0;  // in 1/10000 dollars
  Quote bid_, ask_;
};

}  // namespace qp
