#include "qp/generator.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>

#include "qp/itch.hpp"
#include "qp/rng.hpp"

namespace qp {
namespace {

constexpr std::uint32_t kTick = 100;  // one cent in ITCH's 4-decimal prices
constexpr std::uint32_t kStartPrice = 1'000'000;

struct Live {
  std::uint32_t price;
  std::uint32_t shares;
  Side side;
  std::size_t slot;  // index in SymbolFlow::refs
};

// Keeps its own FIFO queues so executions always hit the order that price-time
// priority says they should, independently of the engine's Books.
class SymbolFlow {
 public:
  SymbolFlow(std::uint16_t locate, const FlowConfig& cfg) : locate_(locate), cfg_(cfg) {}

  template <class Emit>
  void step(Rng& rng, std::uint64_t& next_ref, std::uint64_t& next_match, Emit&& emit) {
    if (rng.chance(cfg_.fair_step)) fair_ = rng.chance(0.5) ? fair_ + kTick : std::max(fair_ - kTick, 100 * kTick);
    const bool below_target = refs_.size() < cfg_.live_orders;
    if (refs_.size() > 20 && rng.chance(cfg_.market_share)) {
      market_order(rng, next_match, emit);
    } else if (below_target ? rng.chance(0.62) : rng.chance(0.38)) {
      add(rng, next_ref, emit);
    } else if (!refs_.empty()) {
      cancel(rng, next_ref, emit);
    } else {
      add(rng, next_ref, emit);
    }
  }

 private:
  using Queue = std::deque<std::uint64_t>;

  Message base(char type) const {
    Message m;
    m.type = type;
    m.locate = locate_;
    m.stock = {'S', 'Y', 'N', static_cast<char>('A' + (locate_ / 26) % 26),
               static_cast<char>('A' + locate_ % 26), ' ', ' ', ' '};
    return m;
  }

  // Deleted orders leave the queues lazily; this drops them from the front.
  std::uint64_t front(Side side) {
    auto& levels = side == Side::Buy ? bids_ : asks_;
    while (!levels.empty()) {
      const auto it = side == Side::Buy ? std::prev(levels.end()) : levels.begin();
      while (!it->second.empty() && !live_.contains(it->second.front())) it->second.pop_front();
      if (!it->second.empty()) return it->second.front();
      levels.erase(it);
    }
    return 0;
  }

  // The side whose best quote has been left behind by the fair value, if any.
  std::optional<Side> stale_side() {
    const std::uint64_t bid = front(Side::Buy), ask = front(Side::Sell);
    if (bid != 0 && live_.at(bid).price > fair_) return Side::Buy;
    if (ask != 0 && live_.at(ask).price <= fair_) return Side::Sell;
    return std::nullopt;
  }

  std::uint32_t pick_price(Rng& rng, Side side) {
    const std::uint32_t away = rng.geometric(0.3, 40) * kTick;
    const std::uint64_t other = front(opposite(side));
    const std::uint32_t touch = other != 0 ? live_.at(other).price
                                           : (side == Side::Buy ? last_ + kTick : last_ - kTick);
    // Centred on the fair value but never crossing the other side.
    if (side == Side::Sell) return std::max(fair_ + kTick, touch + kTick) + away;
    const std::uint32_t top = std::min(fair_, touch > 2 * kTick ? touch - kTick : kTick);
    return top > away ? std::max(top - away, kTick) : kTick;
  }

  void rest(std::uint64_t ref, Side side, std::uint32_t price, std::uint32_t shares) {
    live_.emplace(ref, Live{price, shares, side, refs_.size()});
    refs_.push_back(ref);
    (side == Side::Buy ? bids_ : asks_)[price].push_back(ref);
  }

  void remove(std::uint64_t ref) {
    const auto it = live_.find(ref);
    const std::size_t slot = it->second.slot;
    refs_[slot] = refs_.back();
    live_.at(refs_[slot]).slot = slot;
    refs_.pop_back();
    live_.erase(it);
  }

  template <class Emit>
  void add(Rng& rng, std::uint64_t& next_ref, Emit&& emit) {
    Message m = base(rng.chance(0.03) ? 'F' : 'A');
    m.side = rng.chance(0.5) ? Side::Buy : Side::Sell;
    m.price = pick_price(rng, m.side);
    m.shares = static_cast<std::uint32_t>(100 * (1 + rng.below(5)));
    m.ref = next_ref++;
    rest(m.ref, m.side, m.price, m.shares);
    emit(m);
  }

