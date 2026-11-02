#include "engine.hpp"
#include "board.hpp"
#include <limits>

namespace lemoni {
void Engine::exchange(VersusProgress &state, std::int64_t own, std::int64_t enemy, std::int64_t frame,
                      bool own_countered, bool enemy_countered) const {
    const auto mutual = std::min(own, enemy);
    own -= mutual;
    enemy -= mutual;
    state.totals.cancelled += mutual;

    std::int64_t own_offset = 0;
    for (auto *queued : {&state.pending, &state.confirmed}) {
        const auto used = std::min(own, *queued);
        own -= used;
        *queued -= used;
        state.totals.cancelled += used;
        own_offset += used;
    }

    const auto enemy_offset = std::min(enemy, state.totals.enemy_pending);
    state.totals.enemy_pending -= enemy_offset;
    enemy -= enemy_offset;

    const auto delay = rules_.timing.counter_delay_frames;
    if (delay && own && own_offset && !own_countered) {
        state.own_return = {frame + delay, own, true};
        own = 0;
    }
    if (delay && enemy && enemy_offset && !enemy_countered) {
        state.enemy_return = {frame + delay, enemy, true};
        enemy = 0;
    }

    state.totals.sent += own;
    state.totals.enemy_pending += own;
    (state.forecast_confirmed ? state.confirmed : state.pending) += enemy;
}

void Engine::confirm(VersusProgress &state, std::int64_t frame, const VersusTimeline &context) {
    if (!state.forecast_confirmed && context.confirm_frame && *context.confirm_frame <= frame) {
        state.confirmed += state.pending;
        state.pending = 0;
        state.forecast_confirmed = true;
    }
}

void Engine::exchange_at(VersusProgress &state, std::int64_t own, std::int64_t frame,
                         const VersusTimeline &context) const {
    std::int64_t enemy = 0;
    bool own_countered = false, enemy_countered = false;
    if (state.own_return.amount && state.own_return.frame == frame) {
        own += state.own_return.amount;
        own_countered = true;
        state.own_return = {};
    }
    if (state.enemy_return.amount && state.enemy_return.frame == frame) {
        enemy += state.enemy_return.amount;
        enemy_countered = true;
        state.enemy_return = {};
    }

    while (state.pulse < context.future.size() && context.future[state.pulse].frame == frame) {
        const auto &pulse = context.future[state.pulse];
        state.pulse++;
        enemy += pulse.amount;
        enemy_countered |= pulse.countered;
    }

    confirm(state, frame, context);
    exchange(state, own, enemy, frame, own_countered, enemy_countered);
}

void Engine::enemy_until(VersusProgress &state, std::int64_t frame, const VersusTimeline &context) const {
    for (;;) {
        auto next = state.pulse < context.future.size() ? context.future[state.pulse].frame
                                                        : std::numeric_limits<std::int64_t>::max();
        for (const auto &packet : {state.own_return, state.enemy_return}) {
            if (packet.amount) {
                next = std::min(next, packet.frame);
            }
        }
        if (next > frame) {
            break;
        }

        exchange_at(state, 0, next, context);
    }

    confirm(state, frame, context);
}

namespace {
template <class Board>
Move resolve_board_move(Board &board, const RuleConfig &rules, Placement placement, std::int64_t ignition,
                        int split_frames, int drop_points, ResolutionTiming timing) {
    const auto &t = rules.timing;
    ChainResult chain;
    std::int64_t animation = rules.timing.clear_check_frames;

    if (timing == ResolutionTiming::Exact) {
        ChainTrace trace;
        chain = resolve(board, &trace);
        for (int step = 0; step < trace.size; step++) {
            const auto &drop = trace.steps[step].drop;
            animation += t.clear_start_frames + t.vanish_frames + t.clear_wait_frames +
                         chain_fall_frames(rules, drop.max_distance, drop.colored_distance);
        }
    } else {
        ChainTiming falls;
        chain = resolve(board, nullptr, &falls);
        animation +=
            std::int64_t(chain.chains) * (t.clear_start_frames + t.vanish_frames + t.clear_wait_frames);
        for (int i = 0; i < falls.falling_chains; i++) {
            animation += chain_fall_frames(rules, falls.falls[i].distance, falls.falls[i].colored_distance);
        }
    }

    return Move{placement,    board.data(), ignition + animation + t.next_frames, chain.score, ignition,
                split_frames, drop_points};
}
} // namespace

Move Engine::resolve_move(const BoardData &landed, Placement placement, std::int64_t ignition,
                          int split_frames, int drop_points, ResolutionTiming timing) const {
    Board board(landed);
    return resolve_move(board, placement, ignition, split_frames, drop_points, timing);
}

Move Engine::resolve_move(GridBoard &board, Placement placement, std::int64_t ignition, int split_frames,
                          int drop_points, ResolutionTiming timing) const {
    return resolve_board_move(board, rules_, placement, ignition, split_frames, drop_points, timing);
}

Move Engine::resolve_move(BitBoard &board, Placement placement, std::int64_t ignition, int split_frames,
                          int drop_points, ResolutionTiming timing) const {
    return resolve_board_move(board, rules_, placement, ignition, split_frames, drop_points, timing);
}

State Engine::advance_position(const State &parent, const Move &move, std::int64_t deadline_frames) const {
    const auto ignition = parent.frames + move.ignition_frames;
    const auto frames = parent.frames + move.frames;
    const bool on_time = deadline_frames < 0 || parent.frames < deadline_frames;
    const bool terminal = deadline_frames >= 0 && frames >= deadline_frames;
    const auto score = on_time ? move.score : 0;
    const auto charged = terminal && on_time && move.score > 0 ? ignition : frames;

    return {move.board,
            frames,
            parent.score + score,
            std::max(parent.best_chain_score, score),
            parent.split_frames + move.split_frames,
            charged,
            terminal};
}

std::optional<VersusTurn> Engine::simulate_versus_turn(const State &parent, const VersusProgress &previous,
                                                       const Move &move, Pair pair,
                                                       const VersusTimeline &context) const {
    const auto &rules = rules_;
    std::optional<ChainTrace> trace;
    ChainResult chain;
    bool all_clear = false;

    if (move.score) {
        trace.emplace();
        Board landed(parent.board);
        if (!place(landed, pair, move.placement)) {
            return {};
        }
        chain = resolve(landed, &*trace);
        all_clear = chain.chains && landed.all_clear();
    }

    const int steps = trace ? trace->size : 0;
    VersusTurn next{parent, previous};
    auto &position = next.position;
    auto &progress = next.versus;

    position.board = move.board;
    position.frames += move.frames;
    position.score += move.score;
    position.best_chain_score = std::max(position.best_chain_score, move.score);
    position.split_frames += move.split_frames;

    progress.unconverted_points += move.drop_points;
    progress.totals.cleared += chain.colored_removed;
    progress.totals.garbage_cleared += chain.garbage_removed;
    progress.totals.fires += chain.chains > 0;
    progress.totals.largest_chains = std::max(progress.totals.largest_chains, chain.chains);

    auto frame = parent.frames + std::max<std::int64_t>(0, move.ignition_frames - 1) +
                 rules.timing.clear_start_frames + rules.timing.attack_delay_frames;
    for (int step = 0; step < steps; step++) {
        enemy_until(progress, frame - 1, context);
        auto points = std::int64_t(trace->steps[step].score);
        if (!step) {
            points += progress.totals.all_clear_bonus ? rules.all_clear_points : 0;
            progress.totals.all_clear_bonus = false;
            if (!progress.first_fire) {
                progress.first_fire = frame;
            }
        }

        const auto target = attack_target_points(rules, context.frame + frame);
        points +=
            progress.unconverted_points + progress.carry.numerator * target / progress.carry.denominator;
        progress.carry = {};

        const auto attack = points / target;
        progress.unconverted_points = int(points % target);
        exchange_at(progress, attack, frame, context);

        const auto &drop = trace->steps[step].drop;
        frame += rules.timing.vanish_frames + rules.timing.clear_wait_frames +
                 chain_fall_frames(rules, drop.max_distance, drop.colored_distance);
        if (step + 1 < steps) {
            frame += rules.timing.clear_start_frames;
        }
    }

    if (steps > 0) {
        progress.totals.offensive_frames =
            int(position.frames - std::min<std::int64_t>(*progress.first_fire, 60));
    }
    if (all_clear) {
        progress.totals.all_clear_bonus = true;
    }

    const auto ready =
        std::max(parent.frames + move.ignition_frames - 1, position.frames - rules.timing.next_frames - 1) +
        context.garbage_check_margin_frames;
    enemy_until(progress, ready, context);

    const int count = int(std::min(progress.confirmed, std::int64_t(rules.garbage_cap)));
    progress.confirmed -= count;
    progress.totals.received += count;
    next.garbage = count;

    return next;
}

VersusTurn Engine::finish_versus_turn(const VersusTurn &turn, unsigned tail_mask,
                                      const VersusTimeline &context) const {
    const int count = turn.garbage;
    auto outcome = turn;
    auto &cells = outcome.position.board;
    normalize_row14(cells);

    if (count > 0) {
        int duration = 0;
        for (int x = 0; x < width; x++) {
            const int amount = count / width + bool(tail_mask & (1u << x));
            if (!amount) {
                continue;
            }

            int y = 0;
            for (int row = gravity_rows - 1; row >= 0; row--) {
                if (cells[index(x, row)] != Cell::Empty) {
                    y = row + 1;
                    break;
                }
            }

            for (int i = 0; i < amount && y < gravity_rows; i++, y++) {
                cells[index(x, y)] = Cell::Garbage;
                duration = std::max(duration, garbage_fall_frames(y, x));
            }
        }

        outcome.position.frames += duration + garbage_landing_frames(count);
    }

    enemy_until(outcome.versus, outcome.position.frames - 1, context);
    outcome.position.terminal =
        cells[index(2, visible_rows - 1)] != Cell::Empty || cells[index(2, visible_rows)] != Cell::Empty;

    return outcome;
}
} // namespace lemoni
