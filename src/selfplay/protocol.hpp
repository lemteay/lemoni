#pragma once
#include "controller.hpp"
#include <span>

namespace lemoni::selfplay {
inline constexpr std::uint32_t protocol_version = 1;
using Bytes = std::vector<std::uint8_t>;

struct BotReply {
    InputFrame input;
    BotMetrics metrics;
    bool decision{}; // A search finished since the previous reply; derived by BotClient, not encoded.
};

class Encoder {
  public:
    Bytes data;
    void u32(std::uint32_t);
    void u64(std::uint64_t);

    void i32(std::int32_t v) { u32(std::bit_cast<std::uint32_t>(v)); }

    void i64(std::int64_t v) { u64(std::bit_cast<std::uint64_t>(v)); }

    void real(double v) { u64(std::bit_cast<std::uint64_t>(v)); }

    void boolean(bool v) { u32(v); }

    void options(const BotOptions &);
    void observation(const lemoni::GameSnapshot &);
    void reply(const BotReply &);
};

class Decoder {
  public:
    explicit Decoder(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    std::uint32_t u32();
    std::uint64_t u64();

    std::int32_t i32() { return std::bit_cast<std::int32_t>(u32()); }

    std::int64_t i64() { return std::bit_cast<std::int64_t>(u64()); }

    double real();
    bool boolean();
    BotOptions options();
    lemoni::GameSnapshot observation();
    BotReply reply();

  private:
    std::span<const std::uint8_t> bytes_;
    std::size_t cursor_{};
};
} // namespace lemoni::selfplay