  template <class Emit>
  void cancel(Rng& rng, std::uint64_t& next_ref, Emit&& emit) {
    std::uint64_t ref = refs_[rng.below(refs_.size())];
    // Half of the cancels pull a stale best quote when there is one.
    if (const auto stale = stale_side(); stale && rng.chance(0.5)) ref = front(*stale);
    Live& o = live_.at(ref);
    const std::uint64_t kind = rng.below(100);
    if (kind < 15) {
      Message m = base('U');
      m.ref = ref;
      m.new_ref = next_ref++;
      m.shares = static_cast<std::uint32_t>(100 * (1 + rng.below(5)));
      const Side side = o.side;
      remove(ref);
      m.price = pick_price(rng, side);
      rest(m.new_ref, side, m.price, m.shares);
      emit(m);
    } else if (kind < 25 && o.shares > 100) {
      Message m = base('X');
      m.ref = ref;
      m.shares = 100;
      o.shares -= 100;
      emit(m);
    } else {
      Message m = base('D');
      m.ref = ref;
      remove(ref);
      emit(m);
    }
  }

  template <class Emit>
  void market_order(Rng& rng, std::uint64_t& next_match, Emit&& emit) {
    Side resting = rng.chance(0.5) ? Side::Buy : Side::Sell;
    if (const auto stale = stale_side(); stale && rng.chance(0.7)) resting = *stale;
    std::uint32_t left = static_cast<std::uint32_t>(100 * (1 + rng.geometric(0.25, 30)));
    if (rng.chance(0.05)) {  // trade against a non-displayed order: no book change
      const std::uint64_t ref = front(resting);
      if (ref == 0) return;
      Message m = base('P');
      m.price = live_.at(ref).price;
      m.shares = left;
      m.match = next_match++;
      emit(m);
      return;
    }
    while (left > 0) {
      const std::uint64_t ref = front(resting);
      if (ref == 0) return;
      Live& o = live_.at(ref);
      Message m = base(rng.chance(0.02) ? 'C' : 'E');
      m.ref = ref;
      m.shares = std::min(left, o.shares);
      m.match = next_match++;
      if (m.type == 'C') m.price = o.price;
      left -= m.shares;
      o.shares -= m.shares;
      last_ = o.price;
      if (o.shares == 0) remove(ref);
      emit(m);
    }
  }

  std::uint16_t locate_;
  FlowConfig cfg_;
  std::uint32_t fair_ = kStartPrice;
  std::uint32_t last_ = kStartPrice;
  std::map<std::uint32_t, Queue> bids_, asks_;
  std::unordered_map<std::uint64_t, Live> live_;
  std::vector<std::uint64_t> refs_;
};

}  // namespace

std::vector<std::byte> generate_flow(const FlowConfig& cfg) {
  if (cfg.symbols == 0 || cfg.live_orders == 0) {
    throw std::invalid_argument("generate_flow: symbols and live_orders must be positive");
  }
  std::vector<std::byte> out;
  out.reserve(cfg.messages * 36);
  Rng rng(cfg.seed);
  std::uint64_t ts = 34'200'000'000'000ULL;  // 09:30
  std::uint64_t next_ref = 1, next_match = 1;
  std::size_t count = 0;

  std::vector<SymbolFlow> flows;
  for (std::uint16_t i = 1; i <= cfg.symbols; ++i) {
    flows.emplace_back(i, cfg);
    Message r;
    r.type = 'R';
    r.locate = i;
    r.ts = ts;
    r.stock = {'S', 'Y', 'N', static_cast<char>('A' + (i / 26) % 26), static_cast<char>('A' + i % 26)};
    encode_message(r, out);
  }
  Message open;
  open.type = 'S';
  open.event = 'Q';
  open.ts = ts;
  encode_message(open, out);

  const auto emit = [&](Message m) {
    m.ts = ts;  // all fills of one aggressive order share a timestamp
    encode_message(m, out);
    ++count;
  };
  while (count < cfg.messages) {
    ts += 1 + rng.below(2 * cfg.mean_gap_ns);
    flows[rng.below(flows.size())].step(rng, next_ref, next_match, emit);
  }
  return out;
}

}  // namespace qp
