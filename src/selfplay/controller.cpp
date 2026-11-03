#include "controller.hpp"
#include "movegen.hpp"
#include "search_timing.hpp"

namespace lemoni::selfplay {
namespace {
bot::Options bot_options(const BotOptions &o) {
    return {.search_min = o.search_min,
            .search_max = o.search_max,
            .vs_beam_width = o.beam_width ? o.beam_width : bot::Options{}.vs_beam_width,
            .vs_depth = o.versus_depth ? std::size_t(o.versus_depth) : bot::Options{}.vs_depth,
            .solo_beam_width = o.beam_width ? o.beam_width : bot::Options{}.solo_beam_width,
            .solo_depth = std::size_t(o.solo_depth),
            .node_limit = o.node_limit};
}
} // namespace

BotController::BotController(int player, BotOptions options)
    : player_(player), options_(options), bot_(player, bot_options(options)) {}

void BotController::drop_plan() {
    planned_ = false;
    planned_position_.reset();
    target_.reset();
    route_.clear();
    route_index_ = 0;
}

bool BotController::observe_control(const GameSnapshot &o) {
    const auto &me = o.player(player_);
    bool changed = false;

    if (me.active) {
        const bool continuing = previous_observation_ && previous_observation_->player(player_).active &&
                                previous_observation_->player(player_).piece_index == me.piece_index &&
                                previous_observation_->frame + 1 == o.frame &&
                                previous_observation_->player(player_).phase == Phase::Control;
        if (continuing) {
            control_frame(GridBoard(previous_observation_->player(player_).visible), control_, o.rules,
                          previous_);
            changed = control_.active != *me.active;
        }

        assert(me.control);
        control_ = *me.control;
    }

    previous_observation_ = o;
    return changed;
}

void BotController::search(const GameSnapshot &o) {
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    const State state{.board = o.player(player_).visible};
    const Movegen generate{.rules = o.rules, .initial = control_};

    const SearchBudget budget{.deadline = engine_search_timing(state, generate, o.frame, options_.search_min,
                                                               options_.search_max, began)
                                              .deadline};
    metrics_.search_budget_ms = std::chrono::duration<double, std::milli>(budget.deadline - began).count();

    auto request = bot_.request(o);
    request.roots = generate.generate_accurate(state, control_.active.colors, 0);
    planned_position_ = request;
    const auto result = bot_.search(request, budget);

    // A lost position, or one with nowhere to place, concedes by dropping the pair at its spawn.
    if (!result.search.candidates.empty()) {
        const auto &candidate = result.search.candidates.front();
        target_ = candidate.eval > LOSS_VALUE ? candidate.placement : spawn_placement;
    } else {
        target_ = spawn_placement;
    }

    if (auto route = generate.route(state, control_.active.colors, *target_)) {
        route_ = std::move(*route);
        route_index_ = 0;
    } else {
        target_.reset();
    }

    planned_ = true;
    metrics_.replans++;
    metrics_.nodes = result.search.nodes;
    metrics_.completed_depth = int(result.search.completed_depth);
    metrics_.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
    metrics_.finished = true;
    metrics_.target = target_;
}

InputFrame BotController::tick(const GameSnapshot &observation) {
    const auto &o = observation;
    const auto &me = o.player(player_);
    const bool changed = observe_control(o);
    bot_.observe(o);

    if (o.outcome != Outcome::Playing || me.lost || me.phase != Phase::Control || !me.active) {
        drop_plan();
        waiting_since_.reset();
        previous_ = {};
        return previous_;
    }

    if (planned_ && plan_stale(*planned_position_, bot_.request(o), player_)) {
        drop_plan();
    }

    if (planned_ && target_ && (changed || route_index_ >= route_.size())) {
        metrics_.divergences++;
        drop_plan();
    }

    if (!planned_) {
        if (!waiting_since_) {
            waiting_since_ = o.frame;
        }
        if (o.frame - *waiting_since_ >= std::uint64_t(options_.thinking_frames)) {
            search(o);
            waiting_since_.reset();
        }
    }

    if (planned_ && route_index_ < route_.size()) {
        previous_ = route_[route_index_];
        route_index_++;
    } else {
        previous_ = {};
    }

    return previous_;
}
} // namespace lemoni::selfplay
