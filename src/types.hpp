#pragma once

#include "misc.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace lemoni {
inline constexpr int width = 6;
inline constexpr int visible_rows = 12;
inline constexpr int gravity_rows = 13;
inline constexpr int rows = 14;
inline constexpr int cell_count = width * rows;
inline constexpr int max_groups = width * visible_rows / 4;
inline constexpr int max_chains = width * gravity_rows / 4;

enum class Cell : std::uint8_t {
    Empty = 0,
    Red = 1,
    Green = 2,
    Blue = 3,
    Yellow = 4,
    Purple = 5,
    Garbage = 6,
};

constexpr bool colored(Cell c) {
    return c >= Cell::Red && c <= Cell::Purple;
}

constexpr bool in_bounds(int x, int y) {
    return x >= 0 && x < width && y >= 0 && y < rows;
}

constexpr int index(int x, int y) {
    return y * width + x;
}

char cell_char(Cell c);
Expected<Cell> parse_cell(char c);
using BoardData = std::array<Cell, cell_count>;

// Row 14 is a collision blocker only. Garbage encodes occupied, never a clearable cell there.
inline void normalize_row14(BoardData &data) {
    for (int x = 0; x < width; x++) {
        auto &c = data[index(x, rows - 1)];
        if (c != Cell::Empty) {
            c = Cell::Garbage;
        }
    }
}

Expected<BoardData> parse_board(std::string_view text);
std::string board_text(const BoardData &data);
std::uint64_t board_hash(const BoardData &data);
std::uint64_t board_data_hash(const BoardData &board);

// Six board columns plus two zero padding lanes. Bit y is public row y.
struct alignas(16) Mask {
    std::array<std::uint16_t, 8> col{};

    void set(int x, int y) { col[x] |= std::uint16_t(1u << y); }

    bool contains(int x, int y) const { return (col[x] & (1u << y)) != 0; }

    int count() const {
        std::uint64_t first;
        std::uint32_t last;
        std::memcpy(&first, col.data(), sizeof(first));
        std::memcpy(&last, col.data() + 4, sizeof(last));

        return std::popcount(first) + std::popcount(last);
    }

    bool empty() const {
        std::uint64_t first;
        std::uint32_t last;
        std::memcpy(&first, col.data(), sizeof(first));
        std::memcpy(&last, col.data() + 4, sizeof(last));

        return first == 0 && last == 0;
    }

    bool operator==(const Mask &) const = default;
};

struct Pair {
    Cell axis = Cell::Red;
    Cell child = Cell::Blue;
    bool operator==(const Pair &) const = default;
};
enum class Rotation : std::uint8_t { Up, Right, Down, Left };
inline constexpr std::array<int, 4> dx{0, 1, 0, -1};
inline constexpr std::array<int, 4> dy{1, 0, -1, 0};

struct Placement {
    int x = 2;
    Rotation rotation = Rotation::Up;
    bool operator==(const Placement &) const = default;
};

inline constexpr Placement spawn_placement{2, Rotation::Up};

// Observed geometry shared by feedback input and the movement simulator.
struct ActivePair {
    Pair colors;
    int x = 2;
    int y = 11;
    Rotation rotation = Rotation::Up;
    std::int32_t offset{};
    bool operator==(const ActivePair &) const = default;
};

struct Group {
    Cell color{};
    int size{};
    int first{};
    bool operator==(const Group &) const = default;
};

struct ClearInfo {
    Mask colored_cells;
    Mask garbage_cells;
    std::array<Group, max_groups> groups{};
    int group_count{};
    int colored_count{};
    int color_count{};
    int group_bonus{};
    bool operator==(const ClearInfo &) const = default;
};

struct DropInfo {
    // Destination row for each pre-drop occupied cell, -1 for empty cells.
    std::array<std::int8_t, cell_count> destination{};
    int max_distance{};
    int colored_distance{}; // Garbage may fall farther.

    DropInfo() { destination.fill(-1); }

    bool operator==(const DropInfo &) const = default;
};

struct ChainStep {
    ClearInfo clear;
    DropInfo drop;
    int score{};
    bool operator==(const ChainStep &) const = default;
};

struct ChainResult {
    int chains{};
    std::int64_t score{};
    int colored_removed{};
    int garbage_removed{};
    bool all_clear{};
    // Score with each clearing group reduced to four cells, preserving simultaneous clears.
    std::int64_t four_cell_score{};
    bool operator==(const ChainResult &) const = default;
};

struct ChainTrace {
    std::array<ChainStep, max_chains> steps{};
    std::array<BoardData, max_chains> boards{};
    int size{};
    bool operator==(const ChainTrace &) const = default;
};

enum Key : std::uint8_t { Left = 1, Right = 2, Down = 4, Counterclockwise = 8, Clockwise = 16 };

struct InputFrame {
    std::uint8_t buttons{};

    bool has(Key k) const { return (buttons & k) != 0; }

    bool operator==(const InputFrame &) const = default;
};

struct SplitMix64 {
    static constexpr std::uint64_t increment = 0x9e3779b97f4a7c15ull;

    std::uint64_t state{};
    std::uint64_t next();
    std::uint64_t bounded(std::uint64_t bound);
    bool operator==(const SplitMix64 &) const = default;
};

// Random-access pairs: the result depends only on seed and index.
Pair generated_pair(std::uint64_t seed, std::uint64_t piece);
} // namespace lemoni
