#include "../commands.hpp"
#include "cli.hpp"
#include "opening.hpp"
#include "replay.hpp"
#include "runner.hpp"
#include "search.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <limits>
#include <mutex>
#include <print>
#include <random>
#include <sstream>
#include <thread>
#include <unordered_set>

namespace {
using namespace lemoni;
namespace fs = std::filesystem;

struct Arguments {
    RunOptions options;
    RuleConfig rules;
    std::optional<std::uint64_t> seed;
    std::uint64_t games{}, workers{};
    fs::path case_path, cases_path, replay_path, replay_directory;
    fs::path opening_book_path, generate_openings_path;
    std::vector<Opening> openings;
};

struct GameResult {
    RunSummary summary;
    std::string log;
    std::uint64_t seed{};
    bool ready{};
    std::optional<Opening> opening;
};

Expected<Arguments> parse_arguments(int argc, char **argv) {
    Arguments a;
    a.rules = ppc_rules();
    auto &o = a.options;
    cli::Arguments args("lemoni solo",
                        "Run solo games with consecutive seeds. Search time does not advance engine frames.");
    args.option("--seed", &a.seed);
    args.option("--games", &a.games).min(1).default_value(1);
    args.option("--workers", &a.workers)
        .min(1)
        .default_value(1)
        .help("Concurrent games; results remain in seed order");
    args.option("--frames", &o.frames).min(1).max(3600).help("Game frame limit");
    args.option("--beam", &o.beam_width).min(1).max(4096);
    args.option("--depth", &o.depth).min(1).max(max_search_depth);
    args.option("--next", &o.next_count).min(0).max(max_search_depth - 1);
    args.option("--rollout-samples", &o.rollout_samples).min(1).max(64);
    args.option("--max-rollout-samples", &o.max_rollout_samples).min(1).max(64);
    args.option("--search-min", &o.search_min).min(1).max(9999).help("Minimum search budget in frames");
    args.option("--search-max", &o.search_max).min(1).max(9999).help("Maximum search budget in frames");
    args.option("--case", &a.case_path).help("Load one case; cannot combine with --cases or a book");
    args.option("--cases", &a.cases_path).help("Load DIR/seed-N.puyo; requires --seed");
    args.option("--replay", &a.replay_path).help("Save and verify one game's replay");
    args.option("--replay-dir", &a.replay_directory).help("Save and verify each game's replay");
    args.option("--opening-book", &a.opening_book_path);
    args.option("--generate-openings", &a.generate_openings_path);
    args.flag("--details", &o.details);
    args.flag("--summaries", &o.summaries);
    args.parse(argc, argv);

    args.require(o.search_min <= o.search_max, "search-min must <= search-max");

    const bool custom_frames = args.specified("--frames");
    args.require(a.opening_book_path.empty() || (a.case_path.empty() && a.cases_path.empty()),
                 "--opening-book cannot be combined with --case or --cases");
    args.require(a.generate_openings_path.empty() ||
                     (a.opening_book_path.empty() && a.case_path.empty() && a.cases_path.empty() &&
                      a.replay_path.empty() && a.replay_directory.empty() && !custom_frames),
                 "--generate-openings cannot use a book, cases, replays or --frames");
    args.require(a.cases_path.empty() || a.seed, "--cases requires --seed to select the first case");
    const bool single = !a.case_path.empty() || !a.replay_path.empty();
    args.require((!a.seed || a.games - 1 <= std::numeric_limits<std::uint64_t>::max() - *a.seed) &&
                     (a.case_path.empty() || a.cases_path.empty()) &&
                     (a.replay_path.empty() || a.replay_directory.empty()) && (a.games == 1 || !single),
                 "Invalid batch options: use consecutive seeds, --cases and --replay-dir for multiple games");

    if (!a.opening_book_path.empty()) {
        LEMONI_TRY(book, load_opening_book(a.opening_book_path));
        a.openings = std::move(book);
    }
    a.rules.mode = MatchMode::Solo;

    return a;
}

// The seed of a loaded case wins over the generated one.
Expected<GameResult> play(const Arguments &a, std::uint64_t seed) {
    LEMONI_TRY(initial, make_solo_opening(seed, a.rules, a.openings));
    const auto filename = [](std::uint64_t seed) { return "seed-" + std::to_string(seed) + ".puyo"; };
    const auto input = a.cases_path.empty() ? a.case_path : a.cases_path / filename(seed);
    if (!input.empty()) {
        LEMONI_TRY(loaded, load_replay(input));
        initial = std::move(loaded.initial);
    }

    Match<GridBoard> match(initial);
    const auto output =
        a.replay_directory.empty() ? a.replay_path : a.replay_directory / filename(initial.seed);
    Replay replay;
    std::ostringstream log;
    auto summary = run_solo(match, a.options, log, output.empty() ? nullptr : &replay);
    if (!output.empty()) {
        LEMONI_CHECK(save_replay(output, replay));
    }

    auto opening = a.generate_openings_path.empty() || summary.reason != "deadline" ? std::nullopt
                                                                                    : collect_opening(match);
    return GameResult{std::move(summary), std::move(log).str(), initial.seed, true, std::move(opening)};
}

template <class T> double quantile(const std::vector<T> &sorted, double fraction) {
    if (sorted.empty()) {
        return 0;
    }

    const double index = (sorted.size() - 1) * fraction;
    const auto lower = std::size_t(index);
    return std::lerp(double(sorted[lower]), double(sorted[std::min(lower + 1, sorted.size() - 1)]),
                     index - lower);
}

bool finished(const RunSummary &s) {
    return s.reason == "deadline" || s.reason == "game_over" || s.reason == "no_moves";
}

struct Statistics {
    std::vector<std::int64_t> scores;
    std::vector<double> search_times;
    std::uint64_t nodes{}, timeouts{}, failures{};
    double search_ms{};

