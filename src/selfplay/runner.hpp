#pragma once
#include "client.hpp"
#include "replay.hpp"
#include "stats.hpp"

namespace lemoni::selfplay {
struct RunnerConfig {
    RuleConfig rules = ppc_rules();
    std::array<BotOptions, 2> bots;
    int frame_limit = 144000;
    std::uint64_t replay_every = 1000;
    std::filesystem::path output;
};

struct GameResult {
    Outcome outcome = Outcome::Playing;
    std::uint64_t frames{}, input_hash{};
    std::array<std::int64_t, 2> scores{};
    std::array<std::uint64_t, 2> pieces{}, searches{}, nodes{}, divergences{};
    std::array<double, 2> search_ms{};
    std::array<int, 2> max_chain{};
};

struct PairResult {
    std::uint64_t id{}, seed{};
    std::array<GameResult, 2> games;
    std::array<int, 2> half_points{};
    std::string error;
    bool unresolved{};
};

PairResult run_pair(std::uint64_t id, std::uint64_t seed, const RunnerConfig &,
                    std::array<BotClient *, 2> bots, std::stop_token = {});
std::string pair_line(const PairResult &);
Expected<PairResult> parse_pair_line(std::string_view);
} // namespace lemoni::selfplay
