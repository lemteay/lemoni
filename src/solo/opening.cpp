#include "opening.hpp"
#include <algorithm>
#include <fstream>
#include <sstream>

namespace lemoni {
namespace {
Expected<BoardData> normalized_board(const Opening &opening) {
    BoardData board{};
    std::array<Cell, 7> palette{};
    int count = 0;

    for (std::size_t i = 0; i < board.size(); i++) {
        const auto cell = opening.board[i];
        if (!colored(cell)) {
            board[i] = cell;
            continue;
        }

        auto &mapped = palette[unsigned(cell)];
        if (mapped == Cell::Empty) {
            if (count++; count > 4) {
                return std::unexpected("Opening uses more than four distinct colors");
            }
            mapped = Cell(count);
        }
        board[i] = mapped;
    }

    return board;
}
} // namespace

Expected<Opening> parse_opening(std::string_view text) {
    std::istringstream input{std::string(text)};
    std::string position, extra;
    if (!(input >> position) || input >> extra) {
        return std::unexpected("Expected one FEN board per line");
    }

    std::string expanded;
    int columns = 0, row_count = 1;
    for (const auto symbol : position) {
        if (symbol == '/') {
            if (columns != width) {
                return std::unexpected("Opening needs 1..14 rows of six cells");
            }
            if (row_count++; row_count > rows) {
                return std::unexpected("Opening needs 1..14 rows of six cells");
            }
            expanded += '\n';
            columns = 0;
        } else if (symbol >= '1' && symbol <= '6') {
            const int empty = symbol - '0';
            expanded.append(empty, '.');
            columns += empty;
        } else {
            LEMONI_TRY(cell, parse_cell(symbol));
            if (cell_char(cell) != symbol || cell == Cell::Empty) {
                return std::unexpected("Opening cells must use uppercase RGBYP or N");
            }
            expanded += symbol;
            columns++;
        }
        if (columns > width) {
            return std::unexpected("Opening rows must contain six cells");
        }
    }
    if (columns != width) {
        return std::unexpected("Opening rows must contain six cells");
    }

    LEMONI_TRY(board, parse_board(expanded));
    auto normalized = board;
    normalize_row14(normalized);
    GridBoard stable(board);
    if (normalized != board || stable.gravity().max_distance || stable.find_clear().colored_count) {
        return std::unexpected("Opening board must be settled with no pending clears");
    }

    return Opening{board};
}

std::string opening_text(const Opening &opening) {
    std::string text;
    int top = rows - 1;
    while (top > 0) {
        const auto begin = opening.board.begin() + index(0, top);
        if (std::any_of(begin, begin + width, [](Cell cell) { return cell != Cell::Empty; })) {
            break;
        }
        top--;
    }

    for (int y = top; y >= 0; y--) {
        if (y != top) {
            text += '/';
        }
        int empty = 0;
        for (int x = 0; x < width; x++) {
            const auto cell = opening.board[index(x, y)];
            if (cell == Cell::Empty) {
                empty++;
            } else {
                if (empty) {
                    text += char('0' + empty);
                    empty = 0;
                }
                text += cell_char(cell);
            }
        }
        if (empty) {
            text += char('0' + empty);
        }
    }

    return text;
}

Expected<std::vector<Opening>> load_opening_book(const std::filesystem::path &path) {
    std::ifstream input(path);
    if (!input) {
        return std::unexpected("Cannot open opening book: " + path.string());
    }

    std::vector<Opening> openings;
    std::string line;
    std::size_t number = 0;
    while (std::getline(input, line)) {
        number++;
        if (line.find_first_not_of(" \t\r") == std::string::npos) {
            continue;
        }

        auto opening = parse_opening(line);
        if (!opening) {
            return std::unexpected(path.string() + ":" + std::to_string(number) + ": " + opening.error());
        }
        if (auto board = normalized_board(*opening); !board) {
            return std::unexpected(path.string() + ":" + std::to_string(number) + ": " + board.error());
        }

        openings.push_back(std::move(*opening));
    }

    if (input.bad()) {
        return std::unexpected("Cannot read opening book: " + path.string());
    }
    if (openings.empty()) {
        return std::unexpected("Opening book is empty: " + path.string());
    }

    return openings;
}

Expected<MatchSnapshot> make_solo_opening(std::uint64_t seed, RuleConfig rules,
                                          std::span<const Opening> book) {
    rules.mode = MatchMode::Solo;
    if (book.empty()) {
        return make_initial_snapshot(seed, rules);
    }

    constexpr std::uint64_t opening_seed_salt = 97654321;
    SplitMix64 rng{seed ^ opening_seed_salt};
    const auto &opening = book[rng.bounded(book.size())];
    auto initial = make_initial_snapshot(seed, rules);
    LEMONI_TRY(board, normalized_board(opening));
    initial.boards[0] = board;

    return initial;
}

std::optional<Opening> collect_opening(const Match<GridBoard> &match) {
    if (match.outcome() != Outcome::Playing || match.player(0).phase != Phase::Control) {
        return std::nullopt;
    }

    const auto board = match.board(0).data();
    const auto count = std::ranges::count_if(board, colored);
    if (count <= 1 || count > 24 || match.board(0).find_clear().colored_count) {
        return std::nullopt;
    }

    return Opening{board};
}
} // namespace lemoni
