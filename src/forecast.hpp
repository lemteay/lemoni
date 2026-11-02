#pragma once
#include "snapshot.hpp"
#include <string>

namespace lemoni {
struct ChainForecast {
    std::uint64_t confirms{};
    int chains{};
    std::int64_t score{}, minimum{}, maximum{};
    BoardData final{};
    std::vector<AttackPulse> pulses;
    int initial_cells{}, removed_cells{};
    bool operator==(const ChainForecast &) const = default;
};

struct AttackThreat {
    ChainForecast chain;
    // Attacks awaiting effect, including outgoing pulses already converted by the game.
    std::vector<AttackPulse> future;
    bool operator==(const AttackThreat &) const = default;
};

std::optional<AttackThreat> snapshot_threat(const GameSnapshot &, int attacking_player);
std::string snapshot_unknowns(const GameSnapshot &);
bool snapshot_complete(const GameSnapshot &);
bool searchable(const GameSnapshot &, int player);
} // namespace lemoni
