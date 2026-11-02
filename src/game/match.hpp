#pragma once
#include "board.hpp"
#include "control.hpp"
#include "rules.hpp"
#include "snapshot.hpp"
#include <algorithm>
#include <limits>
#include <vector>

namespace lemoni {
struct ChainSnapshot {
    std::uint64_t piece{}, drawn{}, finished{};
    int chains{}, initial_cells{}, removed_cells{};
    std::int64_t score{};
    bool operator==(const ChainSnapshot &) const = default;
};

struct PlayerState {
    Phase phase = Phase::Prepare;
    ControlState control;
    int timer = 12;
    int animation_total{};
    std::uint64_t piece_index{};
    std::uint64_t chain_serial{};
    std::uint64_t chain_id{};
    int chain{};
    std::int64_t score{};
    std::int64_t drop_score{};
    bool all_clear_bonus{};
    bool lost{};
    AttackCarry carry;
    AttackQueue incoming;
    AttackQueue outgoing;
    ClearInfo clear;
    DropInfo drop;
    BoardData pending_board{};
    std::array<FallVisual, cell_count> falls{};
    int fall_count{};
    int garbage_wave_count{};
    std::optional<std::uint64_t> drawn_frame = 0;
    std::optional<ChainSnapshot> current_chain, last_chain;
    SplitMix64 garbage_rng;
    bool operator==(const PlayerState &) const = default;
};

struct MatchSnapshot {
    RuleConfig config;
    std::uint64_t seed{};
    std::uint64_t frame{};
    Outcome outcome = Outcome::Playing;
    std::array<BoardData, 2> boards{};
    std::array<PlayerState, 2> players{};
    std::vector<Pair> sequence;
    // Both players share pieces before this index; later pieces come from each player's own seed.
    std::uint64_t shared_pieces = std::numeric_limits<std::uint64_t>::max();
    bool operator==(const MatchSnapshot &) const = default;
};

inline Pair pair_at(const MatchSnapshot &s, int player, std::uint64_t piece) {
    if (piece < s.sequence.size()) {
        return s.sequence[piece];
    }

    constexpr std::uint64_t player_seed_stride = 97654321;
    const auto seed = piece < s.shared_pieces ? s.seed : s.seed ^ (player_seed_stride * (player + 1));
    return generated_pair(seed, piece);
}

MatchSnapshot make_initial_snapshot(std::uint64_t seed = 0, RuleConfig config = {},
                                    std::vector<Pair> sequence = {});

template <class Board> class Match {
  public:
    explicit Match(std::uint64_t seed = 0, RuleConfig config = {}, std::vector<Pair> sequence = {})
        : Match(make_initial_snapshot(seed, config, std::move(sequence))) {}

    explicit Match(const MatchSnapshot &snapshot) { restore(snapshot); }

    const PlayerState &player(int p) const {
        assert(p >= 0 && p < 2);
        return state_.players[p];
    }

    const Board &board(int p) const {
        assert(p >= 0 && p < 2);
        return boards_[p];
    }

    const RuleConfig &config() const { return state_.config; }

    std::uint64_t frame() const { return state_.frame; }

    Outcome outcome() const { return state_.outcome; }

    Pair pair_at(int player, std::uint64_t piece) const { return lemoni::pair_at(state_, player, piece); }

    MatchSnapshot snapshot() const {
        auto out = state_;
        for (int p = 0; p < 2; p++) {
            out.boards[p] = boards_[p].data();
        }
        return out;
    }

    void restore(const MatchSnapshot &snapshot) {
        state_ = snapshot;
        for (int p = 0; p < 2; p++) {
            boards_[p] = Board(snapshot.boards[p]);
        }
    }

    void step(std::array<InputFrame, 2> inputs) {
        if (state_.outcome != Outcome::Playing) {
            return;
        }

        Events events;
        const int players = state_.config.mode == MatchMode::Solo ? 1 : 2;
        for (int p = 0; p < players; p++) {
            advance(p, inputs[p], events);
        }

        std::array<bool, 2> countered{};
        for (int p = 0; p < players; p++) {
            auto &player = state_.players[p];
            if (const int delay = state_.config.timing.attack_delay_frames) {
                player.outgoing.add({player.chain_id, state_.frame + delay, events.attack[p], false});
                events.attack[p] = 0;
            }
            for (const auto &packet : player.outgoing.packets) {
                if (packet.order <= state_.frame) {
                    events.attack[p] += packet.amount;
                    countered[p] |= packet.countered;
                }
            }
            std::erase_if(player.outgoing.packets,
                          [&](const auto &packet) { return packet.order <= state_.frame; });
        }

        // Fresh same-frame attacks are newest on both sides, so net them first.
        const auto mutual = std::min(events.attack[0], events.attack[1]);
        for (auto &amount : events.attack) {
            amount -= mutual;
        }

        for (int p = 0; p < players; p++) {
            auto &player = state_.players[p];
            const auto outgoing = player.incoming.offset(events.attack[p]);
            const int delay = state_.config.timing.counter_delay_frames;
            if (delay && outgoing && outgoing < events.attack[p] && !countered[p]) {
                player.outgoing.add({player.chain_id, state_.frame + delay, outgoing, false, true});
            } else if (players == 2) {
                state_.players[opponent_of(p)].incoming.add(
                    {player.chain_id, state_.frame * 2 + p, outgoing, false});
            }
        }

        for (int p = 0; p < players; p++) {
            if (players == 2 && events.finished[p]) {
                state_.players[opponent_of(p)].incoming.confirm(state_.players[p].chain_id);
            }
        }

        for (int p = 0; p < players; p++) {
            if (events.ready[p]) {
                start_garbage(p);
            }
        }

        if (players == 1) {
            if (state_.players[0].lost) {
                state_.outcome = Outcome::GameOver;
            }
        } else if (state_.players[0].lost || state_.players[1].lost) {
            state_.outcome = state_.players[0].lost && state_.players[1].lost ? Outcome::Draw
                             : state_.players[0].lost                         ? Outcome::Player2
                                                                              : Outcome::Player1;
        }

        state_.frame++;
    }

  private:
    struct Events {
        std::array<std::int64_t, 2> attack{};
        std::array<bool, 2> finished{};
        std::array<bool, 2> ready{};
    };

    MatchSnapshot state_;
    std::array<Board, 2> boards_;

    bool fits(int p, int x, int y, Rotation rotation) const {
        return p >= 0 && p <= 1 && control_fits(boards_[p], x, y, rotation);
    }

    void control(int p, InputFrame input) {
        auto &s = state_.players[p];
        const auto tick = control_frame(boards_[p], s.control, state_.config, input);
        s.score += tick.drop_points;
        s.drop_score += tick.drop_points;

        if (tick.locked) {
            s.phase = Phase::LockWait;
        }
    }

    void set_phase(int p, Phase phase, int frames) {
        auto &s = state_.players[p];
        s.phase = phase;
        s.timer = frames;
        s.animation_total = frames;
    }

    void start_split(int p, Events &events) {
        auto &s = state_.players[p];
        Board target = boards_[p];
        const auto landing = settle_pair(target, s.control.active, state_.config);
        s.fall_count = landing.count;
        std::copy_n(landing.falls.begin(), landing.count, s.falls.begin());

        if (!landing.valid) {
            s.lost = true;
            s.phase = Phase::Finished;
            return;
        }

        s.pending_board = target.data();
        if (landing.frames) {
            set_phase(p, Phase::Split, landing.frames);
        } else {
            boards_[p] = target;
            s.fall_count = 0;
            if (s.control.bounce_remaining) {
                set_phase(p, Phase::SplitBounce, s.control.bounce_remaining);
            } else {
                begin_clear(p, events);
            }
        }
    }

    void begin_clear(int p, Events &events, bool start_completed = false) {
        auto &s = state_.players[p];
        s.clear = boards_[p].find_clear();

        if (!start_completed) {
            const int delay = s.clear.colored_count ? state_.config.timing.clear_start_frames
                                                    : state_.config.timing.clear_check_frames;
            if (delay) {
                set_phase(p, Phase::ClearStart, delay);
                return;
            }
        }

        if (!s.clear.colored_count) {
            if (s.current_chain) {
                s.current_chain->finished = state_.frame;
                s.last_chain = s.current_chain;
            }
            events.finished[p] = s.chain > 0;
            events.ready[p] = true;
            return;
        }

        if (s.chain++; s.chain == 1) {
            s.chain_serial++;
            s.chain_id = s.chain_serial * 2 + p;
            if (s.drawn_frame) {
                s.current_chain =
                    ChainSnapshot{.piece = s.piece_index,
                                  .drawn = *s.drawn_frame,
                                  .initial_cells = int(std::ranges::count_if(
                                      boards_[p].data(), [](Cell c) { return c != Cell::Empty; }))};
            }
        }

        const auto score =
            chain_score(s.chain, s.clear.colored_count, s.clear.color_count, s.clear.group_bonus);
        const auto bonus = s.all_clear_bonus ? state_.config.all_clear_points : 0;
        s.all_clear_bonus = false;
        s.score += score;

        if (s.current_chain) {
            s.current_chain->chains = s.chain;
            s.current_chain->score += score;
            s.current_chain->removed_cells += s.clear.colored_count + s.clear.garbage_cells.count();
        }

        const auto target =
            attack_target_points(state_.config, state_.frame + state_.config.timing.attack_delay_frames);
        auto points = score + bonus + s.drop_score;
        points += s.carry.numerator * target / s.carry.denominator;
        s.carry = {};
        events.attack[p] += points / target;
        s.drop_score = points % target;

        set_phase(p, Phase::Clear, state_.config.timing.vanish_frames);
    }

    void after_clear(int p, Events &events) {
        boards_[p].erase(state_.players[p].clear);
        if (boards_[p].all_clear()) {
            state_.players[p].score += state_.config.all_clear_points;
            state_.players[p].all_clear_bonus = true;
        }

        if (state_.config.timing.clear_wait_frames) {
            set_phase(p, Phase::ClearWait, state_.config.timing.clear_wait_frames);
        } else {
            start_gravity(p, events);
        }
    }

    void start_gravity(int p, Events &events) {
        auto &s = state_.players[p];
        const auto before = boards_[p].data();
        Board target = boards_[p];
        s.drop = target.gravity();
        s.pending_board = target.data();
        s.fall_count = 0;

        for (int y = 0; y < gravity_rows; y++) {
            for (int x = 0; x < width; x++) {
                const int to = s.drop.destination[index(x, y)];
                if (to >= 0 && to != y) {
                    s.falls[s.fall_count] = {before[index(x, y)],
                                             x,
                                             y,
                                             to,
                                             0,
                                             (y - to) * state_.config.timing.chain_fall_per_cell};
                    s.fall_count++;
                }
            }
        }

        if (s.drop.max_distance) {
            set_phase(p, Phase::Gravity, s.drop.max_distance * state_.config.timing.chain_fall_per_cell);
        } else {
            begin_clear(p, events);
        }
    }

    void start_garbage(int p) {
        auto &s = state_.players[p];
        const int count = s.incoming.take_confirmed(state_.config.garbage_cap);
        s.garbage_wave_count = count;
        if (!count) {
            finish_turn(p);
            return;
        }

        std::array<int, width> columns{0, 1, 2, 3, 4, 5};
        for (int i = width - 1; i > 0; i--) {
            std::swap(columns[i], columns[s.garbage_rng.bounded(i + 1)]);
        }

        std::array<int, width> amounts{};
        amounts.fill(count / width);
        for (int i = 0; i < count % width; i++) {
            amounts[columns[i]]++;
        }

        Board target = boards_[p];
        int duration = 0;
        s.fall_count = 0;
        for (int x = 0; x < width; x++) {
            for (int i = 0; i < amounts[x]; i++) {
                const int y = target.height(x);
                if (y >= gravity_rows) {
                    continue; // Overflow is discarded under the provisional profile.
                }
                target.set(x, y, Cell::Garbage);
                const int fall = garbage_fall_frames(y, x);
                s.falls[s.fall_count] = {Cell::Garbage, x, rows - 1, y, 0, fall};
                s.fall_count++;
                duration = std::max(duration, fall);
            }
        }

        s.pending_board = target.data();
        if (duration) {
            set_phase(p, Phase::Garbage, duration);
        } else {
            boards_[p] = target;
            s.fall_count = 0;
            if (const int landing = garbage_landing_frames(count)) {
                set_phase(p, Phase::GarbageBounce, landing);
            } else {
                finish_turn(p);
            }
        }
    }

    void finish_turn(int p) {
        auto &s = state_.players[p];
        if (boards_[p].cell(2, visible_rows - 1) != Cell::Empty) {
            s.lost = true;
            s.phase = Phase::Finished;
            return;
        }

        s.piece_index++;
        set_phase(p, Phase::Prepare, state_.config.timing.next_frames);
    }

    void spawn(int p) {
        auto &s = state_.players[p];
        s.control = {.active = {pair_at(p, s.piece_index), 2, visible_rows - 1, Rotation::Up, 0},
                     .previous = s.control.previous};
        s.chain = 0;
        s.current_chain.reset();
        s.drawn_frame = state_.frame;
        s.fall_count = 0;
        s.garbage_wave_count = 0;

        if (!fits(p, s.control.active.x, s.control.active.y, s.control.active.rotation)) {
            s.lost = true;
            s.phase = Phase::Finished;
        } else {
            s.phase = Phase::Control;
        }
    }

    void advance(int p, InputFrame input, Events &events) {
        auto &s = state_.players[p];
        if (s.phase != Phase::Control) {
            if (s.control.rotation_remaining > 0) {
                s.control.rotation_remaining--;
            }
            if (s.control.bounce_remaining > 0) {
                s.control.bounce_remaining--;
            }
        }

        switch (s.phase) {
        case Phase::Prepare:
            if (s.timer--; s.timer <= 0) {
                spawn(p);
            }
            break;
        case Phase::Control:
            control(p, input);
            if (s.phase == Phase::LockWait && !s.control.rotation_remaining) {
                start_split(p, events);
            }
            break;
        case Phase::LockWait:
            if (!s.control.rotation_remaining) {
                start_split(p, events);
            }
            break;
        case Phase::Split:
            if (s.timer--; s.timer <= 0) {
                boards_[p] = Board(s.pending_board);
                s.fall_count = 0;
                assert(state_.config.timing.bounce_frames > 0);
                set_phase(p, Phase::SplitBounce, state_.config.timing.bounce_frames);
            }
            break;
        case Phase::SplitBounce:
            if (s.timer--; s.timer <= 0) {
                begin_clear(p, events);
            }
            break;
        case Phase::Clear:
            if (s.timer--; s.timer <= 0) {
                after_clear(p, events);
            }
            break;
        case Phase::ClearStart:
            if (s.timer--; s.timer <= 0) {
                begin_clear(p, events, true);
            }
            break;
        case Phase::ClearWait:
            if (s.timer--; s.timer <= 0) {
                start_gravity(p, events);
            }
            break;
        case Phase::Gravity:
            if (s.timer--; s.timer <= 0) {
                const int bounce =
                    chain_fall_frames(state_.config, s.drop.max_distance, s.drop.colored_distance) -
                    s.drop.max_distance * state_.config.timing.chain_fall_per_cell;
                boards_[p] = Board(s.pending_board);
                s.fall_count = 0;
                assert(bounce > 0);
                set_phase(p, Phase::GravityBounce, bounce);
            }
            break;
        case Phase::GravityBounce:
            if (s.timer--; s.timer <= 0) {
                begin_clear(p, events);
            }
            break;
        case Phase::Garbage:
            if (s.timer--; s.timer <= 0) {
                boards_[p] = Board(s.pending_board);
                const int landing = garbage_landing_frames(s.garbage_wave_count);
                s.fall_count = 0;
                if (landing) {
                    set_phase(p, Phase::GarbageBounce, landing);
                } else {
                    finish_turn(p);
                }
            }
            break;
        case Phase::GarbageBounce:
            if (s.timer--; s.timer <= 0) {
                finish_turn(p);
            }
            break;
        case Phase::Finished:
        case Phase::Unknown:
            break;
        }
        s.control.previous = input;
    }
};
} // namespace lemoni
