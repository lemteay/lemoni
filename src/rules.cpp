#include "rules.hpp"
#include <algorithm>
#include <array>

namespace lemoni {
namespace {
constexpr auto ppc_profile =
    EngineProfile{"ppc",
                  {.mode = MatchMode::Versus,
                   .timing = {.normal_speed = 2560,
                              .soft_speed = 32768,
                              .repeat_delay = 10,
                              .repeat_interval = 2,
                              .grace_frames = 33,
                              .bounce_frames = 16,
                              .rotation_frames = 8,
                              .quick_turn_frames = 20,
                              .max_support_crossings = 8,
                              .vanish_frames = 31,
                              .clear_wait_frames = 0,
                              .next_frames = 10,
                              .chain_fall_per_cell = 2,
                              .chain_bounce_frames = 23,
                              .clear_start_frames = 24,
                              .counter_delay_frames = 24},
                   .target_points = 70,
                   .margin_frames = 5760,
                   .margin_interval = 960,
                   .all_clear_points = 2100,
                   .garbage_cap = 30}};

constexpr auto ppt2_profile = [] {
    auto profile = ppc_profile;
    profile.name = "ppt2";
    auto &timing = profile.rules.timing;
    timing.bounce_frames = 13;
    timing.clear_start_frames = 3;
    timing.vanish_frames = 43;
    timing.clear_wait_frames = 12;
    timing.chain_bounce_frames = 20;
    timing.next_frames = 9;
    timing.split_fall_adjustment = -7;
    timing.clear_check_frames = 3;
    timing.attack_delay_frames = 24;
    timing.garbage_chain_bounce_frames = 20;
    profile.rules.soft_drop_landing_bonus = true;
    return profile;
}();
constexpr std::array profiles{ppc_profile, ppt2_profile};
} // namespace

const EngineProfile *engine_profile(std::string_view name) {
    for (const auto &profile : profiles) {
        if (profile.name == name) {
            return &profile;
        }
    }
    return nullptr;
}

const EngineProfile *engine_profile(const RuleConfig &rules) {
    for (const auto &profile : profiles) {
        if (profile.rules == rules) {
            return &profile;
        }
    }
    return nullptr;
}

RuleConfig ppc_rules() {
    return ppc_profile.rules;
}

void finish_clear_info(ClearInfo &info) {
    std::sort(info.groups.begin(), info.groups.begin() + info.group_count,
              [](const Group &a, const Group &b) { return a.first < b.first; });

    unsigned colors = 0;
    for (int i = 0; i < info.group_count; i++) {
        const auto &g = info.groups[i];
        info.colored_count += g.size;
        info.group_bonus += group_bonus(g.size);
        colors |= 1u << static_cast<unsigned>(g.color);
    }

    info.color_count = std::popcount(colors);
}

int target_points_at(const RuleConfig &config, std::uint64_t frame) {
    const int current = config.target_points;
    if (config.margin_frames < 0 || frame < static_cast<std::uint64_t>(config.margin_frames)) {
        return current;
    }
    if (!frame) {
        return current;
    }

    constexpr std::array<int, 27> scales{192, 192, 128, 128, 96, 96, 64, 64, 48, 48, 32, 32, 24, 16,
                                         16,  16,  12,  8,   8,  8,  6,  6,  4,  4,  3,  3,  2};
    const auto step =
        std::min<std::uint64_t>(scales.size() - 1, (frame - config.margin_frames) / config.margin_interval);
    return std::max(1, current * scales[step] / 256);
}

int garbage_fall_frames(int destination_y, int column) {
    assert(destination_y >= 0 && destination_y < gravity_rows && column >= 0 && column < width);
    constexpr int frames[13][6] = {
        {60, 59, 64, 56, 62, 58}, {58, 57, 62, 54, 60, 56}, {56, 55, 60, 52, 58, 54},
        {54, 53, 57, 50, 56, 52}, {52, 51, 55, 48, 53, 49}, {50, 48, 53, 46, 51, 47},
        {47, 46, 50, 44, 49, 45}, {45, 44, 47, 42, 46, 42}, {42, 41, 44, 39, 43, 40},
        {39, 38, 41, 36, 40, 37}, {36, 35, 38, 33, 37, 34}, {32, 31, 34, 30, 33, 30},
        {28, 27, 29, 26, 28, 26}};
    return frames[destination_y][column];
}

int garbage_landing_frames(int count) {
    assert(count >= 0 && count <= 30);
    constexpr std::array<int, 31> shake{0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  5,  6,  8,  9,  11, 12,
                                        13, 14, 15, 16, 18, 19, 20, 21, 21, 22, 22, 24, 24, 25, 25};
    return shake[count];
}

std::int64_t AttackQueue::total(bool confirmed_only) const {
    std::int64_t total = 0;
    for (const auto &p : packets) {
        if (!confirmed_only || p.confirmed) {
            total += p.amount;
        }
    }
    return total;
}

std::int64_t AttackQueue::offset(std::int64_t attack) {
    assert(attack >= 0);
    for (auto it = packets.rbegin(); it != packets.rend() && attack; it++) {
        const auto used = std::min(attack, it->amount);
        attack -= used;
        it->amount -= used;
    }
    std::erase_if(packets, [](const auto &p) { return p.amount == 0; });
    return attack;
}

void AttackQueue::add(AttackPacket packet) {
    if (packet.amount > 0) {
        packets.push_back(packet);
    }
}

void AttackQueue::confirm(std::uint64_t chain) {
    for (auto &p : packets) {
        if (p.chain == chain) {
            p.confirmed = true;
        }
    }
}

int AttackQueue::take_confirmed(int cap) {
    assert(cap >= 0);

    int taken = 0;
    for (auto &p : packets) {
        if (p.confirmed) {
            const int amount = static_cast<int>(std::min<std::int64_t>(cap - taken, p.amount));
            p.amount -= amount;
            taken += amount;
            if (taken == cap) {
                break;
            }
        }
    }

    std::erase_if(packets, [](const auto &p) { return p.amount == 0; });
    return taken;
}
} // namespace lemoni
