#include "types.hpp"
#include "hash.hpp"
#include <cassert>
#include <cctype>

#include <vector>

namespace lemoni {
constexpr std::string_view CHARS = ".RGBYPN";

char cell_char(Cell c) {
    assert(static_cast<unsigned>(c) < CHARS.size());
    return CHARS[static_cast<unsigned>(c)];
}

Expected<Cell> parse_cell(char c) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (c == '.' || c == '_') {
        return Cell::Empty;
    }

    if (const auto pos = CHARS.find(c); pos == std::string_view::npos) {
        return std::unexpected("Invalid board symbol");
    } else {
        return static_cast<Cell>(pos);
    }
}

namespace {
Expected<void> flush_line(std::vector<std::string> &lines, std::string &line) {
    if (line.empty()) {
        return {};
    }
    if (line.size() != width) {
        return std::unexpected("Board rows must contain six cells");
    }

    lines.push_back(line);
    line.clear();
    return {};
}
} // namespace

Expected<BoardData> parse_board(std::string_view text) {
    std::vector<std::string> lines;
    std::string line;
    for (char c : text) {
        if (c == '\n') {
            if (auto result = flush_line(lines, line); !result) {
                return std::unexpected(result.error());
            }
        } else if (!std::isspace(static_cast<unsigned char>(c))) {
            line.push_back(c);
        }
    }
    if (auto result = flush_line(lines, line); !result) {
        return std::unexpected(result.error());
    }

    if (lines.empty() || lines.size() > rows) {
        return std::unexpected("Board needs 1..14 rows");
    }

    BoardData out{};
    for (std::size_t i = 0; i < lines.size(); i++) {
        for (int x = 0; x < width; x++) {
            auto cell = parse_cell(lines[i][x]);
            if (!cell) {
                return std::unexpected(cell.error());
            }
            out[index(x, static_cast<int>(lines.size() - i - 1))] = *cell;
        }
    }

    return out;
}

std::string board_text(const BoardData &data) {
    std::string out;
    out.reserve(cell_count + rows);

    for (int y = rows - 1; y >= 0; y--) {
        for (int x = 0; x < width; x++) {
            out.push_back(cell_char(data[index(x, y)]));
        }
        out.push_back('\n');
    }

    return out;
}

std::uint64_t board_hash(const BoardData &data) {
    Fnv1a hash;
    for (auto c : data) {
        hash.add(static_cast<std::uint8_t>(c));
    }
    return hash.value;
}

std::uint64_t board_data_hash(const BoardData &board) {
    return hash_bytes(std::as_bytes(std::span(board)));
}

std::uint64_t SplitMix64::next() {
    state += increment;
    return hash_finalize(state);
}

std::uint64_t SplitMix64::bounded(std::uint64_t bound) {
    assert(bound > 0);

    const auto threshold = -bound % bound;
    for (;;) {
        const auto value = next();
        if (value >= threshold) {
            return value % bound;
        }
    }
}

Pair generated_pair(std::uint64_t seed, std::uint64_t piece) {
    constexpr std::uint64_t piece_seed_stride = 0xd1342543de82ef95ull;
    SplitMix64 rng{seed + piece * piece_seed_stride};
    return {static_cast<Cell>(1 + rng.bounded(4)), static_cast<Cell>(1 + rng.bounded(4))};
}
} // namespace lemoni
