#pragma once
#include "rules.hpp"
#include <cassert>

namespace lemoni {
class GridBoard {
  public:
    GridBoard() = default;

    explicit GridBoard(const BoardData &data) : cells_(data) { normalize_row14(cells_); }

    Cell cell(int x, int y) const { return in_bounds(x, y) ? cells_[index(x, y)] : Cell::Garbage; }

    void set(int x, int y, Cell c);

    BoardData data() const { return cells_; }

    int height(int x) const;

    std::array<int, width> heights() const {
        return {height(0), height(1), height(2), height(3), height(4), height(5)};
    }

    double height_average() const {
        const auto h = heights();
        int sum = 0;
        for (int x = 0; x < width; x++) {
            sum += h[x];
        }
        return double(sum) / width;
    }

    bool all_clear() const;
    ClearInfo find_clear() const;
    void erase(const ClearInfo &info);
    DropInfo gravity();

  private:
    BoardData cells_{};
};

int visible_empty_cells(const BoardData &);

struct StableBoardFeatures {
    int occupied{}, connections{}, singletons{}, roughness{}, high_risk{}, center_risk{}, vertical_triples{};
    bool clearable{};
};

struct ChainFall {
    int distance{}, colored_distance{};
    bool operator==(const ChainFall &) const = default;
};

// Indexed by chain step; steps without a fall keep zero distances.
struct ChainTiming {
    std::array<ChainFall, max_chains> falls{};
    std::array<int, max_chains> scores{};
};

struct Step1State {
    std::int64_t score{};
    unsigned colors{};
    int first_row{};
    std::int64_t four_cell_score{};
};

class BitBoard {
  public:
    using Step1State = lemoni::Step1State;
    BitBoard() = default;
    explicit BitBoard(const BoardData &data);

    Cell cell(int x, int y) const {
        if (!in_bounds(x, y)) {
            return Cell::Garbage;
        }
        for (int p = 0; p < 4; p++) {
            if (planes_[p].contains(x, y)) {
                return static_cast<Cell>(p + 1);
            }
        }
        return planes_[4].contains(x, y) ? Cell::Garbage : Cell::Empty;
    }

    void set(int x, int y, Cell c) {
        assert(in_bounds(x, y) && static_cast<unsigned>(c) <= 6);
        if (y == rows - 1 && c != Cell::Empty) {
            c = Cell::Garbage;
        }
        assert(c != Cell::Purple);

        const auto bit = std::uint16_t(1u << y);
        for (auto &plane : planes_) {
            plane.col[x] &= std::uint16_t(~bit);
        }

        if (c != Cell::Empty) {
            planes_[c == Cell::Garbage ? 4 : unsigned(c) - 1].col[x] |= bit;
        }
    }

    BoardData data() const;

    // For a proven empty landing cell, no other color planes need clearing.
    void add_empty(int x, int y, Cell c) {
        assert(in_bounds(x, y) && colored(c) && unsigned(c) <= 4);
        assert(cell(x, y) == Cell::Empty);
        planes_[y == rows - 1 ? 4 : unsigned(c) - 1].set(x, y);
    }

    int height(int x) const {
        assert(x >= 0 && x < width);

        unsigned occupied = 0;
        for (const auto &plane : planes_) {
            occupied |= plane.col[x];
        }

        return std::bit_width(occupied & 0x1fff);
    }

    std::array<int, width> heights() const;
    double height_average() const;
    std::array<std::uint16_t, width> occupied_cols() const;

    int colored_count() const {
        return planes_[0].count() + planes_[1].count() + planes_[2].count() + planes_[3].count();
    }

    bool all_clear() const;
    ClearInfo find_clear() const;
    void erase(const ClearInfo &info);
    DropInfo gravity();
    int needed(int x, int height, Cell color, int max_cost = 3, int *support = nullptr,
               Mask *reached_out = nullptr) const;
    // Columns where needed() can succeed at cost one, on a resolved board; bit x is column x.
    unsigned single_cell_columns(Cell color) const;
    ChainResult fire_probe(int x, int height, Cell color, int cost, int support, const Mask &reached,
                           BitBoard *after_out = nullptr, int initial_chains = 0,
                           std::int64_t initial_score = 0, std::int64_t initial_four_cell_score = 0) const;
    // Search probes need the compacted board, without per-cell animation data.
    void compact();
    Step1State step_once(unsigned initial_colors, int first_changed_row);
    // Exact mutating simulation without group ordering or animation records.
    // Restrict the first round only when the board was stable before adding cells;
    // first_changed_row is the lowest added row. Later rounds track actual changes.
    ChainResult resolve_chain(unsigned initial_colors = 0x0f, int first_changed_row = 0,
                              int initial_chains = 0, std::int64_t initial_score = 0,
                              std::int64_t initial_four_cell_score = 0);
    ChainResult resolve_chain(ChainTiming &timing);
    // Exact for a resolved board: every visible colored group has at most three cells.
    StableBoardFeatures stable_features() const;

  private:
    template <bool Timed>
    ChainResult resolve_chain_impl(unsigned initial_colors, int first_changed_row, ChainTiming *timing,
                                   int initial_chains = 0, std::int64_t initial_score = 0,
                                   std::int64_t initial_four_cell_score = 0);
    // Native colors must be normalized to 1..4 before entering the engine.
    std::array<Mask, 5> planes_{};
};

using Board = BitBoard;

template <class Board>
ChainResult resolve(Board &board, ChainTrace *trace = nullptr, ChainTiming *timing = nullptr) {
    if constexpr (requires { board.resolve_chain(); }) {
        if (!trace) {
            return timing ? board.resolve_chain(*timing) : board.resolve_chain();
        }
    }
    // Fall timing comes only from the bitboard simulation.
    assert(!timing);

    ChainResult result;
    if (trace) {
        *trace = {};
    }

    for (;;) {
        auto clear = board.find_clear();
        if (!clear.colored_count) {
            break;
        }

        result.chains++;
        const int score =
            chain_score(result.chains, clear.colored_count, clear.color_count, clear.group_bonus);
        board.erase(clear);
        const auto drop = board.gravity();

        result.score += score;
        result.four_cell_score += chain_score(result.chains, 4 * clear.group_count, clear.color_count, 0);
        result.colored_removed += clear.colored_count;
        result.garbage_removed += clear.garbage_cells.count();

        if (trace) {
            trace->steps[trace->size] = {clear, drop, score};
            trace->boards[trace->size] = board.data();
            trace->size++;
        }
    }

    result.all_clear = result.chains > 0 && board.all_clear();
    return result;
}

template <class Board> bool place(Board &board, Pair pair, Placement placement) {
    if (!colored(pair.axis) || !colored(pair.child) || placement.x < 0 || placement.x >= width ||
        static_cast<int>(placement.rotation) > 3) {
        return false;
    }

    const int r = static_cast<int>(placement.rotation);
    const int cx = placement.x + dx[r];
    if (cx < 0 || cx >= width) {
        return false;
    }

    int ay = board.height(placement.x), cy = board.height(cx);
    if (r == 0) {
        cy = ay + 1;
    }
    if (r == 2) {
        ay = cy + 1;
    }

    if (ay >= gravity_rows || (r != 0 && cy >= gravity_rows) || cy >= rows || cy < 0 ||
        board.cell(placement.x, ay) != Cell::Empty || board.cell(cx, cy) != Cell::Empty) {
        return false;
    }

    board.set(placement.x, ay, pair.axis);
    board.set(cx, cy, pair.child);
    return true;
}
} // namespace lemoni
