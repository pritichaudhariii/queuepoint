#include <gtest/gtest.h>
#include <string_view>

#include "qp/generator.hpp"
#include "qp/itch.hpp"
#include "qp/rng.hpp"

using namespace qp;

namespace {

std::vector<std::byte> bytes(std::initializer_list<int> v) {
  std::vector<std::byte> out;
  for (int b : v) out.push_back(static_cast<std::byte>(b));
  return out;
}

}  // namespace

// Hand-written from the field table in the spec, so a mistake shared by our
// encoder and parser cannot hide here.
TEST(Itch, ParsesAddOrderFromSpecLayout) {
  const auto p = bytes({'A', 0x01, 0x02, 0, 0, 0x1F, 0x1A, 0xCE, 0xDB, 0x00, 0x01,  // locate, tracking, time
                        0, 0, 0, 0, 0, 0, 0x30, 0x39, 'S', 0, 0, 0x01, 0x2C,       // ref, side, shares
                        'A', 'B', 'C', 'D', ' ', ' ', ' ', ' ', 0, 0x0F, 0x42, 0x40});
  Message m;
  ASSERT_EQ(parse_message(p, m), ParseStatus::Ok);
  EXPECT_EQ(m.locate, 0x0102);
  EXPECT_EQ(m.ts, 0x1F1ACEDB0001ULL);
  EXPECT_EQ(m.ref, 12345u);
  EXPECT_EQ(m.side, Side::Sell);
  EXPECT_EQ(m.shares, 300u);
  EXPECT_EQ(m.price, 1'000'000u);
  EXPECT_EQ(m.stock[3], 'D');
}

TEST(Itch, ParsesReplaceAndExecutedWithPriceFromSpecLayout) {
  const auto u = bytes({'U', 0, 7, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 5,
                        0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 100, 0, 0, 1, 0});
  Message m;
  ASSERT_EQ(parse_message(u, m), ParseStatus::Ok);
  EXPECT_EQ(m.ref, 5u);
  EXPECT_EQ(m.new_ref, 6u);
  EXPECT_EQ(m.shares, 100u);
  EXPECT_EQ(m.price, 256u);

  auto c = bytes({'C', 0, 7, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 5,
                  0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 8, 'N', 0, 0, 1, 0});
  ASSERT_EQ(parse_message(c, m), ParseStatus::Ok);
  EXPECT_EQ(m.match, 8u);
  EXPECT_FALSE(m.printable);
  EXPECT_EQ(m.price, 256u);
  c[31] = std::byte{'?'};
  EXPECT_EQ(parse_message(c, m), ParseStatus::BadField);
}

TEST(Itch, RoundTripsEveryType) {
  for (const char type : {'S', 'R', 'A', 'F', 'E', 'C', 'X', 'D', 'U', 'P'}) {
    Message in;
    in.type = type;
    in.locate = 513;
    in.ts = 0x0000FFFFFFFFFFFFULL;
    if (type == 'S') in.event = 'O';
    if (type != 'S' && type != 'R') in.ref = 0x0102030405060708ULL;
    std::vector<std::byte> buf;
    encode_message(in, buf);
    FrameReader r(buf);
    std::span<const std::byte> p;
    ASSERT_EQ(r.next(p), FrameReader::Status::Frame) << type;
    Message out;
    ASSERT_EQ(parse_message(p, out), ParseStatus::Ok) << type;
    EXPECT_EQ(out.type, type);
    EXPECT_EQ(out.locate, in.locate);
    EXPECT_EQ(out.ts, in.ts);
    EXPECT_EQ(out.ref, in.ref);
    EXPECT_EQ(out.event, in.event);
    EXPECT_EQ(r.next(p), FrameReader::Status::End);
  }
}

TEST(Itch, WrongLengthIsRejectedAndUnknownTypeIsIgnored) {
  Message m;
  EXPECT_EQ(parse_message({}, m), ParseStatus::BadLength);
  EXPECT_EQ(parse_message(bytes({'D', 0, 1}), m), ParseStatus::BadLength);
  EXPECT_EQ(parse_message(bytes({'H', 0, 1}), m), ParseStatus::Ignored);
}

// Heap copies of the exact size, so ASan catches a read one byte past the end.
TEST(Itch, EveryTruncationStopsCleanly) {
  FlowConfig cfg;
  cfg.messages = 40;
  const auto full = generate_flow(cfg);
  for (std::size_t n = 0; n <= full.size(); ++n) {
    const std::vector<std::byte> cut(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(n));
    FrameReader r(cut);
    std::span<const std::byte> p;
    Message m;
    FrameReader::Status st;
    while ((st = r.next(p)) == FrameReader::Status::Frame) {
      ASSERT_EQ(parse_message(p, m), ParseStatus::Ok);
    }
    EXPECT_EQ(st == FrameReader::Status::End, r.offset() == n);
  }
}

TEST(Itch, RandomBytesNeverReadOutOfBounds) {
  Rng rng(3);
  const std::string_view types = "SRAFECXDUP";
  for (int i = 0; i < 20'000; ++i) {
    std::vector<std::byte> buf(rng.below(60));
    for (auto& b : buf) b = static_cast<std::byte>(rng.next());
    if (buf.size() > 2 && rng.chance(0.8)) {
      buf[0] = std::byte{0};
      buf[1] = static_cast<std::byte>(rng.below(60));
      buf[2] = static_cast<std::byte>(types[rng.below(types.size())]);
    }
    FrameReader r(buf);
    std::span<const std::byte> p;
    Message m;
    while (r.next(p) == FrameReader::Status::Frame) parse_message(p, m);
    EXPECT_LE(r.offset(), buf.size());
  }
}
