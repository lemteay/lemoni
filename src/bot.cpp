#include "bot.hpp"
#include "movegen.hpp"
#include "search.hpp"
#include <algorithm>

namespace lemoni::bot {
namespace {
struct RemainingGarbage {
    std::int64_t total{}, confirmed{};
};

RemainingGarbage remaining_garbage(const GameSnapshot &o, int player, const StrategyChain &enemy,
                                   const std::optional<StrategyChain> &own) {
    std::array<std::int64_t, 2> pending{o.player(player).incoming, o.player(opponent_of(player)).incoming};
    auto confirmed = o.player(opponent_of(player)).confirmed;
    const std::array<std::span<const IncomingAttack>, 2> future{
        own ? std::span<const IncomingAttack>(own->future) : std::span<const IncomingAttack>{}, enemy.future};
    std::array<std::size_t, 2> at{};
    std::array<IncomingAttack, 2> returning{};
    const int delay = o.rules.timing.counter_delay_frames;

    while (at[0] < future[0].size() || at[1] < future[1].size() || returning[0].amount ||
           returning[1].amount) {
        auto frame = std::numeric_limits<std::int64_t>::max();
        for (int side = 0; side < 2; side++) {
            if (at[side] < future[side].size()) {
                frame = std::min(frame, future[side][at[side]].frame);
            }
            if (returning[side].amount) {
                frame = std::min(frame, returning[side].frame);
            }
        }
        if (frame > std::int64_t(enemy.finishes)) {
            break;
        }

        std::array<std::int64_t, 2> send{};
        std::array<bool, 2> countered{};
        for (int side = 0; side < 2; side++) {
            if (returning[side].amount && returning[side].frame == frame) {
                send[side] = returning[side].amount;
                returning[side] = {};
                countered[side] = true;
            }
            while (at[side] < future[side].size() && future[side][at[side]].frame == frame) {
                const auto &pulse = future[side][at[side]];
                at[side]++;
                send[side] += pulse.amount;
                countered[side] |= pulse.countered;
            }
        }

        const auto mutual = std::min(send[0], send[1]);
        for (int side = 0; side < 2; side++) {
            send[side] -= mutual;
            const auto cancelled = std::min(send[side], pending[side]);
            pending[side] -= cancelled;
            if (side == 1) {
                // Packet order is unknown; retain the lower bound on confirmed garbage.
                confirmed = std::max<std::int64_t>(0, confirmed - cancelled);
            }
            const auto surplus = send[side] - cancelled;
            if (delay && cancelled && surplus && !countered[side]) {
                returning[side] = {frame + delay, surplus, true};
            } else {
                pending[1 - side] += surplus;
            }
        }
    }

    if (own && own->finishes <= enemy.finishes) {
        confirmed = pending[1];
    }

    return {pending[1], confirmed};
}

bool player_overwhelmed(const GameSnapshot &o, int player, const std::optional<StrategyChain> &chain,
                        const std::optional<StrategyChain> &attacker_chain) {
    const auto &me = o.player(player);
    constexpr int limit = width * visible_rows;
    if (me.incoming < limit && !attacker_chain) {
        return false;
    }

    if (chain) {
        return remaining_garbage(o, opponent_of(player), *chain, attacker_chain).confirmed >= limit;
    }

    if (me.confirmed < limit || !me.active || !colored(me.active->colors.axis) ||
        !colored(me.active->colors.child) || (me.phase != Phase::Control && me.phase != Phase::LockWait)) {
        return false;
    }

    const Engine engine(o.rules);
    const State initial{.board = me.visible};
    const VersusProgress progress{.confirmed = me.confirmed,
                                  .carry = me.unconverted_points
                                               ? me.attack_carry.value_or(AttackCarry{})
                                               : me.attack_carry.value_or(AttackCarry{999999, 1000000}),
                                  .unconverted_points = me.unconverted_points.value_or(0),
                                  .totals = {.all_clear_bonus = me.all_clear_bonus}};

    for (int x = 0; x < width; x++) {
        for (int r = 0; r < 4; r++) {
            GridBoard landed(me.visible);
            const Placement placement{x, Rotation(r)};
            if (!place(landed, me.active->colors, placement)) {
                continue;
            }
            const auto move =
                engine.resolve_move(landed, placement, 1, 0, gravity_rows, ResolutionTiming::Exact);
            const auto turn =
                engine.simulate_versus_turn(initial, progress, move, me.active->colors, {.frame = o.frame});
            if (turn->versus.confirmed + turn->garbage < limit) {
                return false;
            }
        }
    }

    return true;
}

// An incomplete snapshot keeps only confirmed garbage and does not read the opponent.
VersusSearchContext request_versus(const Searcher &searcher, const PlanRequest &source, int player) {
    if (source.complete) {
        return versus_context(searcher, source.observation, player, source.threat);
    }

    auto o = source.observation;
    for (auto &p : o.players) {
        p.incoming = p.confirmed;
    }

    return versus_context(searcher, o, player, source.threat, OpponentRead::None);
}

// Whether the chosen move still leaves a full screen of confirmed garbage once both chains resolve.
bool hopeless(const Searcher &searcher, const PlanRequest &source, int player, const Result &search) {
    const auto &o = source.observation;
    if (o.rules.mode != MatchMode::Versus || !source.complete || search.candidates.empty()) {
        return false;
    }
    const auto &best = search.candidates.front();
    if (best.eval <= LOSS_VALUE || best.root_index >= source.roots.size()) {
        return false;
    }

    const auto &me = o.player(player);
    const auto context = versus_context(searcher, o, player, source.threat, OpponentRead::None);
    const State initial{.board = me.visible};
    const auto turn = Engine(o.rules).simulate_versus_turn(
        initial, searcher.initial_versus(initial, context).versus, source.roots[best.root_index],
        me.active->colors, context.timeline());
    return turn && turn->versus.confirmed + turn->garbage >= width * visible_rows;
}
} // namespace

bool plan_stale(const PlanRequest &planned, const PlanRequest &current, int player) {
    return (!planned.solo && current.solo) || (!planned.context.urgent && current.context.urgent) ||
           plan_outdated(planned.observation, current.observation, player, planned.threat, current.threat,
                         planned.solo);
}

Bot::Bot(int player, BotOptions options)
    : player_(player), options_(options), round_frames_(options.round_frames) {}

void Bot::reset() {
    reset_strategy();
}

void Bot::set_player(int player) {
    if (player == player_) {
        return;
    }
    reset();
    player_ = player;
}

void Bot::observe(const GameSnapshot &o) {
    if ((round_id_ && *round_id_ != o.round_id) || (last_frame_ && o.frame < *last_frame_) ||
        o.outcome != Outcome::Playing) {
        reset_strategy();
    }
    round_id_ = o.round_id;
    last_frame_ = o.frame;
    if (o.outcome != Outcome::Playing) {
        return;
    }

    if (solo(o) && !solo_since_) {
        const auto &me = o.player(player_);
        solo_since_ = me.active && me.phase == Phase::Control ? me.drawn_frame.value_or(o.frame) : o.frame;
    }

    observe_strategy(o, strategy_input(o, player_));
}

PlanRequest Bot::request(const GameSnapshot &o) const {
    const bool complete = snapshot_complete(o);
    const auto threat = complete && o.rules.mode == MatchMode::Versus
                            ? snapshot_threat(o, opponent_of(player_))
                            : std::nullopt;
    auto context = strategy_context(o.frame);
    auto deadline = solo(o) ? std::optional(chain_draw_deadline(o.frame)) : std::nullopt;

    if (!deadline && threat && use_solo_counter(o, *threat, player_)) {
        const auto remaining =
            std::clamp<std::int64_t>(std::int64_t(threat->chain.confirms) - std::int64_t(o.frame), 0, 3600);
        context = {.budget_frames = int(remaining), .remaining_frames = int(remaining)};
        deadline = o.frame + context.remaining_frames;
    }

    return {.observation = o,
            .threat = threat,
            .solo = deadline.has_value(),
            .draw_deadline = deadline,
            .roots = {},
            .complete = complete,
            .context = context};
}

PlanResult Bot::search(const PlanRequest &source, const SearchBudget &budget) const {
    const auto &roots = source.roots;
    const auto &o = source.observation;
    assert(searchable(o, player_));
    const auto &me = o.player(player_);
    const SearchOptions defaults;
    const Searcher searcher(
        o.rules,
        {.beam_width = source.solo ? options_.solo_beam_width : options_.vs_beam_width,
         .max_depth = !source.complete ? 1
                      : source.solo    ? options_.solo_depth
                                       : options_.vs_depth,
         .search_frames = options_.search_max,
         .node_limit = options_.node_limit,
         .scenario_start_width = source.solo ? defaults.scenario_start_width : options_.vs_start_width,
         .scenario_prefix_width = source.solo ? defaults.scenario_prefix_width : options_.vs_prefix_width,
         .max_rollout_samples = source.solo ? defaults.max_rollout_samples : options_.vs_max_rollouts});

    std::vector pairs{me.active->colors};
    const auto next = std::span<const Pair>(me.next).first(std::min(options_.next, me.next.size()));
    pairs.insert(pairs.end(), next.begin(), next.end());
    const Movegen moves{.rules = o.rules};
    const MoveGenerator generate = [&](const State &state, Pair pair, std::size_t depth) {
        return depth ? moves.generate(state, pair) : std::vector<Move>(roots.begin(), roots.end());
    };
    const auto &context = source.context;
    const State initial{.board = me.visible};

    auto search = source.solo ? search_solo_scenarios(searcher, initial, pairs, generate, context,
                                                      default_scenario_samples, budget)
                              : search_versus_scenarios(searcher, initial, pairs, generate,
                                                        request_versus(searcher, source, player_),
                                                        versus_scenario_samples, budget);
    // Losing, concede.
    if (!options_.solo && hopeless(searcher, source, player_, search)) {
        Candidate concession;
        concession.placement = spawn_placement;
        concession.eval = LOSS_VALUE;
        search.candidates = {concession};
    }
    return {std::move(search), source.draw_deadline};
}

void Bot::reset_strategy() {
    round_frames_ = options_.round_frames;
    pending_restart_ = false;
    opponent_overwhelmed_ = false;
    chain_start_.reset();
    last_frame_.reset();
    deadline_.reset();
    solo_since_.reset();
    chain_rounds_ = 0;
    round_id_.reset();
    solo_restart_.reset();
}

void Bot::observe_strategy(const GameSnapshot &o, const StrategyInput &input) {
    // Winning, enter solo mode to prevent further chains.
    if (o.rules.mode == MatchMode::Versus && !solo(o) && snapshot_complete(o) &&
        player_overwhelmed(o, opponent_of(player_), input.opponent, input.own)) {
        opponent_overwhelmed_ = true;
        solo_since_ = o.frame;
        round_frames_ = 32 * 60;
    }

    const auto &enemy = input.opponent;
    const bool practice = options_.solo || o.rules.mode == MatchMode::Solo;
    if (!solo(o)) {
        return;
    }

    const auto &me = o.player(player_);
    if (solo_restart_ && o.frame >= solo_restart_->finished &&
        (me.piece_index != solo_restart_->piece || me.phase == Phase::Prepare || me.phase == Phase::Control ||
         me.phase == Phase::Garbage || me.phase == Phase::GarbageBounce)) {
        pending_restart_ |= chain_start_.has_value();
        chain_start_.reset();
        solo_since_ = solo_restart_->finished;
        solo_restart_.reset();
        deadline_.reset();
    }

    start_chain(o);
    if (practice && enemy && remaining_garbage(o, player_, *enemy, input.own).total <= 72) {
        deadline_ = enemy->finishes;
    }
    if (practice && (me.chain == 0 || (me.chain == 1 && me.phase == Phase::Clear && !me.resolution_frame))) {
        if (const auto threat = snapshot_threat(o, player_)) {
            const auto &chain = threat->chain;
            if (chain.removed_cells > 24 && chain.removed_cells * 2 > chain.initial_cells) {
                solo_restart_ = SoloRestart{me.piece_index, chain.confirms};
            }
        }
    }
}

void Bot::start_chain(const GameSnapshot &o) {
    const auto &me = o.player(player_);
    if (solo(o) && me.phase == Phase::Control && me.active && !chain_start_) {
        chain_start_ = std::max(solo_since_.value_or(o.frame), me.drawn_frame.value_or(o.frame));
        if (pending_restart_) {
            chain_rounds_++;
            pending_restart_ = false;
        }
    }
}

std::optional<std::uint64_t> Bot::chain_deadline() const {
    return deadline_ ? deadline_ : chain_start_ ? std::optional(*chain_start_ + round_frames_) : std::nullopt;
}

int Bot::chain_remaining_frames(std::uint64_t frame) const {
    const auto until = chain_deadline();
    return until ? int(std::max<std::int64_t>(0, std::int64_t(*until) - std::int64_t(frame))) : round_frames_;
}

SoloContext Bot::strategy_context(std::uint64_t frame) const {
    const auto frames = chain_remaining_frames(frame);
    return {.budget_frames = round_frames_, .remaining_frames = std::max(1, frames), .urgent = frames == 0};
}
} // namespace lemoni::bot
