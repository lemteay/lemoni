#include "runner.hpp"
#include "movegen.hpp"
#include "replay.hpp"
#include "search.hpp"
#include "search_timing.hpp"
#include <algorithm>
#include <array>
#include <ostream>

namespace lemoni {
namespace {
bool same(Placement a, Placement b) {
    return a.x == b.x && a.rotation == b.rotation;
}
} // namespace

RunSummary run_solo(Match<GridBoard> &match, const RunOptions &options, std::ostream &log, Replay *replay) {
    RunSummary summary;
    const Searcher ai(match.config(), {.beam_width = options.beam_width,
                                       .max_depth = options.depth,
                                       .search_frames = options.search_max,
                                       .scenario_start_width = 3,
                                       .scenario_prefix_width = 93,
                                       .max_rollout_samples = options.max_rollout_samples});
    const auto origin = match.frame();
    Replay local;
    auto &recording = replay ? *replay : local;
    recording = {match.snapshot(), {}};
    const auto step = [&](std::array<InputFrame, 2> inputs) {
        recording.inputs.push_back(inputs);
        match.step(inputs);
    };
    const auto deadline = origin + options.frames;
    std::int64_t split_frames = 0;

    while (match.frame() < deadline && match.outcome() == Outcome::Playing) {
        if (match.player(0).phase != Phase::Control) {
            step({});
            continue;
        }

        const auto start = match.frame();
        const auto piece = match.player(0).piece_index;
        const auto control = match.player(0).control;
        const State state{.board = match.board(0).data(), .split_frames = split_frames};
        const SoloContext context{.budget_frames = options.frames, .remaining_frames = int(deadline - start)};
        const Movegen generate{.rules = match.config(), .initial = control};
        std::vector<Pair> pairs{control.active.colors};
        for (std::size_t i = 1; i < std::min(options.depth, options.next_count + 1); i++) {
            pairs.push_back(match.pair_at(0, piece + i));
        }

        const SearchBudget budget{.deadline = engine_search_timing(state, generate, start, options.search_min,
                                                                   options.search_max,
                                                                   std::chrono::steady_clock::now())
                                                  .deadline};

        // Keep the root's movement costs aligned with its executable route.
        const MoveGenerator search_moves = [&](const State &position, Pair pair, std::size_t depth) {
            return depth ? generate.generate(position, pair)
                         : generate.generate_accurate(position, pair, depth);
        };
        const auto result =
            search_solo_scenarios(ai, state, pairs, search_moves, context, options.rollout_samples, budget);
        const auto search_ms = result.elapsed_ms;
        summary.nodes += result.nodes;
        summary.search_ms += search_ms;
        summary.search_times_ms.push_back(search_ms);

        if (result.candidates.empty()) {
            summary.reason = result.budget_exhausted ? "search_budget" : "no_moves";
            break;
        }

        const auto target = result.candidates.front().placement;
        // Candidate states describe beam leaves; timing validation needs the selected root move.
        const auto roots = search_moves(state, pairs[0], 0);
        const auto predicted = std::find_if(roots.begin(), roots.end(),
                                            [&](const Move &move) { return same(move.placement, target); });
        const auto inputs = *generate.route(state, pairs[0], target);

        std::size_t input_index = 0;
        std::int64_t ignition = -1, score = 0;
        int chains = 0;
        // A pair drawn before the deadline may finish its entire turn afterwards.
        while (match.outcome() == Outcome::Playing &&
               !(match.player(0).piece_index != piece && match.player(0).phase == Phase::Control)) {
            const auto &before = match.player(0);
            InputFrame input;
            if (before.phase == Phase::Control) {
                if (input_index == inputs.size()) {
                    summary.reason = "script_exhausted";
                    break;
                }
                input = inputs[input_index];
                input_index++;
            }
            step({input, {}});
            const auto &after = match.player(0);
            if (ignition < 0 && (after.phase == Phase::ClearStart || after.phase == Phase::Clear ||
                                 after.phase == Phase::Prepare)) {
                ignition = std::int64_t(match.frame() - start);
            }
            if (after.chain > chains) {
                chains = after.chain;
                score += chain_score(chains, after.clear.colored_count, after.clear.color_count,
                                     after.clear.group_bonus);
            }
            if (match.frame() - start > 10000) {
                summary.reason = "turn_timeout";
                break;
            }
        }

        const auto elapsed = std::int64_t(match.frame() - start);
        const bool finished = match.outcome() == Outcome::Playing &&
                              match.player(0).piece_index == piece + 1 &&
                              match.player(0).phase == Phase::Control;
        const bool board_matches = finished && match.board(0).data() == predicted->board;
        const bool score_matches = finished && score == predicted->score;
        const bool timing_matches =
            finished && elapsed == predicted->frames && ignition == predicted->ignition_frames;
        summary.turns++;

        if (finished) {
            split_frames += predicted->split_frames;
            summary.chain_score += score;
            summary.peak_score = std::max(summary.peak_score, score);
        }

        if (options.details) {
            constexpr std::array rotations{"up", "right", "down", "left"};
            std::println(log, "  Turn {}: column {} rotation {}  |  {} chains, {} points  |  {:.2f}s",
                         piece + 1, target.x + 1, rotations[int(target.rotation)], chains, score,
                         (match.frame() - origin) / 60.0);
            std::println(log, "    Search: {:.2f}ms, {} nodes, depth {}+{}, {} scenarios  |  Route: {}",
                         search_ms, result.nodes, result.completed_depth, result.rollout_depth,
                         result.rollout_samples,
                         board_matches && score_matches && timing_matches ? "ok" : "mismatch");
        }

        if (!finished) {
            if (match.outcome() != Outcome::Playing) {
                summary.reason = "game_over";
            }
            break;
        }

        if (!board_matches || !score_matches) {
            summary.reason = "prediction_mismatch";
            break;
        }

        if (!timing_matches) {
            summary.reason = "route_timing_mismatch";
            break;
        }
    }

    if (match.outcome() != Outcome::Playing) {
        summary.reason = "game_over";
    }

    summary.frames = match.frame() - origin;
    if (summary.reason == "deadline" && summary.peak_score == 0) {
        summary.timeout = true;
    }

    Match<GridBoard> verified(recording.initial);
    for (const auto &inputs : recording.inputs) {
        verified.step(inputs);
    }
    summary.replay_verified = verified.snapshot() == match.snapshot();
    if (!summary.replay_verified) {
        summary.reason = "replay_mismatch";
    }

    if (options.details || options.summaries) {
        const auto score = summary.reason == "deadline" ? summary.peak_score : 0;
        std::println(log, "Seed {}: {}  |  Score: {}  Turns: {}  Elapsed: {:.2f}s  Timeout: {}  Replay: {}",
                     match.snapshot().seed, summary.reason, score, summary.turns, summary.frames / 60.0,
                     summary.timeout ? "yes" : "no", summary.replay_verified ? "ok" : "mismatch");
    }
    return summary;
}
} // namespace lemoni
