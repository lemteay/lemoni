#include "movegen.hpp"
#include "search.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>

namespace lemoni {
namespace {
using SupplyProbabilityTable = std::array<std::array<double, 5>, visible_rows * width + 1>;

SupplyProbabilityTable build_supply_probability_table() {
    SupplyProbabilityTable values{};

    for (int capacity = 0; capacity <= visible_rows * width; capacity++) {
        auto &available = values[capacity];
        available.fill(1);
        constexpr double probability = 1.0 / 4;
        double term = std::pow(1 - probability, capacity), missing = 0;
        for (int need = 1; need <= 4; need++) {
            missing += term;
            available[need] = std::clamp(1 - missing, 0.0, 1.0);
            term *= std::max(0, capacity - need + 1) * probability / (need * (1 - probability));
        }
    }

    return values;
}

using EfficientScoreTable = std::array<std::int64_t, max_chains + 1>;

constexpr EfficientScoreTable build_efficient_score_table() {
    EfficientScoreTable scores{};
    for (int chain = 1; chain <= max_chains; chain++) {
        scores[chain] = scores[chain - 1] + chain_score(chain, 4, 1, 0);
    }
    return scores;
}

std::array<bool, width> potential_surface(const Board &board, const RuleConfig &rules,
                                          SpawnReachability *cache) {
    std::array<bool, width> reachable{};
    const ControlState spawn;
    if (!control_fits(board, spawn.active.x, spawn.active.y, spawn.active.rotation)) {
        return reachable;
    }

    const auto occupied = board.occupied_cols();
    const auto columns = cache ? cache->columns(occupied) : spawn_reachable_columns(occupied, rules);
    for (int x = 0; x < width; x++) {
        reachable[x] = columns & (1u << x);
    }

    return reachable;
}
} // namespace

double supply_probability(int capacity, int needed) {
    static const auto table = build_supply_probability_table();
    return table[capacity][needed];
}

std::int64_t efficient_score(int chains) {
    static constexpr auto table = build_efficient_score_table();
    return table[chains];
}

BoardFeatures board_features(const Board &board, const BoardData &data) {
    const auto shape = board.stable_features();
    assert(!shape.clearable);

    BoardFeatures result{.shape = shape};
    const auto heights = board.heights();
    int interior = 0;
    for (int x = 1; x < width - 1; x++) {
        interior = std::max(interior, heights[x]);
    }

    for (int x : {0, width - 1}) {
        const int deficit = std::max(0, interior - 1 - heights[x]);
        result.edge_deficit += deficit * deficit;
    }

    result.center = heights[2];
    result.garbage = int(std::count(data.begin(), data.end(), Cell::Garbage));

    return result;
}

namespace {
using ExtensionSupplyTable = std::array<std::array<std::array<double, 4>, 4>, cell_count + 1>;

constexpr ExtensionSupplyTable build_extension_supply_table() {
    ExtensionSupplyTable result{};

    std::array<std::array<double, 4>, 4> counts{};
    counts[0][0] = 1;

    for (int draws = 0; draws <= cell_count; draws++) {
        std::array<std::array<double, 4>, 4> suff{};
        for (int i = 3; i >= 1; i--) {
            for (int j = 3; j >= 1; j--) {
                suff[i][j] = counts[i][j] + (i < 3 ? suff[i + 1][j] : 0.0) + (j < 3 ? suff[i][j + 1] : 0.0) -
                             (i < 3 && j < 3 ? suff[i + 1][j + 1] : 0.0);
            }
        }

        auto &table = result[draws];
        for (int need = 1; need <= 3; need++) {
            for (int partner = 1; partner <= 3; partner++) {
                table[need][partner] = suff[need][partner];
            }
        }

        std::array<std::array<double, 4>, 4> next{};
        for (int have = 0; have <= 3; have++) {
            for (int other = 0; other <= 3; other++) {
                const auto chance = counts[have][other] / 4;
                next[std::min(3, have + 1)][other] += chance;
                next[have][std::min(3, other + 1)] += chance;
                next[have][other] += chance * 2;
            }
        }
        counts = next;
    }

    return result;
}
} // namespace

double extension_supply_probability(int capacity, int needed, int partner_needed) {
    static constexpr auto table = build_extension_supply_table();
    assert(needed >= 1 && needed <= 3 && partner_needed >= 1 && partner_needed <= 3);
    return table[std::clamp(capacity, 0, cell_count)][needed][partner_needed];
}

namespace {
struct Trigger {
    int x, color, cost, chains = 0;
    std::int64_t score = 0, four_cell_score = 0;
};

double fired_value(const ChainResult &chain, int cost, int depth, double available, double resource,
                   const PotentialParams &params) {
    const auto efficient = efficient_score(chain.chains);
    const auto &penalties = params.penalties;
    double adjusted_score = (chain.score - penalties.oversized * (chain.score - chain.four_cell_score) -
                             penalties.simultaneous * (chain.four_cell_score - efficient)) /
                            400.0;
    adjusted_score +=
        params.development_bonus * std::max(0.0, chain.chains * chain.chains - efficient / 400.0);

    if (chain.all_clear && params.all_clear_bonus > 0) {
        if (chain.chains >= 2) {
            adjusted_score += params.all_clear_bonus;
        } else if (cost <= 2) {
            adjusted_score += 0.35 * params.all_clear_bonus;
        }
    }

    return resource * std::sqrt(adjusted_score) * std::sqrt(1 - params.safety * (1 - available)) -
           params.cost_penalty * (cost - 1) - params.ignition_height_penalty * depth * depth;
}

struct ExtensionSearch {
    const Board &original;
    const std::array<int, width> &heights;
    const std::array<std::array<std::uint8_t, 6>, width> &primary_cost;
    // Bit x is column x.
    unsigned reachable;
    const Potential &best;
    int top;
    int capacity;
    double resource;
    const PotentialParams &params;

