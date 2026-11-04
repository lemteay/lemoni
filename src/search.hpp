#pragma once
#include "engine.hpp"
#include "evaluate.hpp"
#include "tt.hpp"
#include <chrono>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

namespace lemoni {
inline constexpr int max_search_depth = 32;
inline constexpr std::size_t default_scenario_samples = 3;
inline constexpr std::size_t versus_scenario_samples = 2;

struct Candidate {
    Placement placement;
    std::size_t root_index{};
    State state;
    double fire{}; // Mean over rollouts of the best trusted fire score.
    double eval{}; // Mean over rollouts of the best eval.
    double rank{};
    // Known-pair placements toward the best-ranked rollout outcome.
    std::vector<Placement> sequence{};
};

struct ScenarioStats {
    std::size_t rollouts{}, completed_rollouts{}, closed_rollouts{}, min_depth{}, max_depth{};
    TTStats board_cache;
    std::size_t beam_width{}, passes{}, completed_passes{};
};

struct Result {
    std::vector<Candidate> candidates;
    std::uint64_t nodes{};
    std::size_t completed_depth{};
    std::size_t rollout_depth{};
    std::size_t rollout_samples{};
    double elapsed_ms{};
    bool budget_exhausted{}, cancelled{};
    ScenarioStats scenarios;
};

struct SearchOptions {
    std::size_t beam_width = 512;
    std::size_t max_depth = 3;
    // 60 Hz; negative is unlimited.
    int search_frames = -1;
    std::uint64_t node_limit = std::numeric_limits<std::uint64_t>::max();
    std::size_t tt_entries = 4096;
    // Finite budgets finish a narrow search before widening.
    std::size_t scenario_start_width = 4;
    std::size_t scenario_prefix_width = 32;
    std::size_t max_rollout_samples = 16;
    // Fires found beyond the known pairs are discounted.
    double scenario_fire_trust = 0.9664;
};

struct SearchBudget {
    std::stop_token stop{};
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    // Receives the result of each completed scenario pass, so callers can act before the search ends.
    std::function<void(const Result &)> on_pass{};

    bool interrupted() const {
        return stop.stop_requested() || (deadline != std::chrono::steady_clock::time_point::max() &&
                                         std::chrono::steady_clock::now() >= deadline);
    }
};

class SearchLimits {
  public:
    using Clock = std::chrono::steady_clock;

    // margin ends the search early to leave time to return the result.
    SearchLimits(const SearchOptions &, const SearchBudget &, Clock::duration margin = {});

    const SearchBudget &budget() const { return budget_; }

    bool timed() const { return budget_.deadline != Clock::time_point::max(); }

    bool interrupted(std::uint64_t nodes) const { return nodes >= node_limit_ || budget_.interrupted(); }

    // Records the elapsed time and why the search stopped, if it did.
    Result finish(Result) const;

  private:
    Clock::time_point began_;
    SearchBudget budget_;
    std::uint64_t node_limit_;
};

// Return only reachable, surviving moves, with resolved boards. Depth zero is the current pair.
using MoveGenerator = std::function<std::vector<Move>(const State &, Pair, std::size_t depth)>;

inline MoveGenerator spawn_moves(Movegen moves) {
    return [moves](const State &state, Pair pair, std::size_t) { return moves.generate(state, pair); };
}

struct VersusSearchContext {
    VersusContext evaluation;
    std::int64_t confirmed{};
    AttackCarry carry;
    int unconverted_points{};
    // Times are relative to evaluation.frame. Public queued garbage is already in evaluation.incoming.
    std::vector<IncomingAttack> future;
    std::optional<std::int64_t> confirm_frame;
    std::optional<VersusOpponent> opponent_after;
    int garbage_check_margin_frames{};

    VersusTimeline timeline() const {
        return {evaluation.frame, future, confirm_frame, garbage_check_margin_frames};
    }
};

struct VersusState {
    State position;
    VersusProgress versus;
    double value{};
    // Probability of surviving all garbage drops.
    double survival = 1;
};

class Searcher {
  public:
    explicit Searcher(RuleConfig rules = {}, SearchOptions options = {})
        : engine_(rules), options_(options), versus_board_(rules, versus_weights) {}

    const Engine &engine() const { return engine_; }

    const SearchOptions &options() const { return options_; }

    VersusOpponent assess_versus_opponent(const BoardData &, std::optional<Pair>,
                                          bool all_clear_bonus = false, std::uint64_t frame = 0) const;
    double versus_counter(const BoardData &, std::span<const Pair>) const;
    double evaluate_versus(const State &, const VersusContext & = {}) const;
    VersusState initial_versus(const State &, const VersusSearchContext &) const;
    std::optional<VersusState> advance_versus(const VersusState &, const Move &, Pair,
                                              const VersusSearchContext &, const SearchBudget & = {}) const;

  private:
    Engine engine_;
    SearchOptions options_;
    BoardEvaluator versus_board_;
    // Each Searcher serves one search thread.
    mutable TT<BoardData, BoardTerms, board_data_hash> versus_terms_{16384};
    double versus_value(const VersusState &, const VersusSearchContext &) const;
};

std::vector<std::vector<Pair>> make_patterned_queues(std::span<const Pair> known, std::size_t depth);
std::vector<std::vector<Pair>> make_random_queues(std::span<const Pair> known, std::size_t depth,
                                                  std::size_t count, std::uint64_t seed);
// Width for the next widening pass from the cost of the last one.
std::size_t next_beam_width(std::size_t width, std::size_t limit, double cost, double remaining);
Result search_solo_scenarios(const Searcher &, const State &, std::span<const Pair>, const MoveGenerator &,
                             const SoloContext &, std::size_t samples = default_scenario_samples,
                             const SearchBudget & = {});
Result search_versus_scenarios(const Searcher &, const State &, std::span<const Pair>, const MoveGenerator &,
                               const VersusSearchContext &, std::size_t samples = versus_scenario_samples,
                               const SearchBudget & = {});
} // namespace lemoni
