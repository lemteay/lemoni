#pragma once
#include "types.hpp"
#include <algorithm>
#include <cassert>
#include <string_view>
#include <vector>

namespace lemoni {
inline constexpr int chain_power(int chain) {
    assert(chain >= 1);
    constexpr std::array<int, 5> early{0, 8, 16, 32, 64};
    return chain <= 5 ? early[chain - 1] : 96 + 32 * (std::min(chain, 24) - 6);
}

inline constexpr int group_bonus(int size) {
    if (size <= 4) {
        return 0;
    }
    return size >= 11 ? 10 : size - 3;
}

inline constexpr int color_bonus(int colors) {
    constexpr std::array<int, 6> values{0, 0, 3, 6, 12, 24};
    assert(colors >= 0 && colors <= 5);
    return values[colors];
}

inline constexpr int chain_score(int chain, int count, int colors, int group_bonus_sum) {
    return 10 * count * std::clamp(chain_power(chain) + color_bonus(colors) + group_bonus_sum, 1, 999);
}

void finish_clear_info(ClearInfo &info);

enum class MatchMode : std::uint8_t { Versus, Solo };

struct TimingConfig {
    std::uint32_t normal_speed = 2521; // ceil(65536/26)
    std::uint32_t soft_speed = 0x8000;
    int repeat_delay = 8;
    int repeat_interval = 2;
    int grace_frames = 43;
    int bounce_frames = 16;
    int rotation_frames = 8;    // Animation / lock-wait completion
    int quick_turn_frames = 20; // Window between blocked rotation attempts
    int max_support_crossings = 8;
    int vanish_frames = 10;
    int clear_wait_frames = 10;
    int next_frames = 12;         // Delay before the next controllable piece spawns.
    int chain_fall_per_cell = 1;
    int chain_bounce_frames = 16; // Additional landing pause awaiting confirmation.
    int clear_start_frames = 0;   // Delay before scoring a detected clear.
    int split_fall_adjustment = 0;
    int clear_check_frames = 0;
    int attack_delay_frames = 0;
    int garbage_chain_bounce_frames = 1;
    int counter_delay_frames = 0;
    bool operator==(const TimingConfig &) const = default;
};

struct RuleConfig {
    MatchMode mode = MatchMode::Versus;
    TimingConfig timing;
    int target_points = 70;
    int margin_frames = 96 * 60;
    int margin_interval = 16 * 60;
    int all_clear_points = 2100;
    int garbage_cap = 30;
    bool soft_drop_landing_bonus = false;
    bool operator==(const RuleConfig &) const = default;
};

struct EngineProfile {
    std::string_view name;
    RuleConfig rules;
    bool operator==(const EngineProfile &) const = default;
};

const EngineProfile *engine_profile(std::string_view name);
const EngineProfile *engine_profile(const RuleConfig &rules);
RuleConfig ppc_rules();

inline bool uses_soft_drop(const RuleConfig &config, InputFrame input) {
    return input.has(Down) && config.timing.normal_speed <= config.timing.soft_speed;
}

int target_points_at(const RuleConfig &config, std::uint64_t frame);

inline int split_fall_frames(int distance) {
    constexpr std::array<int, 14> frames{0, 19, 24, 28, 31, 34, 37, 40, 42, 44, 46, 48, 50, 52};
    assert(distance >= 0 && distance <= 13);
    return frames[distance];
}

inline int split_fall_frames(int distance, const RuleConfig &rules) {
    const int frames = split_fall_frames(distance);
    return distance ? std::max(0, frames + rules.timing.split_fall_adjustment) : 0;
}

int garbage_fall_frames(int destination_y, int column);
int garbage_landing_frames(int count);

inline int attack_target_points(const RuleConfig &r, std::uint64_t effect_frame) {
    // Convert at notice, before the scoring and attack delivery delays.
    const auto delay = std::uint64_t(r.timing.clear_start_frames + r.timing.attack_delay_frames);
    return target_points_at(r, effect_frame - std::min(effect_frame, delay));
}

ALWAYS_INLINE int chain_fall_frames(const RuleConfig &r, int distance, int colored_distance) {
    const int per_cell = r.timing.chain_fall_per_cell;
    const int colored = colored_distance ? colored_distance * per_cell + r.timing.chain_bounce_frames : 0;
    if (distance <= colored_distance) {
        return colored;
    }

    const int bounce = r.timing.garbage_chain_bounce_frames;
    return std::max(colored, distance * per_cell + bounce);
}

inline int chain_step_frames(int fall_frames, const RuleConfig &r, bool continues) {
    return r.timing.vanish_frames + r.timing.clear_wait_frames + fall_frames +
           (continues ? r.timing.clear_start_frames : r.timing.clear_check_frames);
}

struct AttackCarry {
    std::int64_t numerator{};
    std::int64_t denominator = 1;
    bool operator==(const AttackCarry &) const = default;
};

struct AttackPacket {
    std::uint64_t chain{};
    std::uint64_t order{};
    std::int64_t amount{};
    bool confirmed{};
    bool countered{};
    bool operator==(const AttackPacket &) const = default;
};

struct AttackQueue {
    std::vector<AttackPacket> packets;
    std::int64_t total(bool confirmed_only = false) const;
    std::int64_t offset(std::int64_t attack);
    void add(AttackPacket packet);
    void confirm(std::uint64_t chain);
    int take_confirmed(int cap);
    bool operator==(const AttackQueue &) const = default;
};
} // namespace lemoni
