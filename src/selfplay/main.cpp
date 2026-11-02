#include "../commands.hpp"
#include "cli.hpp"
#include "rules.hpp"
#include "runner.hpp"
#include <algorithm>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <print>
#include <sstream>
#include <thread>

using namespace lemoni;
using namespace lemoni::selfplay;

namespace {
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int) {
    interrupted = 1;
}

struct Options {
    RunnerConfig runner;
    SprtConfig sprt;
    std::array<std::filesystem::path, 2> modules;
    std::array<std::filesystem::path, 2> tuning;
    std::uint64_t seed{}, max_pairs = 100000;
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency() / 2);
    bool resume{}, sprt_enabled = true;

    Options() { runner.output = "artifacts/selfplay"; }
};

// Statistics over the committed pairs; the journal is their only record.
struct Session {
    PentanomialStats stats;
    std::uint64_t virtual_frames{};
    std::array<std::uint64_t, 2> nodes{}, searches{}, divergences{};
    std::array<double, 2> search_ms{};

    void add(const PairResult &result) {
        stats.add_pair(result.half_points[0], result.half_points[1]);

        for (const auto &g : result.games) {
            virtual_frames += g.frames;
            for (int p = 0; p < 2; p++) {
                nodes[p] += g.nodes[p];
                searches[p] += g.searches[p];
                divergences[p] += g.divergences[p];
                search_ms[p] += g.search_ms[p];
            }
        }
    }
};

Expected<void> atomic_text(const std::filesystem::path &path, std::string_view text) {
    auto temporary = path;
    temporary += ".tmp";

    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        std::print(file, "{}", text);
        file.flush();
        if (!file) {
            return std::unexpected("Cannot write " + temporary.string());
        }
    }

    std::filesystem::rename(temporary, path);
    return {};
}

Expected<std::string> read_file(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::unexpected("Cannot read " + path.string());
    }

    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (file.bad()) {
        return std::unexpected("Cannot read " + path.string());
    }

    return text;
}

// Rebuilds the session from the journal and drops an interrupted, incomplete last record.
Expected<Session> read_journal(const std::filesystem::path &path) {
    LEMONI_TRY(text, read_file(path));
    Session session;
    std::size_t committed = 0;

    for (auto end = text.find('\n'); end != std::string::npos; end = text.find('\n', committed)) {
        LEMONI_TRY(pair, parse_pair_line(std::string_view(text).substr(committed, end - committed)));
        session.add(pair);
        committed = end + 1;
    }

    std::filesystem::resize_file(path, committed);
    return session;
}

Expected<void> report(const Options &o, const Session &s, Verdict verdict, std::string_view error,
                      double seconds, std::uint64_t initial_pairs = 0) {
    auto r = analyze(s.stats, o.sprt);
    const bool fixed_complete = !o.sprt_enabled && s.stats.pairs() >= o.max_pairs && error.empty();

    std::string text;
    const auto line = [&](std::string_view key, const auto &value) {
        text += std::format("{} {}\n", key, value);
    };
    const auto joined = [](const auto &values) {
        std::string out;
        for (const auto &value : values) {
            out += std::format("{}{}", out.empty() ? "" : " ", value);
        }
        return out;
    };

    line("status", fixed_complete ? "complete" : verdict_name(verdict));
    line("error", error);
    line("pairs", s.stats.pairs());
    line("max_pairs", o.max_pairs);
    line("wins", s.stats.wins);
    line("draws", s.stats.draws);
    line("losses", s.stats.losses);
    line("score", r.score);
    line("elo", r.elo);
    line("elo_interval", joined(r.elo_interval));
    line("score_interval", joined(r.score_interval));
    line("sprt_enabled", o.sprt_enabled);
    if (o.sprt_enabled) {
        line("elo0", o.sprt.elo0);
        line("elo1", o.sprt.elo1);
        line("alpha", o.sprt.alpha);
        line("beta", o.sprt.beta);
        line("llr", r.llr);
        line("llr_bounds", joined(std::array{r.lower, r.upper}));
    }
    line("pentanomial", joined(s.stats.counts));
    line("seed", o.seed);
    line("jobs", o.jobs);
    line("thinking_frames", o.runner.bots[0].thinking_frames);
    line("frame_limit", o.runner.frame_limit);
    line("virtual_frames", s.virtual_frames);
    line("seconds_this_session", seconds);
    line("pairs_per_second", (s.stats.pairs() - initial_pairs) / std::max(seconds, 0.001));

    for (int p = 0; p < 2; p++) {
        const auto &c = o.runner.bots[p];
        const std::string role = p ? "base." : "test.";
        line(role + "node_limit", c.node_limit);
        line(role + "beam", c.beam_width);
        line(role + "depth", c.solo_depth);
        line(role + "versus_depth", c.versus_depth);
        line(role + "search_min", c.search_min);
        line(role + "search_max", c.search_max);
        line(role + "searches", s.searches[p]);
        line(role + "nodes", s.nodes[p]);
        line(role + "divergences", s.divergences[p]);
        line(role + "search_ms", s.search_ms[p]);
    }

    LEMONI_CHECK(atomic_text(o.runner.output / "report.txt", text));
    return {};
}

