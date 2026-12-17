#include "qp/strategies.hpp"

#include <limits>

namespace qp {

void Twap::on_market(Simulator& sim) {
  if (next_slice_ == 0) next_slice_ = sim.now() + cfg_.warmup_ns;
  // Cross for the remainder only once the cancel is confirmed, or a fill that
  // races the cancel would be bought twice.
  std::erase_if(closing_, [&](std::uint64_t id) {
    if (!sim.order(id).done) return false;
    const std::uint32_t left = sim.order(id).left();
    if (left > 0) sim.submit(Side::Buy, std::numeric_limits<std::uint32_t>::max(), left, true);
    return true;
  });
  if (sim.now() < next_slice_) return;
  if (resting_ != 0) {
    sim.cancel(resting_);
    closing_.push_back(resting_);
    resting_ = 0;
  }
  if (started_ == cfg_.slices) return;
  const Level* bid = sim.books().best(sim.locate(), Side::Buy);
  if (bid == nullptr) return;
  resting_ = sim.submit(Side::Buy, bid->price, cfg_.child_shares);
  next_slice_ += cfg_.slice_ns;
  ++started_;
}

void MarketMaker::take_fills(const Simulator& sim) {
  for (; fills_seen_ < sim.fills().size(); ++fills_seen_) {
    const Fill& f = sim.fills()[fills_seen_];
    const std::int64_t signed_shares = f.side == Side::Buy ? f.shares : -std::int64_t{f.shares};
    inventory_ += signed_shares;
    cash_ -= signed_shares * f.price;
  }
}

void MarketMaker::quote(Simulator& sim, Side side, Quote& q) {
  const Level* best = sim.books().best(sim.locate(), side);
  if (q.id != 0 && sim.order(q.id).done) q = Quote{};
  const std::int64_t toward = side == Side::Buy ? inventory_ : -inventory_;
  const bool want = best != nullptr && toward + cfg_.quote_shares <= cfg_.max_inventory;
  if (q.id == 0) {
    if (want) q.id = sim.submit(side, best->price, cfg_.quote_shares);
  } else if (!q.cancelling && (!want || sim.order(q.id).price != best->price)) {
    sim.cancel(q.id);
    q.cancelling = true;
  }
}

void MarketMaker::on_market(Simulator& sim) {
  take_fills(sim);
  if (start_ == 0) start_ = sim.now() + cfg_.warmup_ns;
  if (sim.now() < start_) return;
  quote(sim, Side::Buy, bid_);
  quote(sim, Side::Sell, ask_);
}

double MarketMaker::pnl(const Simulator& sim) const {
  const Level* bid = sim.books().best(sim.locate(), Side::Buy);
  const Level* ask = sim.books().best(sim.locate(), Side::Sell);
  double mid = 0;
  if (bid != nullptr && ask != nullptr) mid = (double(bid->price) + double(ask->price)) / 2;
  return (static_cast<double>(cash_) + static_cast<double>(inventory_) * mid) / 10'000;
}

}  // namespace qp
