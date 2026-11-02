#include "replay.hpp"
#include <charconv>
#include <fstream>
#include <ostream>
#include <print>
#include <string>
#include <type_traits>

namespace lemoni {
MatchSnapshot make_initial_snapshot(std::uint64_t seed, RuleConfig config, std::vector<Pair> sequence) {
    MatchSnapshot snapshot;
    snapshot.seed = seed;
    snapshot.config = config;
    snapshot.sequence = std::move(sequence);

    for (int p = 0; p < 2; p++) {
        snapshot.players[p].timer = config.timing.next_frames;
        snapshot.players[p].garbage_rng.state = seed ^ (SplitMix64::increment * (p + 1));
    }

    return snapshot;
}

namespace {
// One explicit token stream visits every logical field, never padding or raw object memory.
struct Writer {
    std::ostream &out;

    template <class T> void value(T &v) { std::print(out, "{} ", +v); }

    template <class T> void enumeration(T &v) { std::print(out, "{} ", static_cast<unsigned>(v)); }

    void board(BoardData &data) {
        std::println(out, "");
        for (auto c : data) {
            std::print(out, "{}", cell_char(c));
        }
        std::println(out, "");
    }

    template <class T> void count(std::vector<T> &v) { std::print(out, "{} ", v.size()); }
};

struct Reader {
    std::istream &in;

    template <class T> void value(T &v) {
        std::string token;
        in >> token;
        if constexpr (std::is_same_v<T, bool>) {
            v = token == "1";
        } else {
            std::from_chars(token.data(), token.data() + token.size(), v);
        }
    }

    template <class T> void enumeration(T &v) {
        unsigned n{};
        value(n);
        v = static_cast<T>(n);
    }

    void board(BoardData &data) {
        std::string text;
        if (!(in >> text) || text.size() != cell_count) {
            in.setstate(std::ios::failbit);
            return;
        }

        for (std::size_t i = 0; i < text.size(); i++) {
            const auto cell = parse_cell(text[i]);
            if (!cell) {
                in.setstate(std::ios::failbit);
                return;
            }
            data[i] = *cell;
        }
    }