cli::Arguments arguments(Options &o) {
    cli::Arguments args(
        "lemoni selfplay",
        "Run paired bot matches using in-process modules. Resume reuses the saved arguments, then applies "
        "the given ones. Exit: 0 pass/fixed-count complete, 2 fail, 3 inconclusive, 1 error.");
    args.option("--output", &o.runner.output).help("Run directory");
    args.option("--test", &o.modules[0]).help("Test bot module");
    args.option("--base", &o.modules[1]).help("Base bot module");
    args.option("--tune-test", &o.tuning[0]).help("Test tuning file of name=value lines (frozen for resume)");
    args.option("--tune-base", &o.tuning[1]).help("Base tuning file of name=value lines (frozen for resume)");
    args.option("--max-pairs", &o.max_pairs);
    args.option("--seed", &o.seed);
    args.option("--jobs", &o.jobs).min(1);
    const auto both = [&]<class T>(std::string_view key, T BotOptions::*field) -> cli::Option<T> & {
        return args
            .option<T>(key,
                       [&o, field](T value) -> Expected<void> {
                           for (auto &bot : o.runner.bots) {
                               bot.*field = value;
                           }
                           return {};
                       })
            .default_value(o.runner.bots[0].*field);
    };
    both("--nodes", &BotOptions::node_limit).help("Node limit");
    both("--beam", &BotOptions::beam_width).min(1).help("Beam width");
    args.option("--beam-test", &o.runner.bots[0].beam_width).min(1).help("Override test beam width");
    args.option("--beam-base", &o.runner.bots[1].beam_width).min(1).help("Override base beam width");
    both("--solo-depth", &BotOptions::solo_depth)
        .min(1)
        .max(max_search_depth)
        .help("Solo search depth for both bots");
    both("--versus-depth", &BotOptions::versus_depth)
        .min(0)
        .max(max_search_depth)
        .help("Versus search depth for both bots; 0 uses the bot default");
    args.option("--versus-depth-test", &o.runner.bots[0].versus_depth)
        .min(0)
        .max(max_search_depth)
        .help("Override test versus depth");
    args.option("--versus-depth-base", &o.runner.bots[1].versus_depth)
        .min(0)
        .max(max_search_depth)
        .help("Override base versus depth");
    both("--thinking-frames", &BotOptions::thinking_frames)
        .min(0)
        .max(600)
        .help("Thinking delay for both bots in frames");
    both("--search-min", &BotOptions::search_min)
        .min(1)
        .max(9999)
        .help("Minimum search budget for both bots in 60 Hz frames");
    both("--search-max", &BotOptions::search_max)
        .min(1)
        .max(9999)
        .help("Maximum search budget for both bots in 60 Hz frames");
    args.option("--search-min-test", &o.runner.bots[0].search_min)
        .min(1)
        .max(9999)
        .help("Override test minimum search budget");
    args.option("--search-max-test", &o.runner.bots[0].search_max)
        .min(1)
        .max(9999)
        .help("Override test maximum search budget");
    args.option("--search-min-base", &o.runner.bots[1].search_min)
        .min(1)
        .max(9999)
        .help("Override base minimum search budget");
    args.option("--search-max-base", &o.runner.bots[1].search_max)
        .min(1)
        .max(9999)
        .help("Override base maximum search budget");
    args.option("--elo0", &o.sprt.elo0);
    args.option("--elo1", &o.sprt.elo1);
    args.option("--alpha", &o.sprt.alpha);
    args.option("--beta", &o.sprt.beta);
    args.option("--frame-limit", &o.runner.frame_limit).min(1).help("Game frame limit");
    args.option("--replay-every", &o.runner.replay_every)
        .help("Sample a replay every N pairs; 0 disables sampling");
    args.option<std::string>("--engine",
                             [&o](std::string name) -> Expected<void> {
                                 const auto profile = engine_profile(name);
                                 if (!profile) {
                                     return std::unexpected("Unknown engine profile: " + name);
                                 }
                                 o.runner.rules = profile->rules;
                                 return {};
                             })
        .default_value(std::string(engine_profile(o.runner.rules)->name));
    args.flag("--resume", &o.resume);
    args.flag("--no-sprt", &o.sprt_enabled, false);
    return args;
}

