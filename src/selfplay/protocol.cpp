#include "protocol.hpp"
#include <cassert>
#include <type_traits>

namespace lemoni::selfplay {
namespace {
template <class IO, class T> void field_inventory(IO &io, T &v) {
    using Value = std::remove_cv_t<T>;
    if constexpr (std::is_same_v<Value, RuleConfig>) {
        auto &t = v.timing;
        io.enumeration(v.mode);
        io.fields(t.normal_speed, t.soft_speed, t.repeat_delay, t.repeat_interval, t.grace_frames,
                  t.bounce_frames, t.rotation_frames, t.quick_turn_frames, t.max_support_crossings,
                  t.vanish_frames, t.clear_wait_frames, t.next_frames, t.chain_fall_per_cell,
                  t.chain_bounce_frames, v.target_points, v.margin_frames, v.margin_interval,
                  v.all_clear_points, v.garbage_cap, t.clear_start_frames, t.split_fall_adjustment,
                  t.clear_check_frames, t.attack_delay_frames, t.garbage_chain_bounce_frames,
                  t.counter_delay_frames, v.soft_drop_landing_bonus);
    } else if constexpr (std::is_same_v<Value, BotOptions>) {
        io.fields(v.node_limit);
        io.fields(v.beam_width);
        io.fields(v.solo_depth);
        io.fields(v.thinking_frames);
        io.fields(v.search_min, v.search_max);
        io.fields(v.versus_depth);
    } else if constexpr (std::is_same_v<Value, GameSnapshot>) {
        io.fields(v.rules, v.frame);
        io.enumeration(v.outcome);
        io.fields(v.players, v.round_id);
    } else if constexpr (std::is_same_v<Value, PlayerSnapshot>) {
        for (auto &cell : v.visible) {
            io.enumeration(cell);
        }
        io.fields(v.active, v.control, v.next);
        io.enumeration(v.phase);
        io.fields(v.piece_index, v.incoming, v.confirmed, v.chain, v.all_clear_bonus, v.lost, v.upper_known,
                  v.phase_remaining, v.pending_board, v.resolution_frame, v.attack_carry,
                  v.unconverted_points, v.drawn_frame, v.attacks_known, v.bonus_known, v.outgoing);
    } else if constexpr (std::is_same_v<Value, ControlState>) {
        io.fields(v.active, v.bounce_remaining, v.rotation_remaining, v.grace_used, v.support_crossings);
        io.enumeration(v.fall_motion);
        io.fields(v.quick_remaining, v.horizontal_direction, v.repeat_remaining, v.previous.buttons);
        io.enumeration(v.landing_cancel);
    } else if constexpr (std::is_same_v<Value, AttackCarry>) {
        io.fields(v.numerator, v.denominator);
    } else if constexpr (std::is_same_v<Value, AttackPulse>) {
        io.fields(v.frame, v.minimum, v.maximum, v.chain, v.score, v.countered);
    } else if constexpr (std::is_same_v<Value, Pair>) {
        io.enumeration(v.axis);
        io.enumeration(v.child);
    } else if constexpr (std::is_same_v<Value, ActivePair>) {
        io.fields(v.colors, v.x, v.y);
        io.enumeration(v.rotation);
        io.fields(v.offset);
    } else if constexpr (std::is_same_v<Value, Placement>) {
        io.fields(v.x);
        io.enumeration(v.rotation);
    } else if constexpr (std::is_same_v<Value, BotMetrics>) {
        io.fields(v.replans, v.divergences, v.nodes, v.elapsed_ms, v.completed_depth, v.finished, v.target);
        io.fields(v.search_budget_ms);
    } else if constexpr (std::is_same_v<Value, BotReply>) {
        io.fields(v.input.buttons, v.metrics);
    } else {
        static_assert(!sizeof(T), "Missing bot protocol field inventory");
    }
}

struct Writer {
    Encoder &e;

    template <class... T> void fields(const T &...v) { (field(v), ...); }

    template <class T> void enumeration(T v) { e.u32(unsigned(v)); }

    template <class T> void field(const T &v) {
        if constexpr (std::is_enum_v<T>) {
            enumeration(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            e.boolean(v);
        } else if constexpr (std::is_floating_point_v<T>) {
            e.real(v);
        } else if constexpr (std::is_integral_v<T> && sizeof(T) == 8) {
            e.u64(std::uint64_t(v));
        } else if constexpr (std::is_integral_v<T>) {
            e.u32(std::uint32_t(v));
        } else {
            field_inventory(*this, v);
        }
    }

    template <class T, std::size_t N> void field(const std::array<T, N> &v) {
        for (const auto &item : v) {
            field(item);
        }
    }

    template <class T> void field(const std::optional<T> &v) {
        e.boolean(bool(v));
        if (v) {
            field(*v);
        }
    }

    template <class T> void field(const std::vector<T> &v) {
        e.u32(std::uint32_t(v.size()));
        for (const auto &item : v) {
            field(item);
        }
    }
};

struct Reader {
    Decoder &d;

    template <class... T> void fields(T &...v) { (field(v), ...); }

    template <class T> void enumeration(T &v) { v = static_cast<T>(d.u32()); }

    template <class T> void field(T &v) {
        if constexpr (std::is_enum_v<T>) {
            enumeration(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            v = d.boolean();
        } else if constexpr (std::is_floating_point_v<T>) {
            v = d.real();
        } else if constexpr (std::is_integral_v<T> && sizeof(T) == 8) {
            v = T(d.u64());
        } else if constexpr (std::is_integral_v<T>) {
            v = T(d.u32());
        } else {
            field_inventory(*this, v);
        }
    }

    template <class T, std::size_t N> void field(std::array<T, N> &v) {
        for (auto &item : v) {
            field(item);
        }
    }

    template <class T> void field(std::vector<T> &v) {
        v.resize(d.u32());
        for (auto &item : v) {
            field(item);
        }
    }

    template <class T> void field(std::optional<T> &v) {
        v.reset();
        if (d.boolean()) {
            field(v.emplace());
        }
    }
};

template <class T> T decode(Decoder &d) {
    T value{};
    Reader{d}.field(value);
    return value;
}
} // namespace

void Encoder::u32(std::uint32_t v) {
    for (int i = 0; i < 4; i++) {
        data.push_back(std::uint8_t(v >> (8 * i)));
    }
}

void Encoder::u64(std::uint64_t v) {
    for (int i = 0; i < 8; i++) {
        data.push_back(std::uint8_t(v >> (8 * i)));
    }
}

std::uint32_t Decoder::u32() {
    assert(bytes_.size() - cursor_ >= 4);
    std::uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        v |= std::uint32_t(bytes_[cursor_]) << (8 * i);
        cursor_++;
    }

    return v;
}

std::uint64_t Decoder::u64() {
    auto lo = u32();
    return lo | (std::uint64_t(u32()) << 32);
}

double Decoder::real() {
    return std::bit_cast<double>(u64());
}

bool Decoder::boolean() {
    return u32() != 0;
}

void Encoder::options(const BotOptions &v) {
    Writer{*this}.field(v);
}

BotOptions Decoder::options() {
    return decode<BotOptions>(*this);
}

void Encoder::observation(const GameSnapshot &v) {
    Writer{*this}.field(v);
}

GameSnapshot Decoder::observation() {
    return decode<GameSnapshot>(*this);
}

void Encoder::reply(const BotReply &v) {
    Writer{*this}.field(v);
}

BotReply Decoder::reply() {
    return decode<BotReply>(*this);
}
} // namespace lemoni::selfplay
