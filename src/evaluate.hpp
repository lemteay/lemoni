#pragma once
#include "board.hpp"
#include "movegen.hpp"
#include "tt.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace lemoni {
inline constexpr double LOSS_VALUE = -1e12;

struct VersusOpponent {
    bool busy{};
    int center{}, chains{}, colored{};
    double ready{}, reserve{}, developed{}, initial_value{};
    // Best attack the opponent can build and fire while our chain resolves.
    double counter{};
};

// The counter search finds a lower bound of what the opponent can build.
inline constexpr double counter_margin = 1.315;
// Frames after our first fire by which the opponent is assumed to have built its counter.
inline constexpr int counter_window_frames = 615;

struct VersusContext {
    std::uint64_t frame{};
    std::int64_t incoming{}, future_incoming{};
    int split_frames{};
    VersusTotals totals;
    VersusOpponent opponent;
};

struct ClearPenalties {
    double oversized{}, simultaneous{};
};

struct SoloContext {
    int budget_frames = 1800;
    int remaining_frames = 1800;
    bool urgent{};
};

inline double solo_slack(int budget_frames) {
    return std::clamp((budget_frames / 60.0 - 24.0) / 12.0, 0.0, 1.0);
}

struct SoloBoardKey {
    BoardData board;
    int remaining{};

    bool operator==(const SoloBoardKey &other) const {
        return remaining == other.remaining &&
               std::memcmp(board.data(), other.board.data(), board.size() * sizeof(Cell)) == 0;
    }
};

inline std::uint64_t solo_board_hash(const SoloBoardKey &key) {
    return hash_combine(board_data_hash(key.board), key.remaining);
}

struct BoardValue {
    double potential{}, shaping{};
};

struct BoardTerms;

// Board shape and chain potential weights, shared by solo and versus.
struct BoardWeights {
    double connections, roughness, high_risk, singletons;
    double flexibility, vertical, ignition_height, development, cost;
    double safety, edge, growth;
    ClearPenalties clear_penalties;
    double all_clear_bonus{};
    double extension{}, potential{};
};

struct SoloWeights {
    BoardWeights board;
    double time, split, banked_fraction, endgame_fraction;
};

SoloWeights solo_weights(int budget_frames);

// Versus shape and supply weights, tuned by selfplay SPSA.
extern const BoardWeights versus_weights;

class BoardEvaluator {
  public:
    BoardEvaluator(const RuleConfig &rules, const BoardWeights &weights)
        : weights_(weights), rules_(rules), reachability_(rules) {}

    BoardTerms terms(const BoardData &, int remaining, double endgame) const;

  private:
    BoardWeights weights_;
    RuleConfig rules_;
    mutable SpawnReachability reachability_;
};

class SoloEvaluator {
  public:
    SoloEvaluator(const RuleConfig &rules, const SoloContext &context, std::size_t entries = 4096)
        : SoloEvaluator(rules, context, solo_weights(context.budget_frames), entries) {}

    SoloEvaluator(const RuleConfig &, const SoloContext &, const SoloWeights &, std::size_t entries);
    double evaluate(const State &);

    const TTStats &stats() const { return cache_.stats(); }

  private:
    double time_weight_{};
    double split_weight_{};
    double potential_weight_{};
    SoloContext context_;
    double endgame_denom_{1.0};
    double banked_base_{};
    BoardEvaluator board_;
    TT<SoloBoardKey, BoardValue, solo_board_hash> cache_;
};

struct BoardFeatures {
    StableBoardFeatures shape;
    int edge_deficit{}, garbage{}, center{};
};

struct Potential {
    double value{}, waste{};
    int chains{}, cost{};
    std::int64_t score{};
    double growth{};
    // Column of the best trigger and the height of its top cell.
    int trigger_x = -1, trigger_top{};
};

// A board value with the potential and features it was computed from.
struct BoardTerms {
    BoardValue value;
    Potential potential;
    BoardFeatures features;
};

BoardFeatures board_features(const Board &board, const BoardData &data);

std::int64_t efficient_score(int chains);
double supply_probability(int capacity, int needed);

struct PotentialParams {
    int remaining = 1800;
    double safety{};
    double ignition_height_penalty{};
    double development_bonus = 0.2484;
    double cost_penalty = 0.3038;
    bool probe_growth{};
    double growth_extension{};
    ClearPenalties penalties{};
    double all_clear_bonus{};
    // Optional memo for high boards.
    SpawnReachability *reachability{};
};

// Input must be settled, with no visible group ready to clear.
Potential chain_potential(const Board &board, const RuleConfig &, const PotentialParams & = {});

inline Potential chain_potential(const BoardData &data, const RuleConfig &rules,
                                 const PotentialParams &params = {}) {
    return chain_potential(Board(data), rules, params);
}

double extension_supply_probability(int capacity, int needed, int partner_needed = 1);
} // namespace lemoni
