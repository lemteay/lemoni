#include "runner.hpp"
#include "hash.hpp"
#include "misc.hpp"
#include "observe.hpp"
#include "selfplay/controller.hpp"
#include <algorithm>
#include <format>
#include <sstream>

namespace lemoni::selfplay {
namespace {
std::filesystem::path replay_path(const std::filesystem::path &output_dir, std::uint64_t id, int leg,
                                  bool error) {
    return output_dir / (error ? "errors" : "replays") /
           ("pair-" + std::to_string(id) + "-leg-" + std::to_string(leg) + ".puyo");
}

Expected<GameResult> play(std::uint64_t id, std::uint64_t seed, int leg, const RunnerConfig &config,
                          std::array<BotClient *, 2> identities, std::stop_token stop) {
    const std::array<BotClient *, 2> clients{identities[leg], identities[1 ^ leg]};
    auto initial = make_initial_snapshot(seed, config.rules);
    initial.shared_pieces = default_shared_pieces;
    Match<Board> match(initial);
    Replay replay{initial, {}};
    GameResult result;
    Fnv1a input_hash;

    for (int p = 0; p < 2; p++) {
        clients[p]->start(p, config.bots[p ^ leg]);
    }

    while (match.outcome() == Outcome::Playing && match.frame() < std::uint64_t(config.frame_limit)) {
        if (stop.stop_requested()) {
            return std::unexpected("Evaluation cancelled");
        }

        const auto obs = lemoni::observe(match);
        std::array<InputFrame, 2> inputs{};
        for (int p = 0; p < 2; p++) {
            const auto reply = clients[p]->tick(obs);
            inputs[p] = reply.input;
            const int identity = p ^ leg;
            if (reply.decision) {
                result.searches[identity]++;
                result.nodes[identity] += reply.metrics.nodes;
                result.search_ms[identity] += reply.metrics.elapsed_ms;
            }
            result.divergences[identity] = reply.metrics.divergences;
        }

        replay.inputs.push_back(inputs);
        for (auto input : inputs) {
            input_hash.add(input.buttons);
        }

        match.step(inputs);
        for (int p = 0; p < 2; p++) {
            result.max_chain[p ^ leg] = std::max(result.max_chain[p ^ leg], match.player(p).chain);
        }
    }

    result.frames = match.frame();
    result.input_hash = input_hash.value;
    result.outcome = match.outcome();
    for (int p = 0; p < 2; p++) {
        result.scores[p ^ leg] = match.player(p).score;
        result.pieces[p ^ leg] = match.player(p).piece_index;
    }

    const bool unfinished = result.outcome == Outcome::Playing;
    if (unfinished || (config.replay_every && id % config.replay_every == 0)) {
        LEMONI_CHECK(save_replay(replay_path(config.output, id, leg, unfinished), replay));
    }

    return result;
}

int points(Outcome outcome, int leg) {
    if (outcome == Outcome::Draw) {
        return 1;
    }
    return (outcome == Outcome::Player1 ? 0 : 1) == leg ? 2 : 0;
}
} // namespace

PairResult run_pair(std::uint64_t id, std::uint64_t seed, const RunnerConfig &config,
                    std::array<BotClient *, 2> bots, std::stop_token stop) {
    PairResult result;
    result.id = id;
    result.seed = seed;

    for (int leg = 0; leg < 2; leg++) {
        auto game = play(id, seed, leg, config, bots, stop);
        if (!game) {
            result.error = game.error();
            return result;
        }

        result.games[leg] = std::move(*game);
        if (result.games[leg].outcome == Outcome::Playing) {
            result.unresolved = true;
            result.error = "Game exceeded frame limit";
            return result;
        }

        result.half_points[leg] = points(result.games[leg].outcome, leg);
    }

    return result;
}

// id seed half_points, then per game: outcome frames input_hash and both identities' scores, pieces,
// searches, nodes, divergences, search_ms and max_chain.
std::string pair_line(const PairResult &r) {
    auto line = std::format("{} {} {} {}", r.id, r.seed, r.half_points[0], r.half_points[1]);
    for (const auto &g : r.games) {
        line += std::format(" {} {} {}", int(g.outcome), g.frames, g.input_hash);
        const auto both = [&](const auto &values) { line += std::format(" {} {}", values[0], values[1]); };
        both(g.scores);
        both(g.pieces);
        both(g.searches);
        both(g.nodes);
        both(g.divergences);
        both(g.search_ms);
        both(g.max_chain);
    }

    return line;
}

Expected<PairResult> parse_pair_line(std::string_view line) {
    std::istringstream in{std::string(line)};
    PairResult r;
    in >> r.id >> r.seed >> r.half_points[0] >> r.half_points[1];
    for (auto &g : r.games) {
        int outcome{};
        in >> outcome >> g.frames >> g.input_hash;
        g.outcome = Outcome(outcome);
        const auto both = [&](auto &values) { in >> values[0] >> values[1]; };
        both(g.scores);
        both(g.pieces);
        both(g.searches);
        both(g.nodes);
        both(g.divergences);
        both(g.search_ms);
        both(g.max_chain);
    }

    if (in.fail()) {
        return std::unexpected("Invalid pair record: " + std::string(line));
    }
    in >> std::ws;
    if (!in.eof()) {
        return std::unexpected("Invalid pair record: " + std::string(line));
    }

    return r;
}
} // namespace lemoni::selfplay
