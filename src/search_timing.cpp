#include "search_timing.hpp"
#include "board.hpp"
#include <algorithm>

namespace lemoni {
SearchTiming search_timing(std::uint64_t frame, int last, const DelayedReach &reaches, int search_min,
                           int search_max, std::chrono::steady_clock::time_point began,
                           std::stop_token stop) {
    using Clock = std::chrono::steady_clock;
    const auto cap =
        began + std::chrono::ceil<Clock::duration>(std::chrono::duration<int, std::ratio<1, 60>>(search_max));
    const auto proof_deadline = std::min(cap, began + std::chrono::milliseconds(10));

    const auto validation_frames =
        std::chrono::ceil<std::chrono::duration<int, std::ratio<1, 60>>>(route_validation_time).count();
    last = std::min(last, search_max + validation_frames);

    SearchTiming timing;
    timing.frame = frame;
    // A placement reachable after a given delay remains reachable after shorter delays, so each
    // placement is checked at the lowest safe delay found so far and binary-searched below it on failure.
    int bound = last;

    for (int key = 0; key < width * 4; key++) {
        const int child_x = key / 4 + dx[key % 4];
        if (child_x < 0 || child_x >= width) {
            continue;
        }

        if (stop.stop_requested() || Clock::now() >= proof_deadline) {
            timing.complete = false;
            break;
        }

        const Placement target{key / 4, Rotation(key % 4)};
        if (!reaches(bound, target)) {
            if (!bound || !reaches(0, target)) {
                continue;
            }

            int lo = 0, hi = bound - 1;
            while (lo < hi) {
                const int mid = (lo + hi + 1) / 2;
                if (reaches(mid, target)) {
                    lo = mid;
                } else {
                    hi = mid - 1;
                }
            }
            bound = lo;
        }

        timing.placement_mask |= 1u << key;
        timing.reachable_placements++;
    }

    timing.safe_drop_frames = timing.complete && timing.placement_mask ? bound : 0;
    timing.calculation_ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();

    const auto physical =
        std::chrono::milliseconds(timing.safe_drop_frames * 1000 / 60) - route_validation_time;
    const auto minimum = std::chrono::ceil<std::chrono::milliseconds>(
        std::chrono::duration<int, std::ratio<1, 60>>(search_min));
    // The floor never enlarges an explicitly smaller cap.
    timing.deadline =
        std::min(cap, std::max(began + minimum, std::min(cap, began + physical) - search_overhead_time));
    timing.search_budget =
        std::max(std::chrono::milliseconds(0),
                 std::chrono::ceil<std::chrono::milliseconds>(timing.deadline - Clock::now()));

    return timing;
}

SearchTiming engine_search_timing(const State &state, const Movegen &moves, std::uint64_t frame,
                                  int search_min, int search_max,
                                  std::chrono::steady_clock::time_point began) {
    const auto pair = moves.initial.active.colors;
    std::uint32_t reachable = 0;
    for (const auto &move : moves.generate_accurate(state, pair, 0)) {
        reachable |= 1u << (move.placement.x * 4 + int(move.placement.rotation));
    }

    // The control state after each frame of soft drop, until the pair locks.
    std::vector<ControlState> delayed{moves.initial};
    const GridBoard board(state.board);
    while (int(delayed.size()) <= moves.max_frames) {
        auto next = delayed.back();
        if (control_frame(board, next, moves.rules, {Down}).locked) {
            break;
        }
        delayed.push_back(next);
    }

    const auto reaches = [&](int delay, Placement target) {
        if (!delay) {
            return bool(reachable >> (target.x * 4 + int(target.rotation)) & 1);
        }
        auto from = moves;
        from.initial = delayed[delay];
        return from.reaches(state, pair, target);
    };

    const int frames = search_max + search_overhead_frames;
    auto timing = search_timing(frame, int(delayed.size()) - 1, reaches, search_min, frames, began);
    const auto cap = began + std::chrono::ceil<std::chrono::steady_clock::duration>(
                                 std::chrono::duration<int, std::ratio<1, 60>>(search_max));
    timing.deadline = std::min(timing.deadline, cap);
    timing.search_budget = std::max(
        std::chrono::milliseconds(0),
        std::chrono::ceil<std::chrono::milliseconds>(timing.deadline - std::chrono::steady_clock::now()));
    return timing;
}
} // namespace lemoni
