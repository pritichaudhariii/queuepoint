#include "qp/simulator.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace qp {
namespace {

// True when `price` is at or beyond our limit, i.e. a trade there reaches us.
bool reaches(Side ours, std::uint32_t limit, std::uint32_t price) {
  return ours == Side::Buy ? price <= limit : price >= limit;
}

}  // namespace

std::uint64_t Simulator::submit(Side side, std::uint32_t price, std::uint32_t shares, bool ioc) {
  if (shares == 0) throw std::invalid_argument("submit: zero shares");
  SimOrder o;
  o.id = orders_.size() + 1;
  o.side = side;
  o.price = price;
  o.shares = shares;
  orders_.push_back(o);
  pending_.push({now_ + cfg_.latency_ns, o.id, false, ioc});
  return o.id;
}

void Simulator::cancel(std::uint64_t id) { pending_.push({now_ + cfg_.latency_ns, id, true, false}); }

void Simulator::fill(SimOrder& o, std::uint32_t price, std::uint32_t shares, bool passive) {
  (passive ? o.passive : o.aggressive) += shares;
  fills_.push_back({o.id, now_, o.side, price, shares, passive});
  if (o.left() == 0) {
    o.live = false;
    o.done = true;
  }
}

void Simulator::arrive(const Pending& p) {
  now_ = p.at;
  SimOrder& o = orders_[p.id - 1];
  if (o.done) return;  // filled while the cancel was in flight
  if (p.is_cancel) {
    o.live = false;
    o.done = true;
    drop_done();
    return;
  }
  // Take displayed liquidity through our limit, best level first.
  const auto& other = books_.levels(cfg_.locate, opposite(o.side));
  for (auto it = other.rbegin(); it != other.rend() && o.left() > 0; ++it) {
    if (!reaches(o.side, o.price, it->price)) break;
    const auto take = static_cast<std::uint32_t>(std::min<std::uint64_t>(o.left(), it->shares));
    fill(o, it->price, take, false);
  }
  if (o.done) return;
  if (p.ioc) {
    o.done = true;
    return;
  }
  o.live = true;
  o.ahead = books_.shares_at(cfg_.locate, o.side, o.price);
  o.arrival_seq = books_.next_seq();
  working_.push_back(o.id);
}

void Simulator::drop_done() {
  std::erase_if(working_, [&](std::uint64_t id) { return orders_[id - 1].done; });
}

// Shares of a resting historical order traded or were cancelled.
void Simulator::on_leave(const Order& h, std::uint32_t shares, bool traded) {
  std::uint32_t available = traded ? shares : 0;
  for (const std::uint64_t id : working_) {
    SimOrder& o = orders_[id - 1];
    if (o.side != h.side) continue;
    if (cfg_.model == FillModel::Touch) {
      if (traded && reaches(o.side, o.price, h.price)) fill(o, o.price, o.left(), true);
      continue;
    }
    if (h.price == o.price && h.seq < o.arrival_seq) {
      o.ahead -= shares;
      continue;
    }
    // The aggressor reached an order that is behind us in price or time, so it
    // would have met us first.
    if (available > 0 && reaches(o.side, o.price, h.price)) {
      const std::uint32_t take = std::min(available, o.left());
      available -= take;
      fill(o, o.price, take, true);
    }
  }
  drop_done();
}

// A historical order came to rest at or through our limit on the other side.
// With us in the market it would have traded against us instead.
void Simulator::on_opposite_add(Side side, std::uint32_t price, std::uint32_t shares) {
  std::uint32_t available = shares;
  for (const std::uint64_t id : working_) {
    SimOrder& o = orders_[id - 1];
    if (o.side == side || !reaches(o.side, o.price, price) || available == 0) continue;
    const std::uint32_t take =
        cfg_.model == FillModel::Touch ? o.left() : std::min(available, o.left());
    if (cfg_.model == FillModel::Queue) available -= take;
    fill(o, o.price, take, true);
  }
  drop_done();
}

void Simulator::on_message(const Message& m, Strategy* strategy) {
  // Strict comparison: on a tie the historical event goes first, which is the
  // pessimistic choice for our queue position.
  while (!pending_.empty() && pending_.front().at < m.ts) {
    const Pending p = pending_.front();
    pending_.pop();
    arrive(p);
  }
  now_ = m.ts;

  Order before;
  if (const Order* o = books_.find(m.ref); o != nullptr) before = *o;
  const ApplyStatus status = books_.apply(m);
  if (status == ApplyStatus::NoBookChange) return;
  if (status != ApplyStatus::Ok) {
    throw std::runtime_error(std::string("inconsistent message type ") + m.type + " for order " +
                             std::to_string(m.ref));
  }
  const bool is_add = m.type == 'A' || m.type == 'F';
  if ((is_add ? m.locate : before.locate) != cfg_.locate) return;

  if (!working_.empty()) {
    if (m.type == 'E' || m.type == 'C') on_leave(before, m.shares, true);
    if (m.type == 'X') on_leave(before, m.shares, false);
    if (m.type == 'D' || m.type == 'U') on_leave(before, before.shares, false);
    if (is_add) on_opposite_add(m.side, m.price, m.shares);
    if (m.type == 'U') on_opposite_add(before.side, m.price, m.shares);
  }
  if (strategy != nullptr) strategy->on_market(*this);
}

void Simulator::run(std::span<const std::byte> data, Strategy& strategy) {
  FrameReader reader(data);
  std::span<const std::byte> payload;
  Message m;
  for (;;) {
    const std::size_t at = reader.offset();
    const auto st = reader.next(payload);
    if (st == FrameReader::Status::End) return;
    if (st == FrameReader::Status::Truncated) {
      throw std::runtime_error("truncated frame at byte " + std::to_string(at));
    }
    const ParseStatus ps = parse_message(payload, m);
    if (ps == ParseStatus::Ignored) continue;
    if (ps != ParseStatus::Ok) {
      throw std::runtime_error("malformed message at byte " + std::to_string(at));
    }
    on_message(m, &strategy);
  }
}

}  // namespace qp
