#pragma once
#include "control.hpp"
#include "engine.hpp"
#include <cstddef>
#include <optional>
#include <vector>

namespace lemoni {
std::uint8_t spawn_reachable_columns(const std::array<std::uint16_t, width> &, const RuleConfig &);

class SpawnReachability {
  public:
    explicit SpawnReachability(const RuleConfig &rules) : rules_(rules), entries_(capacity) {}

    std::uint8_t columns(const std::array<std::uint16_t, width> &);

  private:
    static constexpr std::size_t capacity = 1024;

    struct Entry {
        std::array<std::uint16_t, width> cols{};
        std::uint8_t columns{};
    };

    RuleConfig rules_;
    std::vector<Entry> entries_;
};

struct Movegen {
    RuleConfig rules;
    ControlState initial{};
    int max_frames = 256;

    // Moves for a pair drawn at spawn, ignoring initial. Reuse collision-free spawn prefixes and
    // calculate their remaining drop, searching only when those routes are blocked.
    std::vector<Move> generate(const State &, Pair) const;

    // Control search over all inputs, also trying generate()'s route where it is faster.
    std::vector<Move> generate_accurate(const State &, Pair, std::size_t depth) const;
    // Whether generate_accurate() would find the placement at depth zero, searching only until it does.
    bool reaches(const State &, Pair, Placement) const;

    // Reconstruct inputs only for a selected root placement, outside beam search.
    std::optional<std::vector<InputFrame>> route(const State &, Pair, Placement) const;
};
} // namespace lemoni
