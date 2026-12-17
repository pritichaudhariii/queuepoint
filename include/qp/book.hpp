#pragma once
// Full-depth books for all symbols, rebuilt from ITCH messages.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "qp/itch.hpp"
#include "qp/order_map.hpp"

namespace qp {

struct Order {
  std::uint64_t seq = 0;  // arrival rank; lower means earlier in its queue
  std::uint32_t price = 0;
  std::uint32_t shares = 0;
  std::uint16_t locate = 0;
  Side side = Side::Buy;
};

struct Level {
  std::uint32_t price = 0;
  std::uint32_t orders = 0;
  std::uint64_t shares = 0;
};

enum class ApplyStatus : std::uint8_t {
  Ok,
  NoBookChange,  // S, R, P
  UnknownOrder,
  DuplicateOrder,
  BadShares,  // zero, or more than the order has left
};

// A message that fails leaves the books exactly as they were.
template <template <class> class Map>
class Books {
 public:
  explicit Books(std::size_t expected_orders = 0) : orders_(expected_orders) {}

  ApplyStatus apply(const Message& m) {
    switch (m.type) {
      case 'A':
      case 'F':
        return add(m.ref, m.locate, m.side, m.price, m.shares);
      case 'E':
      case 'C':  // C prints at another price but removes shares at the order's own
      case 'X':
        return reduce(m.ref, m.shares);
      case 'D': {
        Order* o = orders_.find(m.ref);
        if (o == nullptr) return ApplyStatus::UnknownOrder;
        return reduce(m.ref, o->shares);
      }
      case 'U': {
        const Order* o = orders_.find(m.ref);
        if (o == nullptr) return ApplyStatus::UnknownOrder;
        if (m.shares == 0) return ApplyStatus::BadShares;
        if (m.new_ref == 0 || orders_.find(m.new_ref) != nullptr) return ApplyStatus::DuplicateOrder;
        const Order old = *o;
        reduce(m.ref, old.shares);
        return add(m.new_ref, old.locate, old.side, m.price, m.shares);
      }
      default:
        return ApplyStatus::NoBookChange;
    }
  }

  const Order* find(std::uint64_t ref) { return orders_.find(ref); }

  // Levels of one side, worst price first, best price last.
  const std::vector<Level>& levels(std::uint16_t locate, Side side) const {
    static const std::vector<Level> empty;
    if (locate >= books_.size()) return empty;
    return books_[locate].side[index(side)];
  }

  // nullptr when that side is empty.
  const Level* best(std::uint16_t locate, Side side) const {
    const auto& ls = levels(locate, side);
    return ls.empty() ? nullptr : &ls.back();
  }

  std::uint64_t shares_at(std::uint16_t locate, Side side, std::uint32_t price) const {
    const auto& ls = levels(locate, side);
    const auto it = std::find_if(ls.begin(), ls.end(), [&](const Level& l) { return l.price == price; });
    return it == ls.end() ? 0 : it->shares;
  }

  std::uint64_t next_seq() const { return next_seq_; }
  std::size_t order_count() const { return orders_.size(); }
  std::size_t symbol_slots() const { return books_.size(); }

 private:
  struct Book {
    std::vector<Level> side[2];
  };

  static std::size_t index(Side s) { return static_cast<std::size_t>(s); }
  static bool better(Side s, std::uint32_t a, std::uint32_t b) { return s == Side::Buy ? a > b : a < b; }

  ApplyStatus add(std::uint64_t ref, std::uint16_t locate, Side side, std::uint32_t price,
                  std::uint32_t shares) {
    if (shares == 0) return ApplyStatus::BadShares;
    if (!orders_.insert(ref, Order{next_seq_, price, shares, locate, side})) {
      return ApplyStatus::DuplicateOrder;
    }
    ++next_seq_;
    if (locate >= books_.size()) books_.resize(std::size_t{locate} + 1);
    auto& ls = books_[locate].side[index(side)];
    const std::size_t pos = position(ls, side, price);
    if (pos < ls.size() && ls[pos].price == price) {
      ls[pos].shares += shares;
      ++ls[pos].orders;
    } else {
      ls.insert(ls.begin() + static_cast<std::ptrdiff_t>(pos), Level{price, 1, shares});
    }
    return ApplyStatus::Ok;
  }

  ApplyStatus reduce(std::uint64_t ref, std::uint32_t shares) {
    Order* o = orders_.find(ref);
    if (o == nullptr) return ApplyStatus::UnknownOrder;
    if (shares == 0 || shares > o->shares) return ApplyStatus::BadShares;
    auto& ls = books_[o->locate].side[index(o->side)];
    const std::size_t pos = position(ls, o->side, o->price);
    ls[pos].shares -= shares;
    o->shares -= shares;
    if (o->shares == 0) {
      if (--ls[pos].orders == 0) ls.erase(ls.begin() + static_cast<std::ptrdiff_t>(pos));
      orders_.erase(ref);
    }
    return ApplyStatus::Ok;
  }

  // Index of `price`, or where it belongs. Scans from the best price, where
  // almost all activity is.
  static std::size_t position(const std::vector<Level>& ls, Side side, std::uint32_t price) {
    std::size_t i = ls.size();
    while (i > 0 && better(side, ls[i - 1].price, price)) --i;
    if (i > 0 && ls[i - 1].price == price) return i - 1;
    return i;
  }

  Map<Order> orders_;
  std::vector<Book> books_;
  std::uint64_t next_seq_ = 1;
};

}  // namespace qp