    double search(const Trigger &trigger, const Board &after, const std::array<int, width> &tail_heights,
                  int max_cost, double complex_weight = 1.0) const {
        double gain = 0;
        const int depth = std::max(0, top - (heights[trigger.x] + trigger.cost - 1) - 1);
        bool triggered_ready = false;
        Board triggered;

        auto ensure_triggered = [&] {
            if (!triggered_ready) {
                triggered = original;
                for (int n = 0; n < trigger.cost; n++) {
                    triggered.add_empty(trigger.x, heights[trigger.x] + n, Cell(trigger.color));
                }
                triggered_ready = true;
            }
        };

        bool step1_ready = false;
        Board step1_board;
        Step1State step1_info;
        std::array<int, width> step1_heights{};
        for (int c = 1; c <= 4; c++) {
            if (c == trigger.color) {
                continue;
            }

            const unsigned single_columns = after.single_cell_columns(Cell(c));
            // A one-cell partner can only go where a single cell completes a group.
            const unsigned candidates = max_cost == 1 ? single_columns : (1u << width) - 1;
            for (unsigned columns = reachable & candidates; columns; columns &= columns - 1) {
                const int x = std::countr_zero(columns);
                const int partner_height = heights[x] + (x == trigger.x ? trigger.cost : 0);
                int limit = std::min(x == trigger.x ? 1 : max_cost, visible_rows - partner_height);
                if (x != trigger.x && primary_cost[x][c]) {
                    limit = std::min(limit, int(primary_cost[x][c]) - 1);
                }
                if (limit <= 0 || (limit == 1 && !(single_columns >> x & 1))) {
                    continue;
                }

                int cost = 0;
                ChainResult chain;
                // After a one-chain trigger, a partner that stays out of the first clear lands on `after`.
                if (trigger.chains == 1 &&
                    (x != trigger.x || !original.needed(x, partner_height, Cell(c), 1))) {
                    int support = 0;
                    Mask reached{};
                    cost = after.needed(x, tail_heights[x], Cell(c), limit, &support, &reached);
                    if (!cost) {
                        continue;
                    }

                    chain = after.fire_probe(x, tail_heights[x], Cell(c), cost, support, reached, nullptr, 1,
                                             trigger.score, trigger.four_cell_score);
                } else if (x != trigger.x) {
                    cost = after.needed(x, tail_heights[x], Cell(c), limit);
                    if (!cost) {
                        continue;
                    }

                    if (!step1_ready) {
                        ensure_triggered();
                        step1_board = triggered;
                        step1_info = step1_board.step_once(1u << (trigger.color - 1), heights[trigger.x]);
                        step1_heights = step1_board.heights();
                        step1_ready = true;
                    }

                    auto board = step1_board;
                    for (int n = 0; n < cost; n++) {
                        board.add_empty(x, step1_heights[x] + n, Cell(c));
                    }
                    chain = board.resolve_chain(step1_info.colors | (1u << (c - 1)),
                                                std::min(step1_info.first_row, step1_heights[x]), 1,
                                                step1_info.score, step1_info.four_cell_score);
                } else {
                    cost = after.needed(x, tail_heights[x], Cell(c), limit);
                    if (!cost) {
                        continue;
                    }

                    ensure_triggered();
                    auto board = triggered;
                    for (int n = 0; n < cost; n++) {
                        board.add_empty(x, partner_height + n, Cell(c));
                    }
                    const unsigned step1_colors = (1u << (trigger.color - 1)) | (1u << (c - 1));
                    chain = board.resolve_chain(step1_colors, heights[trigger.x]);
                }

                if (chain.chains <= std::max(best.chains, trigger.chains) &&
                    !(chain.all_clear && params.all_clear_bonus > 0)) {
                    continue;
                }

                const int total_cost = trigger.cost + cost;
                const double available = extension_supply_probability(capacity, trigger.cost, cost);
                const double readiness =
                    std::clamp((params.remaining - 12.0) / (36.0 * total_cost), 0.0, 1.0);
                const double value =
                    std::max(0.0, fired_value(chain, total_cost, depth, available, resource, params));
                const double extra = readiness * readiness * value * value - best.value * best.value;

                gain = std::max(gain, (cost > 1 ? complex_weight : 1.0) * extra);
            }
        }

        return gain;
    }
};

Potential evaluate(const Board &original, const std::array<int, width> &heights, const RuleConfig &rules,
                   const PotentialParams &params) {
    const int top = *std::max_element(heights.begin(), heights.end());
    std::array<bool, width> reachable{};
    if (top <= visible_rows - 1) {
        reachable.fill(true);
    } else {
        reachable = potential_surface(original, rules, params.reachability);
    }

    int capacity = 0;
    unsigned reachable_columns = 0;
    for (int x = 0; x < width; x++) {
        if (reachable[x]) {
            capacity += std::max(0, visible_rows - heights[x]);
            reachable_columns |= 1u << x;
        }
    }
    capacity = std::min(capacity, 2 * std::max(0, (params.remaining - 12) / 36));
    const double resource = 1 + 0.2 * original.colored_count() / (width * visible_rows);

    Potential best;
    Board best_after;
    int best_x = -1, best_color = 0;
    bool best_all_clear = false;
    std::int64_t best_four_cell_score = 0;
    std::array<std::array<std::uint8_t, 6>, width> primary_cost{};

    struct SavedTrigger {
        Trigger trigger;
        Board after;
    };

    std::optional<std::array<SavedTrigger, width * 5>> single_triggers;
    if (params.probe_growth && params.all_clear_bonus > 0) {
        single_triggers.emplace();
    }
    int single_trigger_count = 0;

    const auto evaluate_probe = [&] [[gnu::always_inline]] (int x, int c, int cost, int support,
                                                            const Mask &reached) {
        Board board;
        const auto chain = original.fire_probe(x, heights[x], Cell(c), cost, support, reached,
                                               params.probe_growth ? &board : nullptr);
        if (single_triggers && chain.chains == 1 && !chain.all_clear) {
            (*single_triggers)[single_trigger_count] = {
                {x, c, cost, chain.chains, chain.score, chain.four_cell_score}, board};
            single_trigger_count++;
        }

        const double available = params.safety == 0 ? 1 : supply_probability(capacity, cost);
        const int depth = std::max(0, top - (heights[x] + cost - 1) - 1);
        const double value = fired_value(chain, cost, depth, available, resource, params);
        if (value < best.value) {
            return;
        }

        const auto efficient = efficient_score(chain.chains);
        const int extra = std::max(0, chain.colored_removed - 4 * chain.chains);
        const double waste = std::clamp(extra - double(chain.score - efficient) /
                                                    (10 * std::max(1, chain_power(chain.chains))),
                                        0.0, double(extra));
        if (value > best.value || (value == best.value && waste < best.waste)) {
            best = {value, waste, chain.chains, cost, chain.score};
            best.trigger_x = x;
            best.trigger_top = heights[x] + cost;
            if (params.probe_growth) {
                best_x = x;
                best_color = c;
                best_after = board;
                best_all_clear = chain.all_clear;
                best_four_cell_score = chain.four_cell_score;
            }
        }
    };

    for (int x = 0; x < width; x++) {
        if (!reachable[x]) {
            continue;
        }

        for (int c = 1; c <= 4; c++) {
            int support = 0;
            Mask reached{};
            const int cost = original.needed(x, heights[x], Cell(c), 3, &support, &reached);
            if (!cost) {
                continue;
            }

            primary_cost[x][c] = static_cast<std::uint8_t>(cost);
            evaluate_probe(x, c, cost, support, reached);
        }
    }

    if (params.probe_growth && best_x >= 0 && params.remaining > 12 && !best_all_clear) {
        const ExtensionSearch search{
            .original = original,
            .heights = heights,
            .primary_cost = primary_cost,
            .reachable = reachable_columns,
            .best = best,
            .top = top,
            .capacity = capacity,
            .resource = resource,
            .params = params,
        };
        const int max_ext_cost = params.growth_extension > 0 ? 2 : 1;
        auto eval_trigger = [&](const Trigger &trig, const Board &after) {
            const auto tail_heights = after.heights();
            return search.search(trig, after, tail_heights, max_ext_cost, params.growth_extension);
        };
        best.growth = eval_trigger(
            {best_x, best_color, best.cost, best.chains, best.score, best_four_cell_score}, best_after);

        if (single_triggers && best.chains <= 2) {
            for (int i = 0; i < single_trigger_count; i++) {
                const auto &[trigger, after] = (*single_triggers)[i];
                // The best trigger was already searched.
                if (trigger.x != best_x || trigger.color != best_color) {
                    best.growth = std::max(best.growth, eval_trigger(trigger, after));
                }
            }
        }
    }

    return best;
}

} // namespace

Potential chain_potential(const Board &board, const RuleConfig &rules, const PotentialParams &params) {
    return evaluate(board, board.heights(), rules, params);
}

const BoardWeights versus_weights{
    .connections = 92.43,
    .roughness = -49.67,
    .high_risk = -7.667,
    .singletons = -59.62,
    .flexibility = -94.29,
    .vertical = 30.98,
    .ignition_height = 0.04595,
    .development = 0.2616,
    .cost = 0.3053,
    .safety = 0.4361,
    .edge = 4.713,
    .growth = 0.4743,
    .clear_penalties = {0.6087, 0.006938},
    .all_clear_bonus = 3.514,
    .extension = 2.091,
    .potential = 18.24,
};

namespace {
constexpr double versus_safety = 0.635;
constexpr double versus_garbage_clear_bonus = 24.1;
constexpr double versus_opponent_development = 0.2903;
constexpr double versus_opponent_cost = 0.2486;
// Frames after our first fire by which the opponent is assumed to have built its counter.
constexpr double counter_window_frames = 786.8;
} // namespace

VersusOpponent Searcher::assess_versus_opponent(const BoardData &data, std::optional<Pair> pair,
                                                bool all_clear_bonus, std::uint64_t frame) const {
    const auto &rules = engine_.rules();
    const Board board(data);
    auto settled = board;
    settled.compact();
    resolve(settled);

    const auto potential = chain_potential(settled, rules,
                                           {.safety = versus_safety,
                                            .development_bonus = versus_opponent_development,
                                            .cost_penalty = versus_opponent_cost,
                                            .probe_growth = true,
                                            .growth_extension = 1.52});
    const double target = target_points_at(rules, frame);
    const double ac_points = all_clear_bonus ? double(rules.all_clear_points) : 0.0;

    VersusOpponent result;
    result.center = board.height(2);
    result.height_average = settled.height_average();
    result.colored = int(std::count_if(data.begin(), data.end(), colored));
    result.chains = potential.chains;
    result.reserve = (double(potential.score) + (potential.chains > 0 ? ac_points : 0.0)) / target;

    const double raw_developed =
        std::max(double(potential.score), 436.2 * (potential.value * potential.value + potential.growth));
    result.developed =
        (raw_developed + (all_clear_bonus ? ac_points + (raw_developed > 0 ? 0.0 : 51.46) : 0.0)) / target;
    result.initial_value = potential.value;

    if (pair) {
        for (int x = 0; x < width; x++) {
            for (int r = 0; r < 4; r++) {
                auto landed = settled;
                if (place(landed, *pair, {x, Rotation(r)})) {
                    const auto chain = resolve(landed);
                    const auto points =
                        chain.score + (chain.chains && all_clear_bonus ? rules.all_clear_points : 0);
                    result.ready = std::max(result.ready, double(points) / target);

                    if (!all_clear_bonus && chain.chains && chain.all_clear) {
                        result.developed =
                            std::max(result.developed, double(points + rules.all_clear_points) / target);
                    }
                    if (!chain.chains) {
                        const auto next = chain_potential(landed, rules,
                                                          {.safety = versus_safety,
                                                           .development_bonus = versus_opponent_development,
                                                           .cost_penalty = versus_opponent_cost});
                        const auto next_points =
                            next.score + (next.chains && all_clear_bonus ? rules.all_clear_points : 0);
                        result.developed = std::max(result.developed, double(next_points) / target);
                    }
                }
            }
        }
    }

    return result;
}

double Searcher::evaluate_versus(const State &state, const VersusContext &context) const {
    // Our shaping & potential
    const auto &rules = engine_.rules();
    const auto &terms =
        versus_terms_.get(state.board, [&] { return versus_board_.terms(state.board, 1800, 0); });
    const auto &board = terms.features;
    const auto &potential = terms.potential;
    const double shape = terms.value.shaping + 1.328 * board.shape.occupied -
                         18.17 * board.shape.center_risk - board.garbage * (1.328 + 58.12);
    const double latent = terms.value.potential / versus_weights.potential;

    // Attack information
    const auto &opponent = context.opponent;
    const auto &totals = context.totals;
    const double attack = double(std::min(totals.sent, totals.enemy_pending));
    const double target = target_points_at(rules, context.frame + state.frames);
    const bool long_fire = totals.longest_fire_frames >= 201;

    // Opponent's growth during our attack; a taller stack shortens every soft drop.
    const int growth =
        opponent.busy ? 0 : int(totals.offensive_frames / (192.9 + 6.469 * (6 - opponent.height_average)));
    const int supplied_chains = (opponent.colored + 2 * int(totals.offensive_frames / 44.54)) / 4;
    const int grown_chains =
        std::min({max_chains, opponent.chains + growth, std::max(opponent.chains, supplied_chains)});
    const double growth_attack =
        opponent.chains > 0 && growth > 0
            ? double(efficient_score(grown_chains) - efficient_score(opponent.chains)) / target
            : 0;
    const double development = opponent.busy ? 0 : std::clamp(totals.offensive_frames / 220.2, 0.0, 1.0);
    const double built = std::clamp(double(totals.offensive_frames) / counter_window_frames, 0.0, 1.0);

    // Opponent's reply on our attack
    const double room = long_fire ? std::clamp((50.8 - opponent.colored) / 12.46, 0.0, 1.0) : 0.0;
    const double typical =
        83840 * std::clamp(double(context.frame) / 1237, 0.0, 1.0) / target_points_at(rules, context.frame);
    const double estimate =
        std::lerp(counter_margin * (1 + 0.3401 * room) * opponent.counter, typical, 0.3295);
    const double counter = std::lerp(opponent.reserve, estimate, built);
    const double reply = std::max({opponent.ready, opponent.reserve + growth_attack,
                                   std::lerp(opponent.reserve, opponent.developed, development), counter});

    // Basic attack score & lethal threat
    const double net = std::max(0., attack - reply);
    double offense = 7.757 * std::min(attack, reply) + 9.682 * net;
    const double capacity = width * std::max(1, visible_rows - opponent.center);
    const double margin = opponent.center >= 10 && !opponent.chains ? 0 : 16.14;
    if (net > capacity + margin) {
        offense += 28960 + 33.07 * (net - capacity);
    } else if (!opponent.chains && opponent.center >= 10) {
        const double lethal_chance = std::clamp(net / width - (visible_rows - opponent.center - 1), 0.0, 1.0);
        offense += 12450 * lethal_chance;
    }

    // Midgame harassment & resource usage
    const double remaining = double(potential.score) / target;
    if (totals.fires && !long_fire) {
        if (attack >= 10.48 && net >= 6.49) {
            const double crush = std::clamp((net - 12.31) / 17.4, 0.0, 3.807);
            offense += 3313 * crush;
        }
        if (opponent.initial_value >= 4.363 && latent >= 0.6712 * opponent.initial_value &&
            attack > opponent.ready + 2.71) {
            const double pressure = std::min(11.6, attack - opponent.ready);
            offense += 367 * std::min(1.0, pressure / 8.467) + pressure * (12.97 + opponent.center * 4.355);
        }
        // A quick attack the opponent cannot offset at once forces its main chain, which our remaining
        // chain can then outgun. On a crowded board the garbage also leaves it little room.
        if (attack > opponent.ready && !opponent.busy) {
            const double edge = remaining - std::max(0.0, reply - attack);
            const double crowded = std::clamp((opponent.colored - 11.03) / 33.29, 0.0, 1.0);
            offense +=
                (66.87 * std::clamp(edge / 11.97, 0.0, 1.0) + 158.4 * crowded) * std::min(attack, 22.28);
        }
    } else if (long_fire && attack > 0 && !opponent.busy) {
        offense -= 0.8013 * std::max(0.0, reply - attack - remaining);
    }

    // Defense
    const double expected =
        double(context.incoming + std::max<std::int64_t>(0, context.future_incoming - totals.enemy_pending));
    const double ac_threat = !opponent.busy && opponent.chains <= 2
                                 ? std::max(opponent.ready >= 22.07 ? opponent.ready : 0.0,
                                            opponent.reserve >= 36.2 ? 0.8831 * opponent.reserve : 0.0)
                                 : 0.0;
    const double own_ready = double(potential.score) / target_points_at(rules, context.frame);
    const double defense = 16.96 * totals.cancelled - 42.09 * totals.received - 0.0762 * context.incoming -
                           1.074 * std::max(0.0, expected - own_ready) -
                           1.042 * std::max(0.0, ac_threat - own_ready - double(totals.sent));

    const double danger = std::max({expected, board.center >= 12 ? opponent.ready : 0.0, ac_threat});
    const int extra_cost = std::max(0, potential.cost - 1);
    const double readiness = std::clamp((danger - 2.945) / 3.582, 0.0, 2.0) *
                             (93.96 + 6.414 * std::max(0.0, board.center - 2.946)) * extra_cost * extra_cost;

    // All clear bonus
    const double own_garbage = double(potential.score + rules.all_clear_points) / target;
    const double ac_built =
        opponent.busy ? 0.0 : std::clamp(double(state.frames) / counter_window_frames, 0.0, 1.0);
    const double opp_garbage =
        std::max(opponent.ready, std::lerp(opponent.developed, counter_margin * opponent.counter, ac_built));
    const double time_factor =
        totals.all_clear_found ? 1.0 : std::clamp(1.0 - (double(state.frames) - 104.4) / 233.1, 0.0, 1.0);
    const double advantage_factor = std::clamp((own_garbage + 20.92 - opp_garbage) / 35.72, 0.0, 1.0);
    const double ac_bonus = totals.all_clear_bonus ? 845.4 + 2315 * time_factor * advantage_factor : 0.0;

    return terms.value.potential + shape + offense + defense - 20.74 * totals.cleared +
           versus_garbage_clear_bonus * totals.garbage_cleared - readiness - 33.59 * context.split_frames -
           0.5722 * state.frames + ac_bonus + 27.23 * double(totals.simultaneous_points) / target -
           0.7273 * double(totals.reaction_frames);
}

SoloWeights solo_weights(int budget_frames) {
    const double progress = std::clamp((budget_frames / 60.0 - 12.0) / 22.0, 0.0, 1.0);
    const double duration = 1.0 - (1.0 - progress) * (1.0 - progress) * (1.0 - progress);

    return {
        .board =
            {
                .connections = -9.817 * duration + 38.48,
                .roughness = -5.844 * duration - 12.51,
                .high_risk = -15.56,
                .singletons = -21.48,
                .flexibility = -39.84 * duration - 25.8,
                .vertical = -21.09 * duration + 80.37,
                .ignition_height = 0.1867 * duration + 0.004188,
                .development = 0.3106,
                .cost = 0.2768 * duration + 0.1769,
                .safety = 0.6354 * (1 - 0.3104 * solo_slack(budget_frames)),
                .edge = 62.34 * duration + 0.1369,
                .growth = 0.924,
                .clear_penalties = {0.3336 * duration + 0.4546, 0.3946 * duration + 0.1799},
                .extension = 31.8 * duration + 5.11,
                .potential = 100,
            },
        .time = -2.783 * duration - 0.2101,
        .split = -8.791 * duration + 14.17,
        .banked_fraction = -0.3071 * duration + 0.3492,
        .endgame_fraction = -0.0459 * duration + 0.196,
    };
}

SoloEvaluator::SoloEvaluator(const RuleConfig &rules, const SoloContext &context, const SoloWeights &weights,
                             std::size_t entries)
    : time_weight_(weights.time), split_weight_(weights.split), potential_weight_(weights.board.potential),
      context_(context), endgame_denom_(weights.endgame_fraction * context.budget_frames),
      banked_base_(weights.banked_fraction), board_(rules, weights.board), cache_(entries) {}

double SoloEvaluator::evaluate(const State &state) {
    const auto &context = context_;
    assert(context.budget_frames >= 1 && context.budget_frames <= 3600);

    if (state.board[index(2, visible_rows - 1)] != Cell::Empty ||
        state.board[index(2, visible_rows)] != Cell::Empty) {
        return LOSS_VALUE;
    }

    const bool terminal = state.terminal || state.frames >= context.remaining_frames;
    const double banked = potential_weight_ * state.best_chain_score / 400.0;
    const double timing = time_weight_ * state.charged_frames - split_weight_ * state.split_frames;

    if (context.urgent && state.best_chain_score > 0) {
        return 100000000 + banked + timing;
    }
    if (terminal) {
        return banked + timing - (state.best_chain_score == 0 ? 100000000.0 : 0);
    }

    const auto remaining = int(std::clamp<std::int64_t>(context.remaining_frames - state.frames, 0, 3600));
    const double endgame = std::clamp(1.0 - remaining / endgame_denom_, 0.0, 1.0);
    int cache_remaining = remaining;
    if (endgame == 0 && remaining >= 228) {
        const int empty = visible_empty_cells(state.board);
        cache_remaining = -1 - std::min(empty, 2 * ((remaining - 12) / 36));
    }

    const auto &value = cache_.get({state.board, cache_remaining},
                                   [&] { return board_.terms(state.board, remaining, endgame).value; });
    return std::max(banked * std::lerp(banked_base_, 1.0, endgame), value.potential) + value.shaping + timing;
}

namespace {
// Columns beside the trigger that stay below its top leave room to keep extending the chain.
int extension_room(const std::array<int, width> &heights, int trigger_x, int top) {
    int room = 0;
    for (const int step : {-1, 1}) {
        for (int x = trigger_x + step; x >= 0 && x < width && heights[x] < top; x += step) {
            room += std::min(4, top - heights[x]);
        }
    }
    return room;
}
} // namespace

BoardTerms BoardEvaluator::terms(const BoardData &data, int remaining, double endgame) const {
    const double safety = std::lerp(weights_.safety, 1.0, endgame);
    const double ignition_height = weights_.ignition_height * (1.0 - endgame);
    const double development = weights_.development * (1.0 - endgame);
    const ClearPenalties penalties{weights_.clear_penalties.oversized * (1.0 - endgame),
                                   weights_.clear_penalties.simultaneous * (1.0 - endgame)};

    const Board bitboard(data);
    const auto board = board_features(bitboard, data);
    const auto potential = chain_potential(bitboard, rules_,
                                           {
                                               .remaining = remaining,
                                               .safety = safety,
                                               .ignition_height_penalty = ignition_height,
                                               .development_bonus = development,
                                               .cost_penalty = weights_.cost,
                                               .probe_growth = weights_.growth > 0 && endgame < 1,
                                               .penalties = penalties,
                                               .all_clear_bonus = weights_.all_clear_bonus * (1.0 - endgame),
                                               .reachability = &reachability_,
                                           });

    const double readiness = std::clamp((remaining - 12.0) / (36.0 * std::max(1, potential.cost)), 0.0, 1.0);
    const double latent = readiness * std::max(0.0, potential.value);
    const double shape =
        weights_.connections * board.shape.connections + weights_.roughness * board.shape.roughness +
        weights_.high_risk * board.shape.high_risk + weights_.singletons * board.shape.singletons;
    const double edge = weights_.edge * (1.0 - endgame);
    const int room =
        potential.chains
            ? std::min(extension_room(bitboard.heights(), potential.trigger_x, potential.trigger_top),
                       2 * std::max(0, (remaining - 12) / 36))
            : 0;
    const double shaping = shape + weights_.flexibility * potential.waste -
                           weights_.vertical * board.shape.vertical_triples - edge * board.edge_deficit +
                           weights_.extension * (1.0 - endgame) * room;

    return {{weights_.potential * (latent * latent + (1.0 - endgame) * (weights_.growth * potential.growth)),
             (1.0 - 0.6432 * endgame) * shaping},
            potential,
            board};
}
} // namespace lemoni
