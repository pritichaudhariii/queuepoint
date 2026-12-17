#include "qp/itch.hpp"

#include <algorithm>
#include <stdexcept>

namespace qp {
namespace {

// Byte-wise reads: no alignment or aliasing assumptions, and compilers turn
// them into a single load plus byte swap.
template <int N>
std::uint64_t get(const std::byte* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < N; ++i) v = (v << 8) | std::to_integer<std::uint64_t>(p[i]);
  return v;
}

std::uint32_t get32(const std::byte* p) { return static_cast<std::uint32_t>(get<4>(p)); }

void put(std::vector<std::byte>& out, std::uint64_t v, int bytes) {
  for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xff));
}

void put_stock(std::vector<std::byte>& out, const std::array<char, 8>& s) {
  for (char c : s) out.push_back(static_cast<std::byte>(c == 0 ? ' ' : c));
}

std::size_t message_length(char type) {
  switch (type) {
    case 'S': return 12;
    case 'R': return 39;
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    case 'P': return 44;
    default: return 0;
  }
}

bool get_side(std::byte b, Side& out) {
  const char c = static_cast<char>(b);
  if (c != 'B' && c != 'S') return false;
  out = c == 'B' ? Side::Buy : Side::Sell;
  return true;
}

void get_stock(const std::byte* p, std::array<char, 8>& out) {
  std::transform(p, p + 8, out.begin(), [](std::byte b) { return static_cast<char>(b); });
}

}  // namespace

ParseStatus parse_message(std::span<const std::byte> payload, Message& out) {
  if (payload.empty()) return ParseStatus::BadLength;
  const std::byte* p = payload.data();
  const char type = static_cast<char>(p[0]);
  const std::size_t want = message_length(type);
  if (want == 0) return ParseStatus::Ignored;
  if (payload.size() != want) return ParseStatus::BadLength;

  out = Message{};
  out.type = type;
  out.locate = static_cast<std::uint16_t>(get<2>(p + 1));
  out.ts = get<6>(p + 5);
  switch (type) {
    case 'S':
      out.event = static_cast<char>(p[11]);
      break;
    case 'R':
      get_stock(p + 11, out.stock);
      break;
    case 'A':
    case 'F':
    case 'P':
      out.ref = get<8>(p + 11);
      if (!get_side(p[19], out.side)) return ParseStatus::BadField;
      out.shares = get32(p + 20);
      get_stock(p + 24, out.stock);
      out.price = get32(p + 32);
      if (type == 'P') out.match = get<8>(p + 36);
      break;
    case 'E':
    case 'C':
      out.ref = get<8>(p + 11);
      out.shares = get32(p + 19);
      out.match = get<8>(p + 23);
      if (type == 'C') {
        const char printable = static_cast<char>(p[31]);
        if (printable != 'Y' && printable != 'N') return ParseStatus::BadField;
        out.printable = printable == 'Y';
        out.price = get32(p + 32);
      }
      break;
    case 'X':
      out.ref = get<8>(p + 11);
      out.shares = get32(p + 19);
      break;
    case 'D':
      out.ref = get<8>(p + 11);
      break;
    case 'U':
      out.ref = get<8>(p + 11);
      out.new_ref = get<8>(p + 19);
      out.shares = get32(p + 27);
      out.price = get32(p + 31);
      break;
    default:
      return ParseStatus::Ignored;
  }
  return ParseStatus::Ok;
}

FrameReader::Status FrameReader::next(std::span<const std::byte>& payload) {
  const std::size_t left = data_.size() - pos_;
  if (left == 0) return Status::End;
  if (left < 2) return Status::Truncated;
  const auto len = static_cast<std::size_t>(get<2>(data_.data() + pos_));
  if (left - 2 < len) return Status::Truncated;
  payload = data_.subspan(pos_ + 2, len);
  pos_ += 2 + len;
  return Status::Frame;
}

void encode_message(const Message& m, std::vector<std::byte>& out) {
  const std::size_t len = message_length(m.type);
  if (len == 0) throw std::invalid_argument("encode_message: unsupported type");
  put(out, len, 2);
  const std::size_t start = out.size();
  out.push_back(static_cast<std::byte>(m.type));
  put(out, m.locate, 2);
  put(out, 0, 2);  // tracking number
  put(out, m.ts, 6);
  const auto side = static_cast<std::byte>(m.side == Side::Buy ? 'B' : 'S');
  switch (m.type) {
    case 'S':
      out.push_back(static_cast<std::byte>(m.event));
      break;
    case 'R':
      put_stock(out, m.stock);
      break;
    case 'A':
    case 'F':
    case 'P':
      put(out, m.ref, 8);
      out.push_back(side);
      put(out, m.shares, 4);
      put_stock(out, m.stock);
      put(out, m.price, 4);
      if (m.type == 'P') put(out, m.match, 8);
      break;
    case 'E':
    case 'C':
      put(out, m.ref, 8);
      put(out, m.shares, 4);
      put(out, m.match, 8);
      if (m.type == 'C') {
        out.push_back(static_cast<std::byte>(m.printable ? 'Y' : 'N'));
        put(out, m.price, 4);
      }
      break;
    case 'X':
      put(out, m.ref, 8);
      put(out, m.shares, 4);
      break;
    case 'D':
      put(out, m.ref, 8);
      break;
    case 'U':
      put(out, m.ref, 8);
      put(out, m.new_ref, 8);
      put(out, m.shares, 4);
      put(out, m.price, 4);
      break;
    default:
      break;
  }
  // F's attribution and R's listing fields are not modelled: pad with spaces.
  out.resize(start + len, static_cast<std::byte>(' '));
}

}  // namespace qp
