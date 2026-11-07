#pragma once
#include "forecast.hpp"
#include "search_context.hpp"
#include <limits>

namespace lemoni::bot {
struct Options {
    int round_frames = 1800;
    int search_min = 2;
    int search_max = 9999;
    std::size_t vs_beam_width = 111, vs_depth = 6, vs_start_width = 9, vs_prefix_width = 41,
                vs_max_rollouts = 21;
    std::size_t solo_beam_width = 128, solo_depth = 10;
    bool solo = false;
    std::size_t next = 2;
    std::uint64_t node_limit = std::numeric_limits<std::uint64_t>::max();
};

using BotOptions = Options;

struct PlanResult {
    Result search;
    std::optional<std::uint64_t> draw_deadline;
};

// Everything a search needs, captured on the calling thread.
struct PlanRequest {
    GameSnapshot observation;
    std::optional<AttackThreat> threat;
    bool solo{};
    std::optional<std::uint64_t> draw_deadline;
    std::vector<Move> roots;
    bool complete = true;
    SoloContext context;
};

bool plan_stale(const PlanRequest &planned, const PlanRequest &current, int player);

class Bot {
  public:
    explicit Bot(int player, Options = {});

    int player() const { return player_; }

    const Options &options() const { return options_; }

    void reset();
    void set_player(int);
    void observe(const GameSnapshot &);
    PlanRequest request(const GameSnapshot &) const;
    PlanResult search(const PlanRequest &, const SearchBudget & = {}) const;

    std::uint64_t completed_chain_rounds() const { return chain_rounds_; }

    int chain_remaining_frames(std::uint64_t frame) const;
    std::optional<std::uint64_t> chain_deadline() const;

    std::uint64_t chain_draw_deadline(std::uint64_t frame) const {
        return chain_deadline().value_or(frame + strategy_context(frame).remaining_frames);
    }

    bool solo(const GameSnapshot &o) const {
        return options_.solo || o.rules.mode == MatchMode::Solo || opponent_overwhelmed_;
    }

  private:
    struct SoloRestart {
        std::uint64_t piece{}, finished{};
    };

    void observe_strategy(const GameSnapshot &, const StrategyInput &);
    void reset_strategy();
    void start_chain(const GameSnapshot &);

    SoloContext strategy_context(std::uint64_t frame) const;

    int player_;
    Options options_;
    int round_frames_;
    bool pending_restart_{}, opponent_overwhelmed_{};
    std::optional<std::uint64_t> chain_start_, last_frame_, deadline_, solo_since_;
    std::uint64_t chain_rounds_{};
    std::optional<std::uint64_t> round_id_;
    std::optional<SoloRestart> solo_restart_;
};

} // namespace lemoni::bot

namespace lemoni {
using bot::Bot;
using bot::plan_stale;
using bot::PlanRequest;
using bot::PlanResult;
} // namespace lemoni
