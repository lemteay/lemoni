#include "cli.hpp"
#include "commands.hpp"
#include "hash.hpp"
#include "observe.hpp"
#include "selfplay/controller.hpp"
#include "solo/runner.hpp"
#include <chrono>
#include <print>
#include <sstream>

using namespace lemoni;

namespace {
using Clock = std::chrono::steady_clock;

struct Sample {
    std::uint64_t nodes{}, checksum = 97654321;

    void add(std::uint64_t value) { checksum = hash_combine(checksum, value); }
};

template <class Board>
void record(Sample &sample, const Match<Board> &match, const std::array<InputFrame, 2> &inputs) {
    sample.add(match.frame());
    sample.add(unsigned(match.outcome()));

    for (int player = 0; player < 2; player++) {
        sample.add(inputs[player].buttons);
        sample.add(board_hash(match.board(player).data()));
        const auto &state = match.player(player);
        sample.add(unsigned(state.phase));
        sample.add(state.score);
        sample.add(state.piece_index);
        sample.add(state.incoming.total());
    }
}

template <class Bot> void count_search(Sample &sample, const Bot &bot, std::uint64_t &replans) {
    const auto metrics = bot.metrics();
    if (metrics.replans != replans) {
        replans = metrics.replans;
        sample.nodes += metrics.nodes;
        sample.add(metrics.nodes);
        sample.add(metrics.completed_depth);
    }
}

Expected<Sample> solo_score(std::uint64_t seed) {
    auto rules = ppc_rules();
    rules.mode = MatchMode::Solo;
    Match<GridBoard> match(seed, rules);
    RunOptions options;
    options.frames = 32 * 20;
    options.max_rollout_samples = options.rollout_samples;
    options.search_min = 9999;
    options.search_max = 9999;
    std::ostringstream log;
    const auto summary = run_solo(match, options, log);

    Sample sample;
    sample.nodes = summary.nodes;
    sample.add(summary.peak_score);
    sample.add(summary.chain_score);
    sample.add(board_hash(match.board(0).data()));
    sample.add(summary.frames);

    return sample;
}

template <class Board> Expected<Sample> selfplay_game(std::uint64_t seed) {
    const auto rules = ppc_rules();
    auto initial = make_initial_snapshot(seed, rules);
    initial.shared_pieces = selfplay::default_shared_pieces;
    Match<Board> match(initial);
    Sample sample;
    selfplay::BotOptions options;
    options.node_limit = 12000;
    options.search_min = 9999;
    options.search_max = 9999;
    selfplay::BotController first(0, options), second(1, options);
    std::array<std::uint64_t, 2> replans{};

    while (match.outcome() == Outcome::Playing) {
        if (match.frame() >= 144000) {
            return std::unexpected("Selfplay exceeded its hard frame limit");
        }
        const auto observation = observe(match);
        const std::array inputs{first.tick(observation), second.tick(observation)};
        count_search(sample, first, replans[0]);
        count_search(sample, second, replans[1]);
        match.step(inputs);
        record(sample, match, inputs);
    }

    return sample;
}

template <class Board> Expected<Sample> board_engine(std::uint64_t seed) {
    SplitMix64 rng{seed};
    constexpr std::array values{Cell::Red, Cell::Green, Cell::Blue, Cell::Yellow, Cell::Garbage};
    std::vector<Board> boards;
    Sample sample;

    for (int i = 0; i < 4096; i++) {
        Board board;
        for (int x = 0; x < width; x++) {
            for (int y = 0, height = 2 + int(rng.bounded(11)); y < height; y++) {
                board.set(x, y, values[rng.bounded(i % 4 == 0 ? values.size() : 4)]);
            }
        }
        if (i % 16 == 0) {
            board.set(0, rows - 1, Cell::Purple);
        }
        LEMONI_TRY(data, parse_board(board_text(board.data())));
        if (data != board.data()) {
            return std::unexpected("Board text round-trip failed");
        }
        boards.emplace_back(data);
    }

    for (int repeat = 0; repeat < 80; repeat++) {
        for (const auto &parent : boards) {
            auto board = repeat % 2 ? Board(parent.data()) : parent;
            const auto result = resolve(board);
            sample.add(result.score);
            sample.add(result.chains);
            sample.add(board_hash(board.data()));
        }
    }

    Match<Board> match(seed, ppc_rules());
    for (int frame = 0; frame < 4000 && match.outcome() == Outcome::Playing; frame++) {
        const std::array inputs{InputFrame{std::uint8_t(rng.bounded(32))},
                                InputFrame{std::uint8_t(rng.bounded(32))}};
        match.step(inputs);
        record(sample, match, inputs);
    }

    return sample;
}
} // namespace

namespace {
Expected<int> run(int argc, char **argv) {
    std::uint64_t seed{};
    cli::Arguments args("lemoni bench", "Run the deterministic benchmark.");
    args.option("--seed", &seed)
        .base(0)
        .default_value(12345679)
        .help("Training seed; accepts decimal, octal or 0x hexadecimal");
    args.parse(argc, argv);

    const auto start = Clock::now();
    LEMONI_TRY(solo, solo_score(seed));
    LEMONI_TRY(selfplay, selfplay_game<Board>(seed));
    LEMONI_TRY(board, board_engine<Board>(seed));
    const std::array samples{solo, selfplay, board};
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    Sample total;
    for (const auto &sample : samples) {
        total.nodes += sample.nodes;
        total.add(sample.checksum);
    }

    std::println("nodes:{}, nodes_per_second:{:.1f}, checksum:{:016x}", total.nodes, total.nodes / seconds,
                 total.checksum);
    return 0;
}
} // namespace

int lemoni::commands::bench(int argc, char **argv) {
    return cli::exit_status("lemoni bench", run(argc, argv));
}
