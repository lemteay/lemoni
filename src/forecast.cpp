#include "forecast.hpp"
#include "board.hpp"
#include "rules.hpp"
#include <algorithm>
#include <format>

namespace lemoni {
namespace {
bool resolving(Phase phase) {
    return phase == Phase::LockWait || phase == Phase::Split || phase == Phase::SplitBounce ||
           phase == Phase::Clear || phase == Phase::ClearWait || phase == Phase::ClearStart ||
           phase == Phase::Gravity || phase == Phase::GravityBounce;
}

bool known_resolution(const PlayerSnapshot &p) {
    if (p.resolution_frame) {
        return p.pending_board.has_value();
    }
    if (p.phase == Phase::LockWait) {
        return p.active && p.control;
    }
    return p.phase != Phase::Unknown &&
           (!resolving(p.phase) ||
            (p.phase_remaining && *p.phase_remaining >= 0 &&
             ((p.phase != Phase::Split && p.phase != Phase::Gravity) || p.pending_board)));
}
} // namespace

bool searchable(const GameSnapshot &o, int player) {
    const auto &me = o.player(player);
    return o.outcome == Outcome::Playing && me.active && !me.lost && me.upper_known == all_upper_known &&
           colored(me.active->colors.axis) && colored(me.active->colors.child);
}

std::string snapshot_unknowns(const GameSnapshot &o) {
    if (o.outcome != Outcome::Playing) {
        return {};
    }

    std::string missing;
    const auto add = [&](int p, std::string_view field) {
        if (!missing.empty()) {
            missing += ", ";
        }
        missing += std::format("{}P {}", p + 1, field);
    };

    for (int i = 0; i < (o.rules.mode == MatchMode::Solo ? 1 : 2); i++) {
        const auto &p = o.players[i];
        if (p.upper_known != all_upper_known) {
            add(i, "upper board");
        }
        if (!known_resolution(p) || (p.resolution_frame && *p.resolution_frame < o.frame)) {
            add(i, "resolution phase/timer");
        }
        if (!p.attacks_known) {
            add(i, "garbage queue");
        }
        if (!p.bonus_known) {
            add(i, "all-clear bonus");
        }
        if (resolving(p.phase)) {
            if (!p.attack_carry) {
                add(i, "attack carry");
            }
            if (!p.unconverted_points) {
                add(i, "unconverted attack points");
            }
        }
    }

    return missing;
}

bool snapshot_complete(const GameSnapshot &o) {
    return snapshot_unknowns(o).empty();
}

std::optional<AttackThreat> snapshot_threat(const GameSnapshot &o, int player) {
    const auto &p = o.player(player);
    if (!resolving(p.phase) || !known_resolution(p) || p.upper_known != all_upper_known ||
        (p.resolution_frame && *p.resolution_frame < o.frame)) {
        return std::nullopt;
    }

    GridBoard board(p.visible);
    auto frame = o.frame + std::max(0, p.phase_remaining.value_or(0) - 1);
    const auto &r = o.rules;

    if (p.resolution_frame) {
        board = GridBoard(*p.pending_board);
        frame = *p.resolution_frame;
    } else {
        switch (p.phase) {
        case Phase::LockWait: {
            const auto landing = settle_pair(board, *p.active, r);
            if (!landing.valid) {
                return std::nullopt;
            }
            const auto &control = *p.control;
            const int rotation = control.rotation_remaining;
            const int bounce =
                landing.frames ? r.timing.bounce_frames : std::max(0, control.bounce_remaining - rotation);
            frame = o.frame + std::max(0, rotation - 1) + landing.frames + bounce;
            frame +=
                board.find_clear().colored_count ? r.timing.clear_start_frames : r.timing.clear_check_frames;
            break;
        }
        case Phase::Clear:
            board.erase(board.find_clear());
            frame += r.timing.clear_wait_frames;
            [[fallthrough]];
        case Phase::ClearWait: {
            const auto drop = board.gravity();
            frame += chain_fall_frames(r, drop.max_distance, drop.colored_distance);
            frame +=
                board.find_clear().colored_count ? r.timing.clear_start_frames : r.timing.clear_check_frames;
            break;
        }
        case Phase::Gravity: {
            const auto drop = board.gravity();
            frame += chain_fall_frames(r, drop.max_distance, drop.colored_distance) -
                     drop.max_distance * r.timing.chain_fall_per_cell;
            frame +=
                board.find_clear().colored_count ? r.timing.clear_start_frames : r.timing.clear_check_frames;
            break;
        }
        case Phase::Split:
            board = GridBoard(*p.pending_board);
            frame += r.timing.bounce_frames;
            [[fallthrough]];
        case Phase::SplitBounce:
        case Phase::GravityBounce:
            frame +=
                board.find_clear().colored_count ? r.timing.clear_start_frames : r.timing.clear_check_frames;
            break;
        default:
            break;
        }
    }

    AttackThreat result;
    auto &f = result.chain;
    f.chains = p.chain;
    f.initial_cells = int(std::ranges::count_if(p.visible, [](Cell c) { return c != Cell::Empty; }));

    auto low = p.attack_carry.value_or(AttackCarry{});
    auto high = p.attack_carry.value_or(AttackCarry{999999, 1000000});
    std::int64_t native_low = 0, native_high = 0;
    const auto convert = [&](AttackCarry &carry, std::int64_t &retained, std::int64_t points, int target) {
        retained += points + carry.numerator * target / carry.denominator;
        carry = {};
        const auto amount = retained / target;
        retained %= target;
        return amount;
    };

    bool bonus = p.all_clear_bonus;
    int unconverted_points = p.unconverted_points.value_or(0);
    result.future = p.outgoing;

    for (auto clear = board.find_clear(); clear.colored_count; clear = board.find_clear()) {
        f.chains++;
        const int chain = f.chains;
        const int score = chain_score(chain, clear.colored_count, clear.color_count, clear.group_bonus);
        const auto points = std::int64_t(score) + unconverted_points + (bonus ? r.all_clear_points : 0);
        // Native resolution frames already include the clear-check delay.
        const int delay = p.resolution_frame ? r.timing.clear_start_frames + r.timing.attack_delay_frames -
                                                   r.timing.clear_check_frames
                                             : r.timing.attack_delay_frames;
        const auto effect_frame = frame + std::max(0, delay);
        const auto target =
            p.resolution_frame ? target_points_at(r, frame) : attack_target_points(r, effect_frame);
        const int unknown_bonus = !p.bonus_known && !bonus && chain == 1 ? r.all_clear_points : 0;
        result.future.push_back({effect_frame, convert(low, native_low, points, target),
                                 convert(high, native_high, points + unknown_bonus, target), chain, score});
        f.score += score;
        board.erase(clear);
        const auto drop = board.gravity();
        const int fall = chain_fall_frames(r, drop.max_distance, drop.colored_distance);
        if (p.resolution_frame) {
            // Native clear waiting precedes gravity, including the final check.
            frame += r.timing.vanish_frames + r.timing.clear_wait_frames + r.timing.clear_start_frames + fall;
        } else {
            frame += chain_step_frames(fall, r, board.find_clear().colored_count > 0);
        }
        bonus = false;
        unconverted_points = 0;
    }

    if (!f.chains && result.future.empty()) {
        return std::nullopt;
    }

    f.confirms = frame;
    f.final = board.data();
    f.removed_cells =
        f.initial_cells - int(std::ranges::count_if(f.final, [](Cell c) { return c != Cell::Empty; }));
    for (const auto &pulse : result.future) {
        f.minimum += pulse.minimum;
        f.maximum += pulse.maximum;
    }
    f.pulses = result.future;

    return result;
}
} // namespace lemoni
