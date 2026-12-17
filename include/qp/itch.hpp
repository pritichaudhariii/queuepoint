#pragma once
// Nasdaq TotalView-ITCH 5.0 wire format: big-endian fields, each message
// preceded by a two-byte big-endian length (the framing of the daily files).
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace qp {

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

// One flat struct for every supported type. Fields a type does not carry stay zero.
struct Message {
  char type = 0;
  Side side = Side::Buy;
  char event = 0;       // S: event code
  bool printable = true;  // C: whether the execution is reported to the tape
  std::uint16_t locate = 0;
  std::uint32_t shares = 0;
  std::uint32_t price = 0;  // fixed point, 4 decimals
  std::uint64_t ts = 0;     // nanoseconds since midnight
  std::uint64_t ref = 0;
  std::uint64_t new_ref = 0;  // U only
  std::uint64_t match = 0;
  std::array<char, 8> stock{};
};

enum class ParseStatus : std::uint8_t {
  Ok,
  Ignored,    // a type this engine does not use (trading status, NOII, ...)
  BadLength,  // payload length is wrong for its type
  BadField,   // a field holds a value the spec does not allow
};

// Parses one payload (without the length prefix). Never reads past the span.
ParseStatus parse_message(std::span<const std::byte> payload, Message& out);

// Walks length-prefixed frames. Stops for good at a truncated frame.
class FrameReader {
 public:
  enum class Status : std::uint8_t { Frame, End, Truncated };

  explicit FrameReader(std::span<const std::byte> data) : data_(data) {}
  Status next(std::span<const std::byte>& payload);
  std::size_t offset() const { return pos_; }

 private:
  std::span<const std::byte> data_;
  std::size_t pos_ = 0;
};

// Appends one length-prefixed message. Throws std::invalid_argument on an
// unsupported type.
void encode_message(const Message& m, std::vector<std::byte>& out);

}  // namespace qp
