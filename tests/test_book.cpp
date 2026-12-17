#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string_view>

#include "qp/book.hpp"
#include "qp/generator.hpp"
#include "qp/rng.hpp"

using namespace qp;

namespace {

// Slow and obvious: keeps only the orders and recomputes levels on demand.
class ReferenceBook {
 public:
  bool apply(const Message& m) {
    const auto it = orders_.find(m.ref);
    const bool known = it != orders_.end();
    switch (m.type) {
      case 'A':
      case 'F':
        if (known || m.ref == 0 || m.shares == 0) return false;
        orders_[m.ref] = {0, m.price, m.shares, m.locate, m.side};
        return true;
      case 'E':
      case 'C':
      case 'X':
        if (!known || m.shares == 0 || m.shares > it->second.shares) return false;
        it->second.shares -= m.shares;
        if (it->second.shares == 0) orders_.erase(it);
        return true;
      case 'D':
        return orders_.erase(m.ref) == 1;
      case 'U': {
        if (!known || m.shares == 0 || m.new_ref == 0 || orders_.contains(m.new_ref)) return false;
        Order o = it->second;
        orders_.erase(it);
        o.price = m.price;
        o.shares = m.shares;
        orders_[m.new_ref] = o;
        return true;
      }
      default:
        return false;
    }
  }

  std::vector<Level> levels(std::uint16_t locate, Side side) const {
    std::map<std::uint32_t, Level> by_price;
    for (const auto& [ref, o] : orders_) {
      if (o.locate != locate || o.side != side) continue;
      Level& l = by_price[o.price];
      l.price = o.price;
      ++l.orders;
      l.shares += o.shares;
    }
    std::vector<Level> out;
    for (const auto& [price, l] : by_price) out.push_back(l);
    if (side == Side::Sell) std::reverse(out.begin(), out.end());
    return out;
  }

 private:
  std::map<std::uint64_t, Order> orders_;
};

template <class B>
void expect_same(const B& books, const ReferenceBook& ref, std::uint16_t locate) {
  for (const Side side : {Side::Buy, Side::Sell}) {
    const auto want = ref.levels(locate, side);
    const auto& got = books.levels(locate, side);
    ASSERT_EQ(got.size(), want.size());
    for (std::size_t i = 0; i < got.size(); ++i) {
      ASSERT_EQ(got[i].price, want[i].price);
      ASSERT_EQ(got[i].shares, want[i].shares);
      ASSERT_EQ(got[i].orders, want[i].orders);
    }
  }
}

template <class T>
class BookTest : public ::testing::Test {};
using BookTypes = ::testing::Types<Books<StdOrderMap>, Books<FlatOrderMap>>;
TYPED_TEST_SUITE(BookTest, BookTypes);

}  // namespace

TYPED_TEST(BookTest, MatchesReferenceOnGeneratedFlow) {
  FlowConfig cfg;
  cfg.symbols = 3;
  cfg.messages = 20'000;
  cfg.live_orders = 60;
  const auto data = generate_flow(cfg);
  TypeParam books;
  ReferenceBook ref;
  FrameReader r(data);
  std::span<const std::byte> p;
  Message m;
  std::map<char, int> seen;
  while (r.next(p) == FrameReader::Status::Frame) {
    ASSERT_EQ(parse_message(p, m), ParseStatus::Ok);
    ++seen[m.type];
    const ApplyStatus s = books.apply(m);
    if (s == ApplyStatus::NoBookChange) continue;
    ASSERT_EQ(s, ApplyStatus::Ok) << m.type;
    ASSERT_TRUE(ref.apply(m));
    expect_same(books, ref, m.locate);
    const Level* bid = books.best(m.locate, Side::Buy);
    const Level* ask = books.best(m.locate, Side::Sell);
    if (bid != nullptr && ask != nullptr) {
      ASSERT_LT(bid->price, ask->price) << "crossed book";
    }
  }
  EXPECT_EQ(seen.size(), 10u) << "the generator should emit every supported type";
}

// Arbitrary messages, most of them inconsistent: both books must agree on which
// to reject, and a rejected message must change nothing.
TYPED_TEST(BookTest, MatchesReferenceOnHostileMessages) {
  Rng rng(11);
  const std::string_view types = "AFECXDU";
  TypeParam books;
  ReferenceBook ref;
  int rejected = 0;
  for (int i = 0; i < 30'000; ++i) {
    Message m;
    m.type = types[rng.below(types.size())];
    m.locate = static_cast<std::uint16_t>(rng.below(2));
    m.side = rng.chance(0.5) ? Side::Buy : Side::Sell;
    m.ref = rng.below(40);
    m.new_ref = rng.below(40);
    m.shares = static_cast<std::uint32_t>(rng.below(5));
    m.price = static_cast<std::uint32_t>(rng.below(12));
    const bool ok = books.apply(m) == ApplyStatus::Ok;
    ASSERT_EQ(ok, ref.apply(m));
    rejected += !ok;
    expect_same(books, ref, 0);
    expect_same(books, ref, 1);
  }
  EXPECT_GT(rejected, 1'000);
}
