#pragma once
#include "bot.hpp"

namespace lemoni::selfplay {
// Pieces both selfplay players share before their own sequences.
inline constexpr int default_shared_pieces = 6;

struct BotOptions {
    // Timed searches are not node-limited by default.
    std::uint64_t node_limit = std::numeric_limits<std::uint64_t>::max();
    std::size_t beam_width = 128;
    int solo_depth = 10;
    int versus_depth = 0; // Zero keeps the bot default.
    int thinking_frames = 2;
    int search_min = 2;
    int search_max = 8;
    bool operator==(const BotOptions &) const = default;
};

struct BotMetrics {
    std::uint64_t replans{}, divergences{}, nodes{};
    double elapsed_ms{};
    int completed_depth{};
    bool finished{};
    std::optional<Placement> target;
    double search_budget_ms = -1;
};

// Searches on the game clock, then replays an engine-generated input route.
class BotController {
  public:
    explicit BotController(int player, BotOptions = {});
    InputFrame tick(const GameSnapshot &);

    const BotMetrics &metrics() const { return metrics_; }

  private:
    void search(const GameSnapshot &);
    bool observe_control(const GameSnapshot &);
    void drop_plan();
    int player_;
    BotOptions options_;
    Bot bot_;
    std::optional<PlanRequest> planned_position_;
    ControlState control_;
    std::optional<GameSnapshot> previous_observation_;
    std::vector<InputFrame> route_;
    std::size_t route_index_{};
    std::optional<Placement> target_;
    InputFrame previous_;
    bool planned_{};
    std::optional<std::uint64_t> waiting_since_;
    BotMetrics metrics_;
};
} // namespace lemoni::selfplay
