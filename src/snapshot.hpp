#pragma once
#include "control.hpp"
#include <cassert>
#include <optional>
#include <vector>

namespace lemoni {
enum class Phase : std::uint8_t {
    Prepare,
    Control,
    LockWait,
    Split,
    SplitBounce,
    Clear,
    Gravity,
    GravityBounce,
    Garbage,
    GarbageBounce,
    Finished,
    ClearWait,
    ClearStart,
    Unknown
};
enum class Outcome : std::uint8_t { Playing, Player1, Player2, Draw, GameOver };

struct AttackPulse {
    std::uint64_t frame{};
    std::int64_t minimum{}, maximum{};
    int chain{}, score{};
    bool countered{}; // Remaining attack after the first offset; no further forwarding delay.
    bool operator==(const AttackPulse &) const = default;
};

struct PlayerSnapshot {
    BoardData visible{};
    std::optional<ActivePair> active;
    std::optional<ControlState> control;
    std::vector<Pair> next;
    Phase phase = Phase::Unknown;
    std::uint64_t piece_index{}; // A count of publicly observed pieces, not an RNG position.
    std::int64_t incoming{};
    std::int64_t confirmed{};
    int chain{};
    bool all_clear_bonus{};
    bool lost{};
    std::uint16_t upper_known{}; // Bits 0..5: row 13; bits 6..11: row 14, including known empty cells.
    std::optional<int> phase_remaining;
    std::optional<BoardData> pending_board;
    std::optional<std::uint64_t> resolution_frame; // Next stable clear check from native animation data.
    std::optional<AttackCarry> attack_carry;
    std::optional<int> unconverted_points; // Attack points awaiting conversion, including soft drop.
    std::optional<std::uint64_t> drawn_frame;
    bool attacks_known = true, bonus_known = true;
    std::vector<AttackPulse> outgoing;
    bool operator==(const PlayerSnapshot &) const = default;
};

inline constexpr std::uint16_t all_upper_known = (1u << (width * (rows - visible_rows))) - 1;

constexpr int opponent_of(int player) {
    return 1 - player;
}

struct GameSnapshot {
    RuleConfig rules;
    std::uint64_t frame{};
    Outcome outcome = Outcome::Playing;
    std::array<PlayerSnapshot, 2> players;
    std::uint64_t round_id{};

    const PlayerSnapshot &player(int p) const {
        assert(p >= 0 && p < 2);
        return players[p];
    }

    bool operator==(const GameSnapshot &) const = default;
};

class ColorPalette {
  public:
    ColorPalette() { reset(); }

    bool map(Cell &cell) {
        if (!colored(cell)) {
            return true;
        }

        auto &mapped = table_[int(cell)];
        if (mapped == Cell::Empty) {
            if (colors_ == 4) {
                return false;
            }

            colors_++;
            mapped = Cell(colors_);
        }

        cell = mapped;
        return true;
    }

    bool map(Pair &pair) { return map(pair.axis) && map(pair.child); }

    bool normalize(GameSnapshot &o) {
        if ((round_id_ && *round_id_ != o.round_id) || (frame_ && o.frame < *frame_)) {
            reset();
        }
        round_id_ = o.round_id;
        frame_ = o.frame;

        for (auto &p : o.players) {
            if (!map(p)) {
                reset();
                return false;
            }
        }
        return true;
    }

    const std::array<Cell, 7> &table() const { return table_; }

  private:
    void reset() {
        table_ = {};
        table_[int(Cell::Garbage)] = Cell::Garbage;
        colors_ = 0;
    }

    bool map(PlayerSnapshot &p) {
        for (auto &cell : p.visible) {
            if (!map(cell)) {
                return false;
            }
        }
        if (p.pending_board) {
            for (auto &cell : *p.pending_board) {
                if (!map(cell)) {
                    return false;
                }
            }
        }
        if (p.active && !map(p.active->colors)) {
            return false;
        }
        for (auto &pair : p.next) {
            if (!map(pair)) {
                return false;
            }
        }
        return true;
    }

    std::array<Cell, 7> table_{};
    int colors_{};
    std::optional<std::uint64_t> round_id_, frame_;
};

} // namespace lemoni
