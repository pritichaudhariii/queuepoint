#include <gtest/gtest.h>

#include <cstdlib>
#include <stdexcept>

#include "qp/generator.hpp"
#include "qp/rng.hpp"
#include "qp/simulator.hpp"
#include "qp/strategies.hpp"

using namespace qp;

namespace {

constexpr std::uint64_t kLatency = 10;

Message msg(char type, std::uint64_t ts, std::uint64_t ref, std::uint32_t shares = 0,
            std::uint32_t price = 0, Side side = Side::Buy) {
  Message m;
  m.type = type;
  m.locate = 1;
  m.ts = ts;
  m.ref = ref;
  m.shares = shares;
  m.price = price;
  m.side = side;
  return m;
}

struct Scenario {
  explicit Scenario(FillModel model) : sim({1, kLatency, model}) {}
  void send(const Message& m) { sim.on_message(m, nullptr); }
  Simulator sim;
};

}  // namespace

// The bug this project is about. 500 shares are queued at 100 before we join;
// a trade for 100 of them does not reach us, but fill-on-touch says it does.
TEST(Simulator, TouchModelFillsFromTheBackOfTheQueueAndQueueModelDoesNot) {
  for (const FillModel model : {FillModel::Touch, FillModel::Queue}) {
    Scenario s(model);
    s.send(msg('A', 1, 1, 500, 100));
    const auto id = s.sim.submit(Side::Buy, 100, 100);
    s.send(msg('A', 50, 2, 300, 100));  // behind us
    s.send(msg('E', 60, 1, 100));
    EXPECT_EQ(s.sim.order(id).passive, model == FillModel::Touch ? 100u : 0u);
  }
}

TEST(Simulator, QueueAdvancesOnTradesAndCancelsAheadOnly) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 1, 1, 500, 100));
  s.send(msg('A', 2, 2, 200, 100));
  const auto id = s.sim.submit(Side::Buy, 100, 150);
  s.send(msg('A', 50, 3, 300, 100));
  s.send(msg('A', 51, 4, 300, 100));
  EXPECT_EQ(s.sim.order(id).ahead, 700u);
  s.send(msg('X', 60, 3, 100));  // behind: no progress
  EXPECT_EQ(s.sim.order(id).ahead, 700u);
  s.send(msg('D', 61, 2));  // ahead
  EXPECT_EQ(s.sim.order(id).ahead, 500u);
  s.send(msg('E', 62, 1, 500));
  EXPECT_EQ(s.sim.order(id).ahead, 0u);
  EXPECT_EQ(s.sim.order(id).passive, 0u);
  s.send(msg('E', 63, 3, 100));  // reached an order behind us, so it was ours
  EXPECT_EQ(s.sim.order(id).passive, 100u);
  s.send(msg('E', 64, 3, 100));
  EXPECT_EQ(s.sim.order(id).passive, 150u);
  EXPECT_TRUE(s.sim.order(id).done);
}

TEST(Simulator, ReplaceLosesPriority) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 1, 1, 500, 100));
  const auto id = s.sim.submit(Side::Buy, 100, 100);
  Message u = msg('U', 50, 1, 500, 100);
  u.new_ref = 9;
  s.send(u);
  EXPECT_EQ(s.sim.order(id).ahead, 0u);
  s.send(msg('E', 51, 9, 100));
  EXPECT_EQ(s.sim.order(id).passive, 100u);
}

TEST(Simulator, TradeThroughOurPriceFillsUs) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 1, 1, 100, 90));
  const auto id = s.sim.submit(Side::Buy, 95, 100);
  s.send(msg('E', 50, 1, 60));
  EXPECT_EQ(s.sim.order(id).passive, 60u);
  ASSERT_EQ(s.sim.fills().size(), 1u);
  EXPECT_EQ(s.sim.fills()[0].price, 95u);  // at our limit, not the worse print
  s.send(msg('A', 51, 2, 70, 95, Side::Sell));  // a sell arriving at our price
  EXPECT_EQ(s.sim.order(id).passive, 100u);
}

TEST(Simulator, OneTradeIsNotHandedToTwoOfOurOrders) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 1, 1, 100, 90));
  const auto a = s.sim.submit(Side::Buy, 95, 100);
  const auto b = s.sim.submit(Side::Buy, 95, 100);
  s.send(msg('E', 50, 1, 100));
  EXPECT_EQ(s.sim.order(a).passive + s.sim.order(b).passive, 100u);
}

TEST(Simulator, LatencyDelaysOrdersAndCancels) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 100, 1, 400, 100));
  const auto id = s.sim.submit(Side::Buy, 100, 100);  // arrives at 110
  s.send(msg('A', 110, 2, 400, 100));                 // tie: history goes first
  EXPECT_FALSE(s.sim.order(id).live);
  s.send(msg('A', 111, 3, 400, 100));
  EXPECT_TRUE(s.sim.order(id).live);
  EXPECT_EQ(s.sim.order(id).ahead, 800u);
  s.sim.cancel(id);  // arrives at 121
  s.send(msg('D', 112, 1));
  s.send(msg('D', 113, 2));
  s.send(msg('E', 121, 3, 40));  // still working, so it fills
  EXPECT_EQ(s.sim.order(id).passive, 40u);
  s.send(msg('E', 122, 3, 40));
  EXPECT_EQ(s.sim.order(id).passive, 40u);
  EXPECT_TRUE(s.sim.order(id).done);
}