    template <class T> void count(std::vector<T> &v) {
        std::uint64_t n{};
        value(n);
        v.resize(n);
    }
};

template <class Archive, class T> void counter(Archive &a, std::optional<T> &value) {
    bool present = value.has_value();
    a.value(present);

    if (present) {
        if (!value) {
            value.emplace();
        }
        a.value(*value);
    } else {
        value.reset();
    }
}

template <class Archive> void fields(Archive &a, MatchSnapshot &s) {
    a.value(s.seed);
    a.value(s.frame);
    a.enumeration(s.outcome);
    auto &c = s.config;
    auto &t = c.timing;
    a.enumeration(c.mode);
    a.value(c.target_points);
    a.value(c.margin_frames);
    a.value(c.margin_interval);
    a.value(c.all_clear_points);
    a.value(c.garbage_cap);
    a.value(t.normal_speed);
    a.value(t.soft_speed);
    a.value(t.repeat_delay);
    a.value(t.repeat_interval);
    a.value(t.grace_frames);
    a.value(t.bounce_frames);
    a.value(t.rotation_frames);
    a.value(t.max_support_crossings);
    a.value(t.vanish_frames);
    a.value(t.next_frames);
    a.value(t.chain_fall_per_cell);
    a.value(t.clear_wait_frames);
    a.value(t.chain_bounce_frames);
    a.value(t.quick_turn_frames);
    a.value(t.clear_start_frames);
    a.value(t.split_fall_adjustment);
    a.value(t.clear_check_frames);
    a.value(t.attack_delay_frames);
    a.value(t.garbage_chain_bounce_frames);
    a.value(t.counter_delay_frames);
    a.value(c.soft_drop_landing_bonus);
    for (auto &board : s.boards) {
        a.board(board);
    }
    a.count(s.sequence);
    for (auto &pair : s.sequence) {
        a.enumeration(pair.axis);
        a.enumeration(pair.child);
    }
    a.value(s.shared_pieces);
    for (auto &p : s.players) {
        a.enumeration(p.phase);
        a.enumeration(p.control.active.colors.axis);
        a.enumeration(p.control.active.colors.child);
        a.value(p.control.active.x);
        a.value(p.control.active.y);
        a.enumeration(p.control.active.rotation);
        a.value(p.control.active.offset);
        a.value(p.timer);
        a.value(p.animation_total);
        a.value(p.control.bounce_remaining);
        a.value(p.control.rotation_remaining);
        a.value(p.control.grace_used);
        a.value(p.control.support_crossings);
        a.enumeration(p.control.fall_motion);
        a.value(p.control.quick_remaining);
        a.value(p.control.horizontal_direction);
        a.value(p.control.repeat_remaining);
        a.value(p.control.previous.buttons);
        a.enumeration(p.control.landing_cancel);
        a.value(p.piece_index);
        a.value(p.chain_serial);
        a.value(p.chain_id);
        a.value(p.chain);
        a.value(p.score);
        a.value(p.drop_score);
        a.value(p.all_clear_bonus);
        a.value(p.lost);
        a.value(p.carry.numerator);
        a.value(p.carry.denominator);
        a.value(p.garbage_rng.state);
        a.count(p.incoming.packets);
        for (auto &packet : p.incoming.packets) {
            a.value(packet.chain);
            a.value(packet.order);
            a.value(packet.amount);
            a.value(packet.confirmed);
            a.value(packet.countered);
        }
        a.count(p.outgoing.packets);
        for (auto &packet : p.outgoing.packets) {
            a.value(packet.chain);
            a.value(packet.order);
            a.value(packet.amount);
            a.value(packet.confirmed);
            a.value(packet.countered);
        }
        for (auto &x : p.clear.colored_cells.col) {
            a.value(x);
        }
        for (auto &x : p.clear.garbage_cells.col) {
            a.value(x);
        }
        a.value(p.clear.group_count);
        a.value(p.clear.colored_count);
        a.value(p.clear.color_count);
        a.value(p.clear.group_bonus);
        for (auto &g : p.clear.groups) {
            a.enumeration(g.color);
            a.value(g.size);
            a.value(g.first);
        }
        a.value(p.drop.max_distance);
        a.value(p.drop.colored_distance);
        for (auto &d : p.drop.destination) {
            a.value(d);
        }
        a.board(p.pending_board);
        a.value(p.fall_count);
        a.value(p.garbage_wave_count);
        counter(a, p.drawn_frame);
        for (auto *chain : {&p.current_chain, &p.last_chain}) {
            bool present = chain->has_value();
            a.value(present);
            if (present) {
                if (!*chain) {
                    chain->emplace();
                }
                auto &c = **chain;
                a.value(c.piece);
                a.value(c.drawn);
                a.value(c.finished);
                a.value(c.chains);
                a.value(c.initial_cells);
                a.value(c.removed_cells);
                a.value(c.score);
            }
        }
        for (auto &f : p.falls) {
            a.enumeration(f.color);
            a.value(f.x);
            a.value(f.from);
            a.value(f.to);
            a.value(f.delay);
            a.value(f.duration);
        }
    }
}
} // namespace

Expected<void> write_replay(std::ostream &out, const Replay &replay) {
    std::println(out, "PUYO_REPLAY 1");
    auto initial = replay.initial;
    Writer writer{out};
    fields(writer, initial);

    std::println(out, "\nFRAMES {}", replay.inputs.size());
    for (const auto &input : replay.inputs) {
        std::println(out, "{} {}", +input[0].buttons, +input[1].buttons);
    }

    if (!out) {
        return std::unexpected("Could not write replay");
    }

    return {};
}

Expected<Replay> read_replay(std::istream &in) {
    std::string magic;
    int version{};
    if (!(in >> magic >> version) || magic != "PUYO_REPLAY" || version != 1) {
        return std::unexpected("Unsupported replay header/version");
    }

    Replay replay;
    Reader reader{in};
    fields(reader, replay.initial);

    if (!(in >> magic) || magic != "FRAMES") {
        return std::unexpected("Invalid replay frames header");
    }
    reader.count(replay.inputs);
    for (auto &input : replay.inputs) {
        reader.value(input[0].buttons);
        reader.value(input[1].buttons);
    }

    if (!in) {
        return std::unexpected("Truncated replay");
    }

    return replay;
}

Expected<void> save_replay(const std::filesystem::path &path, const Replay &replay) {
    if (path.has_parent_path()) {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return std::unexpected("Cannot create replay directory: " + error.message());
        }
    }

    std::ofstream out(path);
    if (!out) {
        return std::unexpected("Cannot open replay for writing");
    }

    auto result = write_replay(out, replay);
    if (!result) {
        return result;
    }

    out.close();
    if (!out) {
        return std::unexpected("Could not close replay");
    }

    return {};
}

Expected<Replay> load_replay(const std::filesystem::path &path) {
    std::ifstream in(path);
    if (!in) {
        return std::unexpected("Cannot open replay");
    }

    return read_replay(in);
}
} // namespace lemoni
