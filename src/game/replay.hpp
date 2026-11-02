#pragma once
#include "match.hpp"
#include <filesystem>
#include <iosfwd>

namespace lemoni {
struct Replay {
    MatchSnapshot initial;
    std::vector<std::array<InputFrame, 2>> inputs;
    bool operator==(const Replay &) const = default;
};

Expected<void> write_replay(std::ostream &out, const Replay &replay);
Expected<Replay> read_replay(std::istream &in);
Expected<void> save_replay(const std::filesystem::path &path, const Replay &replay);
Expected<Replay> load_replay(const std::filesystem::path &path);
} // namespace lemoni
