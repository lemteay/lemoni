#include "search_context.hpp"
#include "evaluate.hpp"

namespace lemoni {
namespace {
bool same_chain(const ChainForecast &a, const ChainForecast &b) {
    return a.chains == b.chains && a.confirms == b.confirms && a.final == b.final;
}

struct AttackRange {
    std::int64_t minimum{}, maximum{};
};

AttackRange attack_balance(const GameSnapshot &o, int player, const std::optional<AttackThreat> &threat) {
    const auto queued = o.player(player).incoming - o.player(opponent_of(player)).incoming;
    AttackRange result{queued, queued};

    if (threat) {
        for (const auto &pulse : threat->future) {
            result.minimum += pulse.minimum;
            result.maximum += pulse.maximum;
        }
    }

    return result;
}

bool expected_attack(const GameSnapshot &before, const GameSnapshot &after, int player,
                     const std::optional<AttackThreat> &before_threat,
                     const std::optional<AttackThreat> &after_threat, bool solo) {
    if (after_threat && (!before_threat || !same_chain(before_threat->chain, after_threat->chain))) {
        return false;
    }
    if (solo && before.player(player).incoming == after.player(player).incoming &&
        before.player(player).confirmed == after.player(player).confirmed &&
        after.player(opponent_of(player)).incoming < before.player(opponent_of(player)).incoming) {
        return true;
    }
    if (!before_threat) {
        return before.player(player).incoming == after.player(player).incoming &&
               before.player(player).confirmed == after.player(player).confirmed &&
               before.player(opponent_of(player)).incoming == after.player(opponent_of(player)).incoming;
    }

    // Announcing a forecast pulse transfers it into either side's garbage queue.
    const auto old = attack_balance(before, player, before_threat);
    const auto current = attack_balance(after, player, after_threat);
    if (old.maximum < current.minimum || current.maximum < old.minimum) {
        return false;
    }
    if (before.player(player).confirmed != after.player(player).confirmed) {
        return after.frame >= before_threat->chain.confirms &&
               after.player(player).confirmed >= before.player(player).confirmed;
    }

    return true;
}
} // namespace

bool plan_outdated(const GameSnapshot &a, const GameSnapshot &b, int player,
                   const std::optional<AttackThreat> &before_threat,
                   const std::optional<AttackThreat> &after_threat, bool solo) {
    const auto &before = a.player(player);
    const auto &after = b.player(player);
    return a.round_id != b.round_id || a.rules != b.rules || a.outcome != b.outcome ||
           snapshot_complete(a) != snapshot_complete(b) || before.piece_index != after.piece_index ||
           before.lost != after.lost || before.next != after.next ||
           before.all_clear_bonus != after.all_clear_bonus || bool(before.active) != bool(after.active) ||
           (before.active && before.active->colors != after.active->colors) ||
           (b.rules.mode == MatchMode::Versus &&
            !expected_attack(a, b, player, before_threat, after_threat, solo)) ||
           before.visible != after.visible || before.upper_known != after.upper_known;
}

VersusSearchContext versus_context(const Searcher &ai, const GameSnapshot &o, int player,
                                   const std::optional<AttackThreat> &threat, OpponentRead read) {
    const auto &me = o.player(player);
    const auto &enemy = o.player(opponent_of(player));
    VersusSearchContext context;
    auto &evaluation = context.evaluation;

    if (o.rules.timing == ppc_rules().timing) {
        // Native lock/check delays can consume the modeled NEXT wait before garbage is checked.
        context.garbage_check_margin_frames = o.rules.timing.next_frames;
    }

    evaluation.frame = o.frame;
    evaluation.incoming = me.incoming;
    context.confirmed = me.confirmed;
    context.carry = me.attack_carry.value_or(AttackCarry{});
    context.unconverted_points = me.unconverted_points.value_or(0);
    evaluation.totals.enemy_pending = enemy.incoming;
    evaluation.totals.all_clear_bonus = me.all_clear_bonus;

    const bool search = read == OpponentRead::Search;
    if (search) {
        std::optional<Pair> pair;
        if (enemy.active) {
            pair = enemy.active->colors;
        } else if (!enemy.next.empty()) {
            // Between pieces, the next pair is the one the opponent plays immediately.
            pair = enemy.next.front();
        }
        evaluation.opponent = ai.assess_versus_opponent(enemy.visible, pair, enemy.all_clear_bonus, o.frame);
    }
    evaluation.opponent.busy = bool(threat);

    // The opponent's best attack from its next pairs, measured in garbage. A held all-clear adds its bonus.
    const auto counter = [&](const BoardData &board, std::span<const Pair> pairs, bool all_clear) {
        const double points = ai.versus_counter(board, pairs);
        const double bonus =
            points > 0 && all_clear ? double(o.rules.all_clear_points) / counter_margin : 0.0;
        return (points + bonus) / target_points_at(o.rules, o.frame);
    };

    if (search && !threat) {
        std::vector<Pair> pairs;
        if (enemy.active) {
            pairs.push_back(enemy.active->colors);
        }
        pairs.insert(pairs.end(), enemy.next.begin(), enemy.next.end());
        evaluation.opponent.counter = counter(enemy.visible, pairs, enemy.all_clear_bonus);
    }

    if (threat) {
        if (search) {
            const bool after_all_clear = GridBoard(threat->chain.final).all_clear();
            context.opponent_after = ai.assess_versus_opponent(
                threat->chain.final, enemy.next.empty() ? std::nullopt : std::optional(enemy.next.front()),
                after_all_clear, o.frame);
            context.opponent_after->counter = counter(threat->chain.final, enemy.next, after_all_clear);
        }
        context.confirm_frame = std::int64_t(threat->chain.confirms) - std::int64_t(o.frame);
        for (const auto &pulse : threat->future) {
            context.future.push_back(
                {std::max<std::int64_t>(0, std::int64_t(pulse.frame) - std::int64_t(o.frame)), pulse.maximum,
                 pulse.countered});
            evaluation.future_incoming += pulse.maximum;
        }
    } else {
        // Untracked queued garbage is treated as confirmed.
        context.confirm_frame = 0;
    }

    return context;
}

namespace {
StrategyChain build_chain_observation(const AttackThreat &threat, bool own) {
    const auto &forecast = threat.chain;
    StrategyChain result{forecast.confirms, forecast.final, {}};
    for (const auto &pulse : threat.future) {
        result.future.push_back(
            {std::int64_t(pulse.frame), own ? pulse.minimum : pulse.maximum, pulse.countered});
    }
    return result;
}
} // namespace

bool use_solo_counter(const GameSnapshot &o, const AttackThreat &threat, int player) {
    if (o.frame >= threat.chain.confirms) {
        return false;
    }

    constexpr std::int64_t min_garbage = 36;
    const auto &me = o.player(player);
    const auto &opponent = o.player(opponent_of(player));
    const auto pending = me.incoming - me.confirmed;
    Potential opponent_potential;
    if (opponent.pending_board.has_value()) {
        opponent_potential = chain_potential(*opponent.pending_board, o.rules);
    }

    return (threat.chain.minimum + pending >= min_garbage) && opponent_potential.value < 7.233;
}

StrategyInput strategy_input(const GameSnapshot &o, int player) {
    StrategyInput input;
    if (!snapshot_complete(o)) {
        return input;
    }

    if (const auto own = snapshot_threat(o, player)) {
        input.own = build_chain_observation(*own, true);
    }
    if (const auto opponent = snapshot_threat(o, opponent_of(player))) {
        input.opponent = build_chain_observation(*opponent, false);
    }

    return input;
}
} // namespace lemoni