Expected<void> freeze_modules(Options &o) {
    const auto engines = o.runner.output / "engines";
    const auto sources = o.modules;
    const auto tuning = o.tuning;
    const bool shared = sources[0] == sources[1] && tuning[0].empty() && tuning[1].empty();
    o.modules = {engines / "test.so", engines / (shared ? "test.so" : "base.so")};
    o.tuning = {engines / "test.tune", engines / "base.tune"};

    if (!o.resume) {
        std::array<std::string, 2> parameters;
        for (int p = 0; p < 2; p++) {
            if (!tuning[p].empty()) {
                LEMONI_TRY(text, read_file(tuning[p]));
                parameters[p] = std::move(text);
            }
        }

        std::filesystem::create_directories(engines);
        std::filesystem::copy_file(sources[0], o.modules[0]);
        if (!shared) {
            std::filesystem::copy_file(sources[1], o.modules[1]);
        }

        for (int p = 0; p < 2; p++) {
            LEMONI_CHECK(atomic_text(o.tuning[p], parameters[p]));
        }
    }

    return {};
}

Expected<std::array<std::shared_ptr<const BotModule>, 2>> load_modules(const Options &o) {
    std::array<std::shared_ptr<const BotModule>, 2> modules;
    for (int p = 0; p < 2; p++) {
        if (p == 1 && o.modules[0] == o.modules[1]) {
            modules[1] = modules[0];
            continue;
        }

        LEMONI_TRY(parameters, read_file(o.tuning[p]));
        LEMONI_TRY(module, BotModule::load(o.modules[p], parameters));
        modules[p] = std::move(module);
    }

    return modules;
}

class PairPool {
  public:
    PairPool(const Options &options, std::array<std::shared_ptr<const BotModule>, 2> modules,
             std::uint64_t first)
        : options_(options), modules_(std::move(modules)), issued_(first), committed_(first),
          alive_(options.jobs) {
        for (unsigned i = 0; i < options.jobs; i++) {
            workers_.emplace_back([this] { work(); });
        }
    }

    ~PairPool() {
        stop_.request_stop();
        cv_.notify_all();
    }

    std::optional<PairResult> take(std::uint64_t id) {
        std::unique_lock lock(mutex_);
        cv_.wait_for(lock, std::chrono::seconds(1),
                     [&] { return results_.contains(id) || !alive_ || interrupted; });

        const auto found = results_.find(id);
        if (found == results_.end()) {
            return std::nullopt;
        }

        auto result = std::move(found->second);
        results_.erase(found);
        return result;
    }

    void committed(std::uint64_t pairs) {
        {
            std::lock_guard lock(mutex_);
            committed_ = pairs;
        }
        cv_.notify_all();
    }

  private:
    void work() {
        BotClient test(modules_[0]), base(modules_[1]);
        while (const auto id = next_id()) {
            auto result =
                run_pair(*id, options_.seed + *id, options_.runner, {&test, &base}, stop_.get_token());
            {
                std::lock_guard lock(mutex_);
                results_.emplace(*id, std::move(result));
            }
            cv_.notify_all();
        }

        {
            std::lock_guard lock(mutex_);
            alive_--;
        }
        cv_.notify_all();
    }

    std::optional<std::uint64_t> next_id() {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] {
            return stop_.stop_requested() || issued_ >= options_.max_pairs ||
                   issued_ < committed_ + 2 * options_.jobs;
        });
        if (stop_.stop_requested() || issued_ >= options_.max_pairs) {
            return std::nullopt;
        }

        const auto id = issued_;
        issued_++;
        return id;
    }

    const Options &options_;
    std::array<std::shared_ptr<const BotModule>, 2> modules_;
    std::stop_source stop_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::map<std::uint64_t, PairResult> results_;
    std::uint64_t issued_, committed_;
    unsigned alive_;
    std::vector<std::jthread> workers_; // Last, so workers join before the state above is destroyed.
};

Expected<void> commit(Session &s, const PairResult &result, std::ofstream &journal) {
    std::println(journal, "{}", pair_line(result));
    journal.flush();
    if (!journal) {
        return std::unexpected("Result journal write failed");
    }

    s.add(result);
    return {};
}

void print_progress(const Options &o, const Session &s, double pairs_per_second) {
    const auto r = analyze(s.stats, o.sprt);
    std::print("Pairs {} (+{} ={} -{}) Elo {:.2f} [{:.2f}, {:.2f}]", s.stats.pairs(), s.stats.wins,
               s.stats.draws, s.stats.losses, r.elo, r.elo_interval[0], r.elo_interval[1]);
    if (o.sprt_enabled) {
        std::print(" LLR {:.2f} / [{:.2f}, {:.2f}] SPRT [{:g}, {:g}] α={:g} β={:g}", r.llr, r.lower, r.upper,
                   o.sprt.elo0, o.sprt.elo1, o.sprt.alpha, o.sprt.beta);
    }

    std::println(" {:.2f} pairs/s", pairs_per_second);
    std::fflush(stdout);
}

