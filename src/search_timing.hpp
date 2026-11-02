#pragma once
#include "movegen.hpp"
#include <chrono>
#include <functional>
#include <stop_token>

namespace lemoni {
inline constexpr std::chrono::milliseconds minimum_search_time{34};
inline constexpr std::chrono::milliseconds route_validation_time{25};
inline constexpr int search_overhead_frames = 4;
inline constexpr std::chrono::milliseconds search_overhead_time{67};

struct SearchTiming {
    std::uint64_t frame{};
    int safe_drop_frames{}, reachable_placements{};
    std::uint32_t placement_mask{};
    std::chrono::milliseconds search_budget{minimum_search_time};
    double calculation_ms{};
    bool complete = true;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
};

// Whether a placement can still be reached, landing as it would now, after delay frames of soft drop.
using DelayedReach = std::function<bool(int delay, Placement)>;

// Thinking time from the longest soft drop (up to the last frame before the pair locks) that keeps
// every currently reachable placement reachable, bounded by the configured search budget.
SearchTiming search_timing(std::uint64_t frame, int last, const DelayedReach &, int search_min,
                           int search_max, std::chrono::steady_clock::time_point began, std::stop_token = {});
SearchTiming engine_search_timing(const State &, const Movegen &, std::uint64_t frame, int search_min,
                                  int search_max, std::chrono::steady_clock::time_point began);
} // namespace lemoni