    void add(const RunSummary &s) {
        const auto score = s.reason == "deadline" ? s.peak_score : 0;
        scores.push_back(score);
        failures += score == 0;
        timeouts += s.timeout;
        nodes += s.nodes;
        search_ms += s.search_ms;
        search_times.insert(search_times.end(), s.search_times_ms.begin(), s.search_times_ms.end());
    }

    void print(const Arguments &a, std::uint64_t seed) {
        std::ranges::sort(scores);
        std::ranges::sort(search_times);

        double total = 0;
        for (const auto score : scores) {
            total += score;
        }
        const double mean = total / scores.size();

        double squared_deviations = 0;
        for (const auto score : scores) {
            squared_deviations += (score - mean) * (score - mean);
        }
        const double stddev = std::sqrt(squared_deviations / scores.size());
        const double nodes_per_second = search_ms > 0 ? nodes * 1000. / search_ms : 0;
        const double mean_search_ms = search_times.empty() ? 0 : search_ms / search_times.size();
        const auto &o = a.options;

        std::println("Seed: {}", seed);
        std::println("Games: {}  Workers: {}  Colors: {}  Limit: {:.2f}s", a.games,
                     std::min(a.workers, a.games), 4, o.frames / 60.0);
        std::println("Scores: [P25, P50, P75] = [{:.1f}, {:.1f}, {:.1f}]  |  Max={}  |  Mean={:.1f}  |  "
                     "Stddev={:.1f}",
                     quantile(scores, .25), quantile(scores, .5), quantile(scores, .75), scores.back(), mean,
                     stddev);
        std::println("Failures: {}/{}  Timeouts: {}/{}", failures, a.games, timeouts, a.games);
        std::println("Search: {:.0f} nodes/s", nodes_per_second);
        std::println("Search time (ms): mean {:.2f}  |  [P50, P90, P99] = [{:.2f}, {:.2f}, {:.2f}]",
                     mean_search_ms, quantile(search_times, .5), quantile(search_times, .9),
                     quantile(search_times, .99));
    }
};

int generate_openings(const Arguments &a, std::uint64_t seed) {
    std::unordered_set<std::string> unique;
    bool needs_newline = false;
    if (fs::exists(a.generate_openings_path)) {
        std::ifstream input(a.generate_openings_path);
        if (!input) {
            std::println(stderr, "Cannot read opening book: {}", a.generate_openings_path.string());
            return 2;
        }

        std::string line;
        std::size_t number = 0;
        while (std::getline(input, line)) {
            number++;
            needs_newline = input.eof();
            if (line.find_first_not_of(" \t\r") == std::string::npos) {
                continue;
            }

            const auto opening = parse_opening(line);
            if (!opening) {
                std::println(stderr, "{}:{}: {}", a.generate_openings_path.string(), number, opening.error());
                return 2;
            }
            unique.insert(opening_text(*opening));
        }

        if (input.bad()) {
            std::println(stderr, "Cannot read opening book: {}", a.generate_openings_path.string());
            return 2;
        }
    }

    if (a.generate_openings_path.has_parent_path()) {
        fs::create_directories(a.generate_openings_path.parent_path());
    }

    std::ofstream output(a.generate_openings_path, std::ios::app);
    if (!output) {
        std::println(stderr, "Cannot create opening book: {}", a.generate_openings_path.string());
        return 2;
    }

    std::uint64_t generated = 0, attempts = 0, failures = 0;
    const auto began = std::chrono::steady_clock::now();
    auto reported = began;
    std::println(stderr, "Generating {} new openings: seed={} workers={} output={} existing={}", a.games,
                 seed, a.workers, a.generate_openings_path.string(), unique.size());

    while (generated < a.games) {
        constexpr std::uint64_t batch_size = 1024;
        const auto available = std::numeric_limits<std::uint64_t>::max() - seed;
        const auto count = available >= batch_size - 1 ? batch_size : available + 1;
        std::vector<GameResult> results(count);
        std::atomic<std::uint64_t> next_game{};
        std::atomic<bool> stop{};
        std::mutex mutex;
        std::condition_variable completed;

        const auto work = [&] {
            for (auto game = next_game.fetch_add(1); game < count && !stop; game = next_game.fetch_add(1)) {
                auto played = play(a, seed + game);
                GameResult result;
                result.ready = true;
                result.seed = seed + game;
                if (played) {
                    result = std::move(*played);
                } else {
                    result.summary.reason = played.error();
                }
                {
                    std::lock_guard lock(mutex);
                    results[game] = std::move(result);
                }
                completed.notify_one();
            }
        };

        std::vector<std::jthread> threads;
        for (std::uint64_t worker = 0; worker < std::min(a.workers, count); worker++) {
            threads.emplace_back(work);
        }

        for (std::uint64_t game = 0; game < count; game++) {
            std::unique_lock lock(mutex);
            completed.wait(lock, [&] { return results[game].ready; });
            auto result = std::move(results[game]);
            lock.unlock();

            attempts++;
            if (!finished(result.summary)) {
                failures++;
                std::println(stderr, "Solo seed {} failed: {}", result.seed, result.summary.reason);
            }

            if (result.opening) {
                auto text = opening_text(*result.opening);
                if (unique.insert(text).second) {
                    if (needs_newline) {
                        std::println(output, "");
                        needs_newline = false;
                    }
                    std::println(output, "{}", text);
                    output.flush();
                    if (!output) {
                        stop = true;
                        std::println(stderr, "Cannot write opening book: {}",
                                     a.generate_openings_path.string());
                        return 1;
                    }
                    generated++;
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - reported >= std::chrono::seconds(30) || generated == a.games) {
                const auto seconds = std::chrono::duration<double>(now - began).count();
                std::println(stderr,
                             "Openings: {}/{}  Attempts: {}  Failures: {}  Next seed: {}  "
                             "Elapsed: {:.1f}s  Rate: {:.2f}/s",
                             generated, a.games, attempts, failures, seed + game + 1, seconds,
                             generated / seconds);
                std::fflush(stderr);
                reported = now;
            }

            if (generated == a.games) {
                stop = true;
                break;
            }
        }

        if (generated < a.games) {
            if (count - 1 == available) {
                std::println(stderr, "Opening generation exhausted consecutive seeds");
                return 1;
            }
            seed += count;
        }
    }

    output.close();
    if (!output) {
        std::println(stderr, "Cannot close opening book: {}", a.generate_openings_path.string());
        return 1;
    }

    return 0;
}

int run(const Arguments &a) {
    std::uint64_t seed = 0;
    if (a.seed) {
        seed = *a.seed;
    } else if (a.case_path.empty()) {
        std::random_device random;
        seed = std::uniform_int_distribution<std::uint64_t>(0, std::numeric_limits<std::uint64_t>::max() -
                                                                   (a.games - 1))(random);
    }

    if (!a.generate_openings_path.empty()) {
        return generate_openings(a, seed);
    }

    if (!a.replay_directory.empty()) {
        fs::create_directories(a.replay_directory);
    }

    std::vector<GameResult> results(a.games);
    std::atomic<std::uint64_t> next_game{};
    std::mutex mutex;
    std::condition_variable completed;

    const auto work = [&] {
        for (auto game = next_game.fetch_add(1); game < a.games; game = next_game.fetch_add(1)) {
            auto played = play(a, seed + game);
            GameResult result{{}, {}, seed + game, true, std::nullopt};
            if (played) {
                result = std::move(*played);
            } else {
                result.summary.reason = played.error();
            }
            {
                std::lock_guard lock(mutex);
                results[game] = std::move(result);
            }
            completed.notify_one();
        }
    };

    std::vector<std::jthread> threads;
    for (std::uint64_t worker = 0; worker < std::min(a.workers, a.games); worker++) {
        threads.emplace_back(work);
    }

    int exit_code = 0;
    Statistics statistics;
    for (std::uint64_t game = 0; game < a.games; game++) {
        std::unique_lock lock(mutex);
        completed.wait(lock, [&] { return results[game].ready; });
        const auto &result = results[game];
        lock.unlock();

        std::print("{}", result.log);
        std::fflush(stdout);
        statistics.add(result.summary);
        if (!finished(result.summary)) {
            std::println(stderr, "Solo seed {} failed: {}", result.seed, result.summary.reason);
            exit_code = 1;
        }
    }

    statistics.print(a, results.front().seed);

    return exit_code;
}
} // namespace

int lemoni::commands::solo(int argc, char **argv) {
    const auto arguments = parse_arguments(argc, argv);
    if (!arguments) {
        return cli::exit_status("lemoni solo", std::unexpected(arguments.error()));
    }

    return run(*arguments);
}
