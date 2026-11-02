#pragma once
#include "match.hpp"
#include <filesystem>
#include <optional>
#include <span>

namespace lemoni {
struct Opening {
    BoardData board{};
    bool operator==(const Opening &) const = default;
};

Expected<Opening> parse_opening(std::string_view);
std::string opening_text(const Opening &);
Expected<std::vector<Opening>> load_opening_book(const std::filesystem::path &);
Expected<MatchSnapshot> make_solo_opening(std::uint64_t seed, RuleConfig, std::span<const Opening>);
std::optional<Opening> collect_opening(const Match<GridBoard> &);
} // namespace lemoni
