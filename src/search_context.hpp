#pragma once
#include "forecast.hpp"
#include "search.hpp"
#include "snapshot.hpp"

namespace lemoni {
struct StrategyChain {
    std::uint64_t finishes{};
    BoardData final{};
    std::vector<IncomingAttack> future;
};

struct StrategyInput {
    std::optional<StrategyChain> own, opponent;
};

bool plan_outdated(const GameSnapshot &, const GameSnapshot &, int player,
                   const std::optional<AttackThreat> &before_threat = {},
                   const std::optional<AttackThreat> &after_threat = {}, bool solo = false);
enum class OpponentRead { None, Search };

VersusSearchContext versus_context(const Searcher &, const GameSnapshot &, int player,
                                   const std::optional<AttackThreat> &, OpponentRead = OpponentRead::Search);
StrategyInput strategy_input(const GameSnapshot &, int player);

bool use_solo_counter(const GameSnapshot &, const AttackThreat &, int player = 0);
} // namespace lemoni
