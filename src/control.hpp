#pragma once
#include "rules.hpp"

namespace lemoni {
enum class LandingCancel : std::uint8_t { None, Classic, Horizontal, Step };
enum class FallMotion : std::uint8_t { None, QuickReady, QuickTurn, Lift, ReleaseStart, ReleaseEnd };

// The complete movement state, without scores, future pairs or either RNG.
struct ControlState {
    ActivePair active;
    int bounce_remaining{};
    int rotation_remaining{};
    int grace_used{};
    int support_crossings{};
    FallMotion fall_motion{};
    int quick_remaining{};
    int horizontal_direction{};
    int repeat_remaining{};
    InputFrame previous;
    LandingCancel landing_cancel{};
    bool operator==(const ControlState &) const = default;
};

struct ControlTick {
    bool locked{};
    int drop_points{};
};

struct FallVisual {
    Cell color{};
    int x{}, from{}, to{}, delay{}, duration{};
    bool operator==(const FallVisual &) const = default;
};

struct PairLanding {
    std::array<FallVisual, 2> falls{};
    int count{}, frames{};
    bool valid{};
};

// Settle a locked pose, preserving row 14 and the axis/child animation order.
// On failure, the caller discards the board but can retain partial fall visuals.
template <class Board>
PairLanding settle_pair(Board &board, const ActivePair &active, const RuleConfig &rules) {
    PairLanding result;
    const int rotation = int(active.rotation);
    if (rotation < 0 || rotation > 3) {
        return result;
    }

    result.falls = {{{active.colors.axis, active.x, active.y},
                     {active.colors.child, active.x + dx[rotation], active.y + dy[rotation]}}};
    // The lower piece goes first.
    if (result.falls[0].x == result.falls[1].x && result.falls[0].from > result.falls[1].from) {
        std::swap(result.falls[0], result.falls[1]);
    }

    for (auto &fall : result.falls) {
        if (!in_bounds(fall.x, fall.from)) {
            return result;
        }

        fall.to = fall.from == rows - 1 ? rows - 1 : board.height(fall.x);
        if (fall.to > fall.from || !in_bounds(fall.x, fall.to) ||
            board.cell(fall.x, fall.to) != Cell::Empty) {
            return result;
        }

        board.set(fall.x, fall.to, fall.color);
        fall.duration = split_fall_frames(fall.from - fall.to, rules);
        fall.delay = 0;
        result.frames = std::max(result.frames, fall.delay + fall.duration);
        result.count++;
    }

    result.valid = true;
    return result;
}

inline int post_lock_frames(const ControlState &state, int split, const RuleConfig &rules) {
    const int wait = state.rotation_remaining;
    const int landing = split ? rules.timing.bounce_frames : std::max(0, state.bounce_remaining - wait);
    return wait + split + landing;
}

template <class Board> bool control_fits(const Board &board, int x, int y, Rotation rotation) {
    const int r = static_cast<int>(rotation);
    if (r < 0 || r > 3) {
        return false;
    }
    const int cx = x + dx[r], cy = y + dy[r];
    return y < gravity_rows && in_bounds(x, y) && in_bounds(cx, cy) && board.cell(x, y) == Cell::Empty &&
           board.cell(cx, cy) == Cell::Empty;
}

inline bool try_accept_rotation(ControlState &s, const RuleConfig &config, int x, int y, int rotation,
                                bool vertical) {
    auto &a = s.active;
    a.x = x;
    a.y = y;
    a.rotation = static_cast<Rotation>(rotation);
    s.fall_motion = vertical ? FallMotion::Lift : FallMotion::None;
    s.quick_remaining = 0;
    s.rotation_remaining = std::max(0, config.timing.rotation_frames - 1);
    return true;
}

template <class Board>
bool control_rotate(const Board &board, ControlState &s, const RuleConfig &config, int direction) {
    auto &a = s.active;
    const int old = static_cast<int>(a.rotation), target = (old + direction + 4) % 4;
    if (control_fits(board, a.x, a.y, static_cast<Rotation>(target))) {
        return try_accept_rotation(s, config, a.x, a.y, target, false);
    }
    if (a.y >= visible_rows && (target == 0 || target == 2)) {
        return false;
    }

    const int x = a.x - dx[target], y = a.y - dy[target];
    if (control_fits(board, x, y, static_cast<Rotation>(target))) {
        return try_accept_rotation(s, config, x, y, target, dy[target] != 0);
    }

    if ((target == 1 || target == 3) && (old == 0 || old == 2)) {
        const bool flip = s.quick_remaining > 0;
        if (!flip) {
            s.fall_motion = FallMotion::QuickReady;
            s.quick_remaining = config.timing.quick_turn_frames;
        }
        if (flip) {
            const int flipped = (old + 2) % 4, moved_y = a.y + dy[old];
            if (control_fits(board, a.x, moved_y, static_cast<Rotation>(flipped))) {
                const bool accepted = try_accept_rotation(s, config, a.x, moved_y, flipped, true);
                assert(config.timing.rotation_frames > 0);
                s.fall_motion = FallMotion::QuickTurn;
                a.offset = 0;
                return accepted;
            }
        }
    }

    return false;
}

template <class Board>
inline bool control_move_horizontal(const Board &board, ControlState &s, int horizontal, bool move) {
    if (move && control_fits(board, s.active.x + horizontal, s.active.y, s.active.rotation)) {
        s.active.x += horizontal;
        return true;
    }
    return false;
}

template <class Board> inline bool control_level_platform(const Board &board, int x, int platform_y) {
    return in_bounds(x, platform_y) && board.cell(x, platform_y) == Cell::Empty &&
           (platform_y == 0 || board.cell(x, platform_y - 1) != Cell::Empty);
}

template <class Board> inline bool control_supported_at(const Board &board, int x, int y) {
    return y == 0 || (in_bounds(x, y - 1) && board.cell(x, y - 1) != Cell::Empty);
}

template <class Board>
ControlTick control_frame(const Board &board, ControlState &s, const RuleConfig &config, InputFrame input) {
    auto &a = s.active;
    const auto &t = config.timing;
    const bool quick_turning = s.fall_motion == FallMotion::QuickTurn && s.rotation_remaining > 0;
    const bool was_supported = a.offset >= 0x8000 && !control_fits(board, a.x, a.y - 1, a.rotation);
    const auto before = a;

    if (s.rotation_remaining > 0) {
        s.rotation_remaining--;
    }
    if (s.bounce_remaining > 0) {
        s.bounce_remaining--;
    }
    if (s.quick_remaining > 0) {
        s.quick_remaining--;
    }

    const int horizontal = int(input.has(Right)) - int(input.has(Left));
    bool move = false;
    if (horizontal == 0) {
        s.horizontal_direction = s.repeat_remaining = 0;
    } else if (horizontal != s.horizontal_direction) {
        s.horizontal_direction = horizontal;
        s.repeat_remaining = t.repeat_delay;
        move = true;
    } else if (s.repeat_remaining--; s.repeat_remaining <= 0) {
        s.repeat_remaining = t.repeat_interval;
        move = true;
    }

    const auto pressed = std::uint8_t(input.buttons & ~s.previous.buttons);
    const bool cw = (pressed & Clockwise) != 0, ccw = (pressed & Counterclockwise) != 0;
    bool interrupted_lift = false;
    if (cw != ccw && !quick_turning) {
        const bool lifting = s.fall_motion == FallMotion::Lift && s.rotation_remaining > 0;
        interrupted_lift = control_rotate(board, s, config, cw ? 1 : -1) && lifting;
    }

    const auto rotated = a;
    // A downward-facing finish can touch through its child one cell before
    // the horizontal approach would touch. Waiting for the latter kicks up.
    const bool rotated_supported =
        cw != ccw && !was_supported && a.offset >= 0x8000 && !control_fits(board, a.x, a.y - 1, a.rotation);
    const bool moved_horizontal = control_move_horizontal(board, s, horizontal, move);
    // Interrupting an upward kick rolls back its lift after accepting the
    // turn and horizontal movement, even if that overlaps the old stack.
    if (interrupted_lift) {
        a.y--;
    }

    const bool soft = uses_soft_drop(config, input);
    bool blocked = !control_fits(board, a.x, a.y - 1, a.rotation);
    bool step_cancelled = false;
    const bool horizontal_contact =
        moved_horizontal && before.rotation == a.rotation && (int(a.rotation) & 1) &&
        ((!control_supported_at(board, before.x, before.y) && control_supported_at(board, a.x, a.y)) ||
         (!control_supported_at(board, before.x + dx[int(before.rotation)], before.y) &&
          control_supported_at(board, a.x + dx[int(a.rotation)], a.y)));
    const bool motion_cancel = (!was_supported || horizontal_contact) && blocked && a.offset >= 0x8000;

    if (soft) {
        const int turn = (int(a.rotation) - int(before.rotation) + 4) % 4;
        const int platform_y = before.y + std::min(0, dy[int(before.rotation)]);
        const bool staged = was_supported && moved_horizontal && turn == 0 && !(int(before.rotation) & 1) &&
                            s.rotation_remaining > 0 &&
                            (control_level_platform(board, before.x - 1, platform_y) ||
                             control_level_platform(board, before.x + 1, platform_y));
        bool rub = (was_supported || rotated_supported) && moved_horizontal && a.y == before.y &&
                   (turn == 1 || turn == 3 || staged);
        const auto &support_pose = was_supported ? before : rotated;
        const int support_y = support_pose.y + std::min(0, dy[int(support_pose.rotation)]);
        if (rub && (int(before.rotation) & 1)) {
            // Both halves must rub the same platform before a vertical
            // finish. Merely hanging one half over a ledge is insufficient.
            rub = control_supported_at(board, before.x, support_y) &&
                  control_supported_at(board, before.x + dx[int(before.rotation)], support_y);
        } else if (rub && !staged) {
            // Horizontal finishes need a level final pair and no bump in
            // the traversed third column. A split does not cancel its wait.
            const int child_x = a.x + dx[int(a.rotation)];
            const bool level =
                control_level_platform(board, a.x, a.y) && control_level_platform(board, child_x, a.y);
            const bool step = control_level_platform(board, a.x, a.y - 1) &&
                              control_level_platform(board, child_x, a.y - 1);
            rub = a.y == support_y && (level || step) && board.cell(before.x, a.y) == Cell::Empty;
        }
        if (rub && !blocked && control_fits(board, a.x, a.y - 1, a.rotation) &&
            !control_fits(board, a.x, a.y - 2, a.rotation)) {
            // Step cancel skips one cell of descent, including its
            // drop bonus. The remaining horizontal saving is two frames.
            a.y--;
            a.offset = 0xfff0;
            blocked = true;
            step_cancelled = true;
            s.landing_cancel = LandingCancel::Step;
            if (staged && s.bounce_remaining > 0) {
                s.bounce_remaining = std::min(s.bounce_remaining, std::max(0, t.bounce_frames - 3));
            }
        } else if (rub && blocked && s.landing_cancel != LandingCancel::Step) {
            s.landing_cancel = LandingCancel::Horizontal;
        } else if (motion_cancel && s.landing_cancel == LandingCancel::None) {
            s.landing_cancel = LandingCancel::Classic;
        }
    }

    if (!blocked) {
        s.landing_cancel = LandingCancel::None;
    }
    if (was_supported && !blocked) {
        s.fall_motion = FallMotion::ReleaseStart;
    }

    const bool lifting = s.fall_motion == FallMotion::Lift && s.rotation_remaining > 0;
    const bool releasing =
        s.fall_motion == FallMotion::ReleaseStart || s.fall_motion == FallMotion::ReleaseEnd;
    const bool quick_fall = s.fall_motion == FallMotion::QuickTurn;
    auto sum = std::int64_t(a.offset) + (lifting ? 0 : soft && !releasing ? t.soft_speed : t.normal_speed);
    if (s.fall_motion == FallMotion::QuickTurn) {
        // Resets the fall fraction and moves one cell over the quick-turn animation.
        const int shift = 0x10000 / std::max(1, t.rotation_frames);
        sum += a.rotation == Rotation::Up ? shift : -shift;
        if (!quick_turning && a.rotation == Rotation::Down) {
            sum += 0x10000;
        }
        if (!s.rotation_remaining) {
            s.fall_motion = FallMotion::None;
        }
    }
    if (s.fall_motion == FallMotion::Lift && !s.rotation_remaining) {
        s.fall_motion = FallMotion::None;
    }
    if (releasing) {
        s.fall_motion = s.fall_motion == FallMotion::ReleaseStart ? FallMotion::ReleaseEnd : FallMotion::None;
    }

    ControlTick result;
    if (a.offset < 0x8000 && sum >= 0x8000 && blocked) {
        s.bounce_remaining = 0;
        s.support_crossings++;
        result.locked = s.support_crossings >= t.max_support_crossings;
    }
    if (!result.locked) {
        if (sum > 0xffff) {
            if (!blocked) {
                a.y--;
                a.offset = static_cast<std::int32_t>(sum - 0x10000);
                result.drop_points = soft && !releasing && !quick_fall ? 1 : 0;
            } else {
                const bool just_contacted = a.offset != 0xfff0;
                a.offset = 0xfff0;
                result.drop_points = config.soft_drop_landing_bonus && soft && just_contacted ? 1 : 0;
                if (just_contacted || step_cancelled) {
                    const int saved = s.landing_cancel == LandingCancel::None      ? 0
                                      : s.landing_cancel == LandingCancel::Classic ? 1
                                                                                   : 2;
                    if (!saved || !s.bounce_remaining) {
                        s.bounce_remaining = std::max(0, t.bounce_frames - saved);
                    }
                }
                if (soft) {
                    result.locked = true;
                } else {
                    if (!s.grace_used) {
                        s.grace_used = 1;
                    }
                    s.grace_used++;
                    result.locked = s.grace_used >= t.grace_frames;
                }
            }
        } else {
            a.offset = static_cast<std::int32_t>(sum);
        }
    }

    if (result.locked) {
        a.offset = 0xfff0;
        if (s.rotation_remaining > 0) {
            result.locked = false;
        }
    }
    if (result.locked && soft && config.soft_drop_landing_bonus) {
        result.drop_points++;
    }

    s.previous = input;
    return result;
}
} // namespace lemoni
