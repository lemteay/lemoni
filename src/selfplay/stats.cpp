#include "stats.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <numeric>

namespace lemoni::selfplay {
namespace {
std::uint64_t total(const std::array<std::uint64_t, 5> &n) {
    return std::accumulate(n.begin(), n.end(), std::uint64_t{});
}
} // namespace

void PentanomialStats::add_pair(int a, int b) {
    assert(a >= 0 && a <= 2 && b >= 0 && b <= 2);
    counts[a + b]++;

    for (int v : {a, b}) {
        if (v == 2) {
            wins++;
        } else if (v == 1) {
            draws++;
        } else {
            losses++;
        }
    }
}

std::uint64_t PentanomialStats::pairs() const {
    return total(counts);
}

double PentanomialStats::score() const {
    if (!pairs()) {
        return 0.5;
    }

    long double sum = 0;
    for (int i = 0; i < 5; i++) {
        sum += (i / 4.0L) * counts[i];
    }

    return double(sum / pairs());
}

std::string_view verdict_name(Verdict v) {
    switch (v) {
    case Verdict::Running:
        return "running";
    case Verdict::Pass:
        return "pass";
    case Verdict::Fail:
        return "fail";
    case Verdict::Inconclusive:
        return "inconclusive";
    case Verdict::Error:
        return "error";
    }
    return "error";
}

Expected<void> validate(const SprtConfig &c) {
    if (!std::isfinite(c.elo0) || !std::isfinite(c.elo1) || c.elo0 >= c.elo1 || !std::isfinite(c.alpha) ||
        c.alpha <= 0 || c.alpha >= 1 || !std::isfinite(c.beta) || c.beta <= 0 || c.beta >= 1 ||
        c.alpha + c.beta >= 1 || elo_to_score(c.elo0) <= 0 || elo_to_score(c.elo1) >= 1) {
        return std::unexpected("Invalid SPRT configuration");
    }
    return {};
}

double elo_to_score(double elo) {
    return 1.0 / (1.0 + std::pow(10.0, -elo / 400.0));
}

double score_to_elo(double s) {
    if (s == 0) {
        return -std::numeric_limits<double>::infinity();
    }
    if (s == 1) {
        return std::numeric_limits<double>::infinity();
    }

    return 400.0 / std::log(10.0) * (std::log(s) - std::log1p(-s));
}

SprtResult analyze(const PentanomialStats &s, const SprtConfig &c) {
    if (!validate(c)) {
        return SprtResult{.verdict = Verdict::Error};
    }

    SprtResult r;
    r.lower = std::log(c.beta / (1 - c.alpha));
    r.upper = std::log((1 - c.beta) / c.alpha);
    r.score = s.score();
    r.elo = score_to_elo(r.score);
    const double n = double(s.pairs());
    if (!n) {
        r.elo_interval = {score_to_elo(0), score_to_elo(1)};
        return r;
    }

    double variance = 0;
    for (int i = 0; i < 5; i++) {
        variance += (s.counts[i] + 0.5) * std::pow(i / 4.0 - r.score, 2);
    }
    variance /= n + 2.5;

    const double s0 = elo_to_score(c.elo0), s1 = elo_to_score(c.elo1);
    r.llr = n * (s1 - s0) * (2 * r.score - s0 - s1) / (2 * variance);
    if (r.llr >= r.upper) {
        r.verdict = Verdict::Pass;
    } else if (r.llr <= r.lower) {
        r.verdict = Verdict::Fail;
    }

    double z = 0;
    for (double step = 4; step > 1e-9; step /= 2) {
        if (std::erf((z + step) / std::sqrt(2.0)) < 0.9) {
            z += step;
        }
    }

    const double margin = z * std::sqrt(variance / n);
    r.score_interval = {std::max(0.0, r.score - margin), std::min(1.0, r.score + margin)};
    r.elo_interval = {score_to_elo(r.score_interval[0]), score_to_elo(r.score_interval[1])};

    return r;
}
} // namespace lemoni::selfplay