TEST(Simulator, MarketableOrderWalksTheBookAndIocDropsTheRest) {
  Scenario s(FillModel::Queue);
  s.send(msg('A', 1, 1, 100, 101, Side::Sell));
  s.send(msg('A', 2, 2, 100, 102, Side::Sell));
  const auto id = s.sim.submit(Side::Buy, 102, 250, true);
  s.send(msg('A', 50, 3, 100, 90));
  EXPECT_EQ(s.sim.order(id).aggressive, 200u);
  EXPECT_TRUE(s.sim.order(id).done);
  EXPECT_EQ(s.sim.fills()[0].price, 101u);
  EXPECT_EQ(s.sim.fills()[1].price, 102u);
}

// Recomputes the queue ahead from scratch after every message, by walking all
// historical orders, and compares it with the incrementally kept counter.
TEST(Simulator, AheadMatchesAFullRecount) {
  class Prober : public Strategy {
   public:
    void on_market(Simulator& sim) override {
      if (++n_ % 37 == 0) {
        const Side side = rng_.chance(0.5) ? Side::Buy : Side::Sell;
        if (const Level* l = sim.books().best(1, side)) sim.submit(side, l->price, 100);
      }
      if (n_ % 101 == 0 && !sim.orders().empty()) sim.cancel(1 + rng_.below(sim.orders().size()));
    }
    Rng rng_{5};
    int n_ = 0;
  } prober;
  FlowConfig cfg;
  cfg.messages = 15'000;
  cfg.live_orders = 80;
  const auto data = generate_flow(cfg);
  Simulator sim({1, 5'000'000, FillModel::Queue});
  std::vector<std::uint64_t> refs;
  FrameReader r(data);
  std::span<const std::byte> p;
  Message m;
  std::size_t compared = 0;
  while (r.next(p) == FrameReader::Status::Frame) {
    ASSERT_EQ(parse_message(p, m), ParseStatus::Ok);
    sim.on_message(m, &prober);
    if (m.type == 'A' || m.type == 'F') refs.push_back(m.ref);
    if (m.type == 'U') refs.push_back(m.new_ref);
    SimBooks books = sim.books();  // find() is non-const
    std::erase_if(refs, [&](std::uint64_t ref) { return books.find(ref) == nullptr; });
    for (const SimOrder& o : sim.orders()) {
      ASSERT_LE(o.passive + o.aggressive, o.shares);
      if (!o.live) continue;
      std::uint64_t ahead = 0;
      for (const std::uint64_t ref : refs) {
        const Order* h = books.find(ref);
        if (h->side == o.side && h->price == o.price && h->seq < o.arrival_seq) ahead += h->shares;
      }
      ASSERT_EQ(o.ahead, ahead);
      ++compared;
    }
  }
  EXPECT_GT(compared, 1'000u);
}

TEST(Simulator, StrategiesRunAndRespectTheirLimits) {
  FlowConfig cfg;
  cfg.messages = 100'000;
  const auto data = generate_flow(cfg);

  Simulator twap_sim({1, 50'000, FillModel::Queue});
  Twap::Config tc;
  tc.slices = 10;
  Twap twap(tc);
  twap_sim.run(data, twap);
  std::uint64_t bought = 0;
  for (const Fill& f : twap_sim.fills()) bought += f.shares;
  EXPECT_EQ(bought, 10u * tc.child_shares);  // residuals cross, so it always completes

  Simulator mm_sim({1, 50'000, FillModel::Queue});
  MarketMaker::Config mc;
  mc.max_inventory = 300;
  MarketMaker mm(mc);
  mm_sim.run(data, mm);
  std::int64_t inventory = 0;
  for (const Fill& f : mm_sim.fills()) {
    inventory += f.side == Side::Buy ? std::int64_t{f.shares} : -std::int64_t{f.shares};
    ASSERT_LE(std::abs(inventory), mc.max_inventory);
  }
  EXPECT_GT(mm_sim.fills().size(), 0u);
}

TEST(Simulator, RunRejectsBadInput) {
  FlowConfig cfg;
  cfg.messages = 100;
  auto data = generate_flow(cfg);
  MarketMaker mm({});
  data.pop_back();
  EXPECT_THROW(Simulator({}).run(data, mm), std::runtime_error);

  std::vector<std::byte> orphan;
  encode_message(msg('D', 1, 77), orphan);
  EXPECT_THROW(Simulator({}).run(orphan, mm), std::runtime_error);
}
