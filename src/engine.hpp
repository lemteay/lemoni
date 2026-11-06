#pragma once
#include "rules.hpp"
#include <optional>
#include <span>

namespace lemoni {
class GridBoard;
class BitBoard;

struct State {
    BoardData board{};
    std::int64_t frames{};
    std::int64_t score{};
    std::int64_t best_chain_score{};
    std::int64_t split_frames{};
    std::int64_t charged_frames = -1;
    bool terminal{};
    bool operator==(const State &) const = default;
};

struct Move {
    Placement placement;
    BoardData board{};
    // Complete-turn duration, through the next controllable pair.
    std::int64_t frames{};
    // Single-chain points, excluding drop points and all-clear attack bonuses.
    std::int64_t score{};
    // Time from turn start to ignition, or pair settling when no clear occurs.
    std::int64_t ignition_frames{};
    // Split-fall duration, already included in frames and ignition_frames.
    std::int64_t split_frames{};
    // Soft-drop points used only for versus attack conversion.
    int drop_points{};
};

struct IncomingAttack {
    std::int64_t frame{}, amount{};
    bool countered{};
};

// Running totals that the versus simulation updates and the evaluation reads.
struct VersusTotals {
    std::int64_t sent{}, cancelled{}, received{}, enemy_pending{};
    int cleared{}, garbage_cleared{}, fires{}, longest_fire_frames{}, offensive_frames{};
    bool all_clear_bonus{}, all_clear_found{};
    std::int64_t simultaneous_points{};
    std::int64_t reaction_frames{};
};

struct VersusProgress {
    std::int64_t pending{}, confirmed{};
    AttackCarry carry{};
    IncomingAttack own_return{}, enemy_return{};
    std::size_t pulse{};
    int unconverted_points{};
    std::optional<std::int64_t> first_fire{};
    bool forecast_confirmed{};
    VersusTotals totals{};
};

struct VersusTimeline {
    std::uint64_t frame{};
    // Attack and confirmation times are relative to frame.
    std::span<const IncomingAttack> future{};
    std::optional<std::int64_t> confirm_frame{};
    int garbage_check_margin_frames{};
};

struct VersusTurn {
    State position;
    VersusProgress versus;
    int garbage{};
    int chains{};
    int fire_frames{};
};

enum class ResolutionTiming { Exact, Compact };

class Engine {
  public:
    explicit Engine(RuleConfig rules = {}) : rules_(rules) {}

    const RuleConfig &rules() const { return rules_; }

    Move resolve_move(const BoardData &landed, Placement, std::int64_t ignition_frames, int split_frames,
                      int drop_points, ResolutionTiming = ResolutionTiming::Exact) const;
    Move resolve_move(GridBoard &landed, Placement, std::int64_t ignition_frames, int split_frames,
                      int drop_points, ResolutionTiming) const;
    Move resolve_move(BitBoard &landed, Placement, std::int64_t ignition_frames, int split_frames,
                      int drop_points, ResolutionTiming) const;
    // A non-negative deadline limits when a pair may be drawn, not when it may ignite.
    State advance_position(const State &, const Move &, std::int64_t deadline_frames = -1) const;
    std::optional<VersusTurn> simulate_versus_turn(const State &, const VersusProgress &, const Move &, Pair,
                                                   const VersusTimeline &) const;
    VersusTurn finish_versus_turn(const VersusTurn &, unsigned tail_mask, const VersusTimeline &) const;

  private:
    void exchange(VersusProgress &, std::int64_t own, std::int64_t enemy, std::int64_t frame,
                  bool own_countered, bool enemy_countered) const;
    void exchange_at(VersusProgress &, std::int64_t own, std::int64_t frame, const VersusTimeline &) const;
    static void confirm(VersusProgress &, std::int64_t frame, const VersusTimeline &);
    void enemy_until(VersusProgress &, std::int64_t frame, const VersusTimeline &) const;
    RuleConfig rules_;
};
} // namespace lemoni
