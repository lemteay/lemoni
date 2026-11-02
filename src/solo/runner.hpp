#pragma once
#include "match.hpp"
#include <iosfwd>
#include <string>
#include <vector>

namespace lemoni {
struct Replay;

struct RunOptions {
    int frames = 1800;
    std::size_t beam_width = 148;
    std::size_t depth = 10;
    std::size_t next_count = 2;
    std::size_t rollout_samples = 3;
    // A timed search adds rollouts up to this total while time remains.
    std::size_t max_rollout_samples = 16;
    int search_min = 2;
    int search_max = 8;
    bool details{}, summaries{};
};

struct RunSummary {
    std::string reason = "deadline";
    std::uint64_t turns{}, nodes{}, frames{};
    std::int64_t peak_score{}, chain_score{};
    double search_ms{};
    std::vector<double> search_times_ms;
    bool replay_verified{};
    bool timeout{};
};

RunSummary run_solo(Match<GridBoard> &, const RunOptions &, std::ostream &, Replay * = nullptr);
} // namespace lemoni
