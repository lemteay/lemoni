#pragma once
#include "misc.hpp"
#include <array>
#include <cstdint>
#include <string_view>

namespace lemoni::selfplay {
struct PentanomialStats {
    std::array<std::uint64_t, 5> counts{};
    std::uint64_t wins{}, draws{}, losses{};
    void add_pair(int first_half_points, int second_half_points);
    std::uint64_t pairs() const;
    double score() const;
};

struct SprtConfig {
    double elo0 = 0, elo1 = 5, alpha = 0.05, beta = 0.10;
    bool operator==(const SprtConfig &) const = default;
};
enum class Verdict { Running, Pass, Fail, Inconclusive, Error };
std::string_view verdict_name(Verdict);

struct SprtResult {
    Verdict verdict = Verdict::Running;
    double llr{}, lower{}, upper{}, score = 0.5, elo{};
    std::array<double, 2> score_interval{0, 1};
    std::array<double, 2> elo_interval{};
};

Expected<void> validate(const SprtConfig &);
double elo_to_score(double);
double score_to_elo(double);
// Normal approximation of the pentanomial pair scores.
SprtResult analyze(const PentanomialStats &, const SprtConfig & = {});
} // namespace lemoni::selfplay
