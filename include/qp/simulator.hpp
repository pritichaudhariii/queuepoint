#pragma once
// Replays recorded flow and simulates our own orders against it. Our orders
// never enter the historical book and historical orders never react to them.
#include <cstdint>
#include <queue>
#include <span>
#include <vector>

#include "qp/book.hpp"

namespace qp {

enum class FillModel : std::uint8_t {
  Touch,  // naive: any trade at our price fills the whole order
  Queue,  // shares queued ahead of us must trade or cancel first
};

using SimBooks = Books<FlatOrderMap>;

struct SimOrder {
  std::uint64_t id = 0;
  Side side = Side::Buy;
  std::uint32_t price = 0;
  std::uint32_t shares = 0;
  std::uint32_t passive = 0;     // filled while resting
  std::uint32_t aggressive = 0;  // filled on arrival by crossing the spread
  std::uint64_t ahead = 0;       // displayed shares still in front of us
  std::uint64_t arrival_seq = 0;
  bool live = false;  // reached the exchange and still working
  bool done = false;

  std::uint32_t left() const { return shares - passive - aggressive; }
};

struct Fill {
  std::uint64_t order_id = 0;
  std::uint64_t ts = 0;
  Side side = Side::Buy;
  std::uint32_t price = 0;
  std::uint32_t shares = 0;
  bool passive = false;
};

class Simulator;

class Strategy {
 public:
  virtual ~Strategy() = default;
  // Called after each market event for the traded symbol.
  virtual void on_market(Simulator& sim) = 0;
};

struct SimConfig {
  std::uint16_t locate = 1;
  std::uint64_t latency_ns = 50'000;  // decision to exchange, for orders and cancels
  FillModel model = FillModel::Queue;
};

class Simulator {
 public:
  explicit Simulator(SimConfig cfg) : cfg_(cfg) {}

  // Both take effect latency_ns from now. `ioc` drops what does not fill on arrival.
  std::uint64_t submit(Side side, std::uint32_t price, std::uint32_t shares, bool ioc = false);
  void cancel(std::uint64_t id);

  void on_message(const Message& m, Strategy* strategy);
  // Replays a whole buffer. Throws std::runtime_error on truncated, malformed
  // or inconsistent input: fills computed on a wrong book would be meaningless.
  void run(std::span<const std::byte> data, Strategy& strategy);

  const SimBooks& books() const { return books_; }
  const SimOrder& order(std::uint64_t id) const { return orders_.at(id - 1); }
  const std::vector<SimOrder>& orders() const { return orders_; }
  const std::vector<Fill>& fills() const { return fills_; }
  std::uint64_t now() const { return now_; }
  std::uint16_t locate() const { return cfg_.locate; }

 private:
  struct Pending {
    std::uint64_t at;
    std::uint64_t id;
    bool is_cancel;
    bool ioc;
  };

  void arrive(const Pending& p);
  void fill(SimOrder& o, std::uint32_t price, std::uint32_t shares, bool passive);
  void on_leave(const Order& o, std::uint32_t shares, bool traded);
  void on_opposite_add(Side side, std::uint32_t price, std::uint32_t shares);
  void drop_done();

  SimConfig cfg_;
  SimBooks books_;
  std::vector<SimOrder> orders_;
  std::vector<std::uint64_t> working_;  // ids resting at the exchange, oldest first
  std::queue<Pending> pending_;         // constant latency keeps this time-ordered
  std::vector<Fill> fills_;
  std::uint64_t now_ = 0;
};

}  // namespace qp