Expected<int> run(int argc, char **argv) {
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);

    Options options;
    const auto executable = std::filesystem::canonical("/proc/self/exe");
    const auto sibling = executable.parent_path() / "bot.so";
    options.modules = {sibling, sibling};

    auto args = arguments(options);
    args.parse(argc, argv);

    const auto args_path = options.runner.output / "args.txt";
    const auto journal_path = options.runner.output / "pairs.txt";
    Session session;

    if (options.resume) {
        LEMONI_TRY(text, read_file(args_path));
        std::vector<std::string> saved{"selfplay"};
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);) {
            saved.push_back(line);
        }
        std::vector<const char *> saved_argv;
        for (const auto &arg : saved) {
            saved_argv.push_back(arg.c_str());
        }
        args.parse(int(saved_argv.size()), saved_argv.data());
        args.parse(argc, argv);
    }

    for (const auto &bot : options.runner.bots) {
        args.require(bot.search_min <= bot.search_max, "search-min must <= search-max");
    }

    if (options.resume) {
        LEMONI_CHECK(freeze_modules(options));
        LEMONI_TRY(restored, read_journal(journal_path));
        session = std::move(restored);
    } else {
        if (std::filesystem::exists(args_path)) {
            return std::unexpected("Run already exists; use --resume or another --output");
        }
        LEMONI_CHECK(freeze_modules(options));
        std::string text;
        for (int i = 1; i < argc; i++) {
            text += std::string(argv[i]) + '\n';
        }
        LEMONI_CHECK(atomic_text(args_path, text));
    }

    std::ofstream journal(journal_path, std::ios::binary | std::ios::app);
    if (!journal) {
        return std::unexpected("Cannot open result journal");
    }

    const auto started = std::chrono::steady_clock::now();
    const auto initial_pairs = session.stats.pairs();
    const auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    };
    const auto current_verdict = [&] {
        return options.sprt_enabled ? analyze(session.stats, options.sprt).verdict : Verdict::Running;
    };
    auto verdict = current_verdict();
    std::string error;
    std::array<std::shared_ptr<const BotModule>, 2> modules;

    if (verdict == Verdict::Running && initial_pairs < options.max_pairs) {
        auto loaded = load_modules(options);
        if (!loaded) {
            verdict = Verdict::Error;
            error = loaded.error();
        } else {
            modules = std::move(*loaded);
        }
    }

    if (verdict == Verdict::Running && initial_pairs < options.max_pairs) {
        PairPool pool(options, std::move(modules), initial_pairs);
        while (verdict == Verdict::Running && session.stats.pairs() < options.max_pairs) {
            auto result = pool.take(session.stats.pairs());
            if (interrupted) {
                verdict = Verdict::Inconclusive;
                error = "Interrupted; continue with --resume";
                break;
            }
            if (result && !result->error.empty()) {
                verdict = result->unresolved ? Verdict::Inconclusive : Verdict::Error;
                error = result->error;
                break;
            }
            if (result) {
                LEMONI_CHECK(commit(session, *result, journal));
                verdict = current_verdict();
                pool.committed(session.stats.pairs());
                const auto completed = session.stats.pairs() - initial_pairs;
                if (completed % options.jobs == 0 || session.stats.pairs() == options.max_pairs ||
                    verdict != Verdict::Running) {
                    print_progress(options, session, completed / std::max(elapsed(), 0.001));
                }
            }
            LEMONI_CHECK(report(options, session, verdict, error, elapsed(), initial_pairs));
        }
    }

    const bool fixed_complete =
        !options.sprt_enabled && session.stats.pairs() >= options.max_pairs && error.empty();
    if (verdict == Verdict::Running && !fixed_complete) {
        verdict = Verdict::Inconclusive;
    }

    LEMONI_CHECK(report(options, session, verdict, error, elapsed(), initial_pairs));
    if (!error.empty()) {
        std::println(stderr, "{}", error);
    }

    std::println("Result: {}; {:?}",
                 fixed_complete ? "complete (fixed pairs)" : std::string(verdict_name(verdict)),
                 (options.runner.output / "report.txt").string());
    if (fixed_complete || verdict == Verdict::Pass) {
        return 0;
    }

    return verdict == Verdict::Fail ? 2 : verdict == Verdict::Inconclusive ? 3 : 1;
}
} // namespace

int lemoni::commands::selfplay(int argc, char **argv) {
    return cli::exit_status("lemoni selfplay", run(argc, argv));
}
