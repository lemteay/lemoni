#include "search.hpp"
#include "movegen.hpp"
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <iterator>
#include <numeric>
#include <type_traits>
#include <utility>

namespace lemoni {
namespace {
constexpr std::int64_t big_fire = 1216;

double solo_value_term(double value, double horizon_margin) {
    return 5.934 * horizon_margin * value;
}

double solo_rank(double score, double value, double horizon_margin) {
    return std::max(score, solo_value_term(value, horizon_margin)) + 0.6219 * value;
}

inline constexpr std::size_t no_step = std::numeric_limits<std::size_t>::max();

// Gosper's hack.
unsigned enumaerate_bits(unsigned mask) {
    if (!mask) {
        return ~0u;
    }
    const unsigned ripple = mask + (mask & -mask);
    return ripple | (((mask ^ ripple) >> 2) >> std::countr_zero(mask));
}

struct PrefixStep {
    Placement placement;
    std::size_t parent = no_step;
};

struct RootOutcome {
    std::int64_t score{};
    double value = -1e300;
    State leaf{};
    std::size_t value_path = no_step;
    std::size_t score_path = no_step;
};

template <class Position> struct ScenarioNode {
    Position state;
    double value{};
    std::size_t root{}, order{}, path = no_step;
};

template <class Position> struct ScenarioBranch {
    std::vector<ScenarioNode<Position>> beam;
    std::vector<RootOutcome> roots;
    std::size_t depth{};
    bool closed{};
};

constexpr auto better_node = [](const auto &a, const auto &b) {
    return a.value != b.value ? a.value > b.value : a.order < b.order;
};

template <class Node> void trim(std::vector<Node> &nodes, std::size_t width) {
    if (nodes.size() > width) {
        std::nth_element(nodes.begin(), nodes.begin() + width, nodes.end(), better_node);
        nodes.resize(width);
    }
    std::sort(nodes.begin(), nodes.end(), better_node);
}

template <class Node> void trim_roots(std::vector<Node> &nodes, std::size_t width, std::size_t roots) {
    if (nodes.size() <= width) {
        trim(nodes, width);
        return;
    }

    const auto missing = nodes.size();
    std::vector<std::size_t> best(roots, missing);
    for (std::size_t i = 0; i < nodes.size(); i++) {
        auto &saved = best[nodes[i].root];
        if (saved == missing || better_node(nodes[i], nodes[saved])) {
            saved = i;
        }
    }

    std::vector<bool> reserved(nodes.size());
    std::vector<Node> kept;
    kept.reserve(width);
    for (const auto i : best) {
        if (i != missing) {
            reserved[i] = true;
            kept.push_back(std::move(nodes[i]));
        }
    }
    assert(kept.size() <= width);

    std::size_t index = 0;
    std::erase_if(nodes, [&](const Node &) {
        const bool remove = reserved[index];
        index++;
        return remove;
    });

    trim(nodes, width - kept.size());
    kept.insert(kept.end(), std::make_move_iterator(nodes.begin()), std::make_move_iterator(nodes.end()));
    std::sort(kept.begin(), kept.end(), better_node);
    nodes = std::move(kept);
}

// Rank a prefix before hashing boards, expanding it if duplicates leave too few survivors.
template <class Node> void trim_unique(std::vector<Node> &nodes, std::size_t width) {
    if (!width || nodes.empty()) {
        nodes.clear();
        return;
    }

    width = std::min(width, nodes.size());
    std::vector<std::size_t> order(nodes.size());
    std::iota(order.begin(), order.end(), 0);
    const auto better = [&](std::size_t a, std::size_t b) { return better_node(nodes[a], nodes[b]); };

    struct Entry {
        std::uint64_t hash{};
        std::size_t index;
    };

    const auto capacity = std::bit_ceil(width * 2);
    std::vector<Entry> entries(capacity, {0, width});
    std::vector<Node> kept;
    kept.reserve(width);
    std::size_t first = 0, count = std::min(nodes.size(), width * 2);

    for (;;) {
        if (count < order.size()) {
            std::nth_element(order.begin() + first, order.begin() + count, order.end(), better);
        }
        std::sort(order.begin() + first, order.begin() + count, better);

        for (std::size_t i = first; i < count; i++) {
            auto &node = nodes[order[i]];
            const auto hash = board_data_hash(node.state.board);
            auto slot = hash & (capacity - 1);
            bool duplicate = false;

            for (;;) {
                auto &entry = entries[slot];
                if (entry.index == width) {
                    entry = {hash, kept.size()};
                    break;
                }
                if (entry.hash == hash && kept[entry.index].state.board == node.state.board) {
                    duplicate = true;
                    break;
                }
                slot = (slot + 1) & (capacity - 1);
            }

            if (!duplicate) {
                kept.push_back(std::move(node));
                if (kept.size() == width) {
                    nodes = std::move(kept);
                    return;
                }
            }
        }

        if (count == order.size()) {
            nodes = std::move(kept);
            return;
        }

        first = count;
        count = std::min(order.size(), count * 2);
    }
}

} // namespace

std::vector<std::vector<Pair>> make_patterned_queues(std::span<const Pair> known, std::size_t depth) {
    assert(depth >= known.size());

    std::array<int, 4> ring{};
    std::iota(ring.begin(), ring.end(), 0);
    std::vector<std::vector<Pair>> queues;

    for (int round = 0; round < 3; round++) {
        std::vector<Pair> matching;
        for (int i = 0; i < 2; i++) {
            const int a = ring[i], b = ring[3 - i];
            matching.push_back({Cell(std::min(a, b) + 1), Cell(std::max(a, b) + 1)});
        }

        for (std::size_t phase = 0; phase < matching.size(); phase++) {
            std::vector<Pair> queue(known.begin(), known.end());
            while (queue.size() < depth) {
                queue.push_back(matching[(queue.size() - known.size() + phase) % matching.size()]);
            }
            queues.push_back(std::move(queue));
        }

        std::rotate(ring.begin() + 1, ring.end() - 1, ring.end());
    }

    return queues;
}

std::vector<std::vector<Pair>> make_random_queues(std::span<const Pair> known, std::size_t depth,
                                                  std::size_t count, std::uint64_t seed) {
    SplitMix64 rng{seed};
    std::vector<std::vector<Pair>> queues(count, std::vector<Pair>(known.begin(), known.end()));

    for (auto &queue : queues) {
        while (queue.size() < depth) {
            queue.push_back({Cell(1 + rng.bounded(4)), Cell(1 + rng.bounded(4))});
        }
    }

    return queues;
}

std::size_t next_beam_width(std::size_t width, std::size_t limit, double cost, double remaining) {
    if (!width || width >= limit || cost <= 0 || remaining < cost * 1.758) {
        return 0;
    }
    // Assuming cost grows linearly with width.
    const auto next = std::size_t(width * std::min(double(limit) / width, 0.9 * remaining / cost));
    return std::min(limit, std::max(width + 1, next));
}

namespace {
template <class Context> class ScenarioSearcher {
    static constexpr bool Solo = std::is_same_v<Context, SoloContext>;
    static constexpr bool Versus = !Solo;

    using Clock = std::chrono::steady_clock;
    using Position = std::conditional_t<Solo, State, VersusState>;
    using Node = ScenarioNode<Position>;
    using Branch = ScenarioBranch<Position>;

    const Searcher &ai_;
    const State &initial_;
    std::span<const Pair> known_;
    const MoveGenerator &generate_;
    const Context &context_;
    std::size_t samples_;
    SearchLimits limits_;

    std::optional<SoloEvaluator> evaluator_;

    std::size_t prefix_size_{};
    std::vector<std::vector<Pair>> queues_;
    std::size_t base_samples_{};
    bool adaptive_{};
    std::optional<std::vector<Move>> root_moves_;
    std::vector<Candidate> candidates_;
    std::vector<PrefixStep> steps_;
    std::optional<Branch> saved_prefix_;
    std::size_t saved_width_{};
    double prefix_seconds_{};
    std::uint64_t prefix_nodes_{};
    std::vector<std::vector<RootOutcome>> outcomes_;

    std::uint64_t nodes_{};
    std::size_t passes_{};
    std::size_t completed_passes_{};

  public:
    ScenarioSearcher(const Searcher &ai, const State &initial, std::span<const Pair> known,
                     const MoveGenerator &generate, const Context &context, std::size_t samples,
                     const SearchBudget &budget)
        : ai_(ai), initial_(initial), known_(known), generate_(generate), context_(context),
          samples_(samples), limits_(ai.options(), budget, std::chrono::microseconds(250)) {
        if constexpr (Solo) {
            evaluator_.emplace(ai.engine().rules(), context_, ai.options().tt_entries);
        }
    }

    static const State &view(const Position &position) {
        if constexpr (Solo) {
            return position;
        } else {
            return position.position;
        }
    }

    std::optional<Position> advance(const Position &parent, const Move &move, Pair pair) const {
        if constexpr (Solo) {
            // Clamp to zero so expired remaining time acts as an immediate deadline rather than unlimited.
            return ai_.engine().advance_position(parent, move, std::max(0, context_.remaining_frames));
        } else {
            return ai_.advance_versus(parent, move, pair, context_);
        }
    }

    bool is_stopped() const { return limits_.interrupted(nodes_); }

    double trust(double per_pair, std::size_t depth) const {
        return depth < prefix_size_ ? 1.0 : std::pow(per_pair, double(depth - prefix_size_ + 1));
    }

    double evaluate_state(const Position &state) {
        if constexpr (Solo) {
            return evaluator_->evaluate(state);
        } else {
            return state.value;
        }
    }

    std::vector<Move> generate_moves(const State &state, Pair pair, std::size_t depth) {
        if (depth == 0) {
            if (!root_moves_) {
                root_moves_ = generate_(state, pair, depth);
            }
            return *root_moves_;
        }
        return generate_(state, pair, depth);
    }

    std::vector<Placement> sequence(std::size_t path) const {
        std::vector<Placement> result;
        for (auto at = path; at != no_step; at = steps_[at].parent) {
            result.push_back(steps_[at].placement);
        }
        std::ranges::reverse(result);
        return result;
    }

    bool expand_branch(const Branch &parent, Pair pair, std::size_t depth, Branch &child,
                       std::size_t layer_width) {
        child.roots = parent.roots;
        if constexpr (Versus) {
            for (auto &root : child.roots) {
                root.value = -1e300;
            }
        }
        child.depth = depth + 1;
        child.beam.reserve(parent.beam.size() * width * 4);
        std::size_t order_offset = 0;
        double fire_trust = 1, value_trust = 1;
        if constexpr (Solo) {
            fire_trust = trust(ai_.options().scenario_fire_trust, depth);
            value_trust = trust(1.0 + 0.03819 * solo_slack(context_.budget_frames), depth);
        }
        // Beyond the known pairs, the path follows the best credited node.
        const auto credit_root = [&](std::size_t root, double credit, const State &leaf, std::size_t path) {
            auto &outcome = child.roots[root];
            if (credit > outcome.value) {
                outcome.value = credit;
                outcome.leaf = leaf;
                if (depth >= prefix_size_) {
                    outcome.value_path = path;
                }
            }
        };

        for (const auto &node : parent.beam) {
            if (is_stopped()) {
                return false;
            }
            // A terminal node is carried over unchanged and credits its own value.
            if (view(node.state).terminal) {
                auto saved = node;
                saved.order = order_offset;
                order_offset++;
                if constexpr (Versus) {
                    credit_root(saved.root, saved.value, view(saved.state), saved.path);
                }
                child.beam.push_back(std::move(saved));
                continue;
            }
            const auto moves = generate_moves(view(node.state), pair, depth);
            if (is_stopped()) {
                return false;
            }
            bool advanced = false;
            for (std::size_t i = 0; i < moves.size(); i++) {
                if (is_stopped()) {
                    return false;
                }
                const auto &move = moves[i];
                const auto root = depth == 0 ? child.roots.size() : node.root;
                auto successor = advance(node.state, move, pair);
                if (!successor) {
                    if (is_stopped()) {
                        return false;
                    }
                    continue;
                }
                advanced = true;
                auto position = std::move(*successor);
                const double value = evaluate_state(position);
                nodes_++;
                auto path = node.path;
                if (depth < prefix_size_) {
                    path = steps_.size();
                    steps_.push_back({move.placement, node.path});
                }
                // At depth 0 the move becomes a root candidate with its own credit slot.
                if (depth == 0) {
                    if (child.roots.size() == candidates_.size()) {
                        candidates_.push_back({move.placement, i, view(position)});
                    }
                    child.roots.push_back({initial_.best_chain_score, -1e300, view(position), path, path});
                }
                const auto score = view(position).score - view(node.state).score;
                if constexpr (Solo) {
                    // A big, urgent or last-minute fire that leaves the spawn open becomes a trusted score.
                    const auto &board = view(position).board;
                    if ((score >= big_fire || context_.urgent ||
                         context_.remaining_frames - node.state.frames <= 407) &&
                        board[index(2, visible_rows - 1)] == Cell::Empty &&
                        board[index(2, visible_rows)] == Cell::Empty) {
                        const auto trusted = std::int64_t(double(score) * fire_trust);
                        auto &outcome = child.roots[root];
                        if (trusted > outcome.score) {
                            outcome.score = trusted;
                            outcome.score_path = path;
                        }
                    }
                }
                // Eval credit: the best eval of the root, discounted by depth trust in solo.
                double credit = value;
                if constexpr (Solo) {
                    const double factor = value_trust;
                    credit = value > 0 ? value * factor : value / factor;
                }
                credit_root(root, credit, view(position), path);
                // In solo, stop extending once a big chain is ignited; otherwise keep extending.
                if (Versus || score < big_fire) {
                    child.beam.push_back({std::move(position), value, root, order_offset + i, path});
                }
            }
            // A node with no legal move is a lost terminal node.
            if constexpr (Versus) {
                if (!advanced && depth > 0) {
                    auto lost = node;
                    lost.state.position.terminal = true;
                    lost.state.value = lost.value = LOSS_VALUE;
                    lost.order = order_offset;
                    credit_root(lost.root, lost.value, view(lost.state), lost.path);
                    child.beam.push_back(std::move(lost));
                }
            }
            order_offset += moves.size();
        }

        if constexpr (Solo) {
            trim_unique(child.beam, layer_width);
        } else if (depth >= prefix_size_) {
            trim_roots(child.beam, layer_width, child.roots.size());
        } else {
            trim(child.beam, layer_width);
        }
        // Within the known pairs, the path follows the best surviving node. The beam is sorted best first,
        // so each root's best node writes last.
        if (depth < prefix_size_) {
            for (auto node = child.beam.rbegin(); node != child.beam.rend(); node++) {
                child.roots[node->root].value_path = node->path;
            }
        }

        child.closed =
            child.beam.empty() || std::all_of(child.beam.begin(), child.beam.end(),
                                              [](const Node &node) { return view(node.state).terminal; });
        return true;
    }

    void remember(std::size_t rollout, const std::vector<RootOutcome> &roots, bool record) {
        auto &remembered = outcomes_[rollout];
        if (remembered.empty()) {
            if (record) {
                remembered = roots;
            }
            return;
        }

        for (std::size_t r = 0; r < roots.size(); r++) {
            if (roots[r].score > remembered[r].score) {
                remembered[r].score = roots[r].score;
                remembered[r].score_path = roots[r].score_path;
            }
            if (roots[r].value > remembered[r].value) {
                remembered[r].value = roots[r].value;
                remembered[r].leaf = roots[r].leaf;
                remembered[r].value_path = roots[r].value_path;
            }
        }
    }

    std::pair<Result, ScenarioStats> run_pass(std::size_t beam_width, std::size_t first, std::size_t last) {
        Result result;
        ScenarioStats progress;
        Branch prefix;
        const auto known_width =
            adaptive_ ? std::max(beam_width,
                                 std::min(ai_.options().beam_width, ai_.options().scenario_prefix_width))
                      : beam_width;
        if constexpr (Solo) {
            prefix.beam.push_back({initial_});
        } else {
            prefix.beam.push_back({ai_.initial_versus(initial_, context_)});
        }
        // Expand the known pieces once and reuse the cached prefix afterwards.
        if (saved_prefix_ && saved_width_ == known_width) {
            prefix = *saved_prefix_;
        } else {
            const auto prefix_began = Clock::now();
            const auto prefix_nodes = nodes_;
            for (std::size_t d = 0; d < prefix_size_; d++) {
                Branch next;
                if (!expand_branch(prefix, known_[d], d, next, known_width)) {
                    if (d == 0) {
                        candidates_.clear();
                        return {std::move(result), progress};
                    }
                    break;
                }
                prefix = std::move(next);
                if (prefix.closed) {
                    break;
                }
            }
            prefix_seconds_ += std::chrono::duration<double>(Clock::now() - prefix_began).count();
            prefix_nodes_ += nodes_ - prefix_nodes;
            if (prefix.depth == prefix_size_ || prefix.closed) {
                saved_prefix_ = prefix;
                saved_width_ = known_width;
            }
        }
        if (prefix.roots.empty()) {
            return {std::move(result), progress};
        }
        result.completed_depth = prefix.depth;
        result.candidates = candidates_;
        if (prefix.beam.size() > beam_width) {
            prefix.beam.resize(beam_width);
        }

        // Expand every rollout of the unknown queue from the shared prefix.
        std::vector<Branch> branches(last - first, prefix);
        std::vector<Branch> next(branches.size());
        for (std::size_t d = prefix_size_;
             prefix.depth == prefix_size_ && d < ai_.options().max_depth && !prefix.closed; d++) {
            bool complete = true;
            for (std::size_t s = 0; s < branches.size(); s++) {
                auto &child = next[s];
                if (branches[s].closed) {
                    child = branches[s];
                } else {
                    child.beam.clear();
                    if (!expand_branch(branches[s], queues_[first + s][d], d, child, beam_width)) {
                        complete = false;
                        break;
                    }
                }
            }
            if (!complete) {
                break;
            }
            branches.swap(next);
            if (std::all_of(branches.begin(), branches.end(), [](const Branch &b) { return b.closed; })) {
                break;
            }
        }

        // Record the rollouts that count for ranking.
        std::vector<const std::vector<RootOutcome> *> recorded;
        std::size_t done = first;
        progress.min_depth = ai_.options().max_depth;
        for (std::size_t s = 0; s < branches.size(); s++) {
            const auto &branch = branches[s];
            const bool complete = branch.closed || branch.depth == ai_.options().max_depth;
            progress.min_depth = std::min(progress.min_depth, branch.depth);
            progress.max_depth = std::max(progress.max_depth, branch.depth);
            progress.closed_rollouts += branch.closed;
            done += complete;
            // Base rollouts stop at the same depth together, so even an interrupted round ranks them fairly;
            // an added rollout counts only once finished.
            if (Solo || first >= base_samples_) {
                remember(first + s, branch.roots, complete || first < base_samples_);
            } else {
                // Versus ranks base rollouts by the latest pass alone.
                outcomes_[first + s] = branch.roots;
            }
        }
        for (std::size_t s = 0; s < last; s++) {
            if (!outcomes_[s].empty()) {
                recorded.push_back(&outcomes_[s]);
            }
        }
        progress.rollouts = last;
        progress.completed_rollouts = done;

        std::vector<double> ties(result.candidates.size());
        double horizon_margin = 0;
        if constexpr (Solo) {
            const int empty_cells = int(std::count(
                initial_.board.begin(), initial_.board.begin() + width * visible_rows, Cell::Empty));
            const double effective_remaining =
                std::min(double(context_.remaining_frames), 18.0 * double(empty_cells));
            const double horizon_frames = 25.59 * double(ai_.options().max_depth);
            horizon_margin =
                context_.urgent ? 0.0 : std::clamp((effective_remaining - horizon_frames) / 153.0, 0.0, 1.0);
        }

        // Score each root as the mean of the ranking rule over the recorded rollouts. Sum before dividing so
        // rollouts that all lose keep exactly LOSS_VALUE.
        const double count = std::max(1.0, double(recorded.size()));
        std::vector<double> best_rollout_rank(result.candidates.size(),
                                              -std::numeric_limits<double>::infinity());
        std::vector<std::size_t> best_path(result.candidates.size(), no_step);
        for (const auto *outcome : recorded) {
            for (std::size_t r = 0; r < result.candidates.size(); r++) {
                auto &candidate = result.candidates[r];
                const auto &root = (*outcome)[r];
                candidate.state = root.leaf;
                const double score = double(root.score);
                const double value = root.value;
                const double rank = Solo ? solo_rank(score, value, horizon_margin) : value;
                candidate.fire += score;
                candidate.eval += value;
                candidate.rank += rank;
                ties[r] += value;
                if (rank > best_rollout_rank[r]) {
                    best_rollout_rank[r] = rank;
                    const bool by_score = Solo && root.score > initial_.best_chain_score &&
                                          score > solo_value_term(value, horizon_margin);
                    best_path[r] = by_score ? root.score_path : root.value_path;
                }
            }
        }
        for (std::size_t r = 0; r < result.candidates.size(); r++) {
            auto &candidate = result.candidates[r];
            candidate.fire /= count;
            candidate.eval /= count;
            candidate.rank /= count;
            candidate.sequence = sequence(best_path[r]);
        }
        result.rollout_depth = progress.min_depth - result.completed_depth;
        result.rollout_samples = recorded.size();

        // Versus ranks only the roots that survived the known-pieces prefix; solo ranks all of them.
        std::vector<bool> eligible(result.candidates.size(), Solo);
        if constexpr (Versus) {
            for (const auto &node : prefix.beam) {
                eligible[node.root] = true;
            }
        }
        std::vector<std::size_t> order;
        for (std::size_t r = 0; r < eligible.size(); r++) {
            if (eligible[r]) {
                order.push_back(r);
            }
        }

        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const auto &x = result.candidates[a], &y = result.candidates[b];
            return x.rank != y.rank ? x.rank > y.rank : ties[a] > ties[b];
        });
        auto candidates = std::move(result.candidates);
        for (const auto i : order) {
            result.candidates.push_back(std::move(candidates[i]));
        }

        return {std::move(result), progress};
    }

    Result finish(Result result) const {
        result.nodes = nodes_;
        return limits_.finish(std::move(result));
    }

    void report_pass(const Result &result) const {
        if (limits_.budget().on_pass) {
            limits_.budget().on_pass(finish(result));
        }
    }

    Result search() {
        if (known_.empty() || initial_.terminal || is_stopped()) {
            return finish({});
        }

        prefix_size_ = std::min(known_.size(), ai_.options().max_depth);
        queues_ = make_patterned_queues(known_.first(prefix_size_), ai_.options().max_depth);
        if (samples_ < queues_.size()) {
            std::vector<std::vector<Pair>> selected;
            selected.reserve(samples_);
            for (std::size_t i = 0; i < samples_; i++) {
                selected.push_back(std::move(queues_[i * queues_.size() / samples_]));
            }
            queues_ = std::move(selected);
        }

        // Use random pairs for rollouts beyond balanced ones, and for additional rollouts when time remains.
        base_samples_ = std::max(queues_.size(), samples_);
        const auto max_samples =
            limits_.timed() ? std::max(base_samples_, ai_.options().max_rollout_samples) : base_samples_;
        if (queues_.size() < max_samples) {
            const auto extra = make_random_queues(known_.first(prefix_size_), ai_.options().max_depth,
                                                  max_samples - queues_.size(), state_hash(initial_));
            queues_.insert(queues_.end(), extra.begin(), extra.end());
        }

        const bool node_budget =
            Versus && ai_.options().node_limit != std::numeric_limits<std::uint64_t>::max();
        adaptive_ = limits_.timed() || node_budget;
        outcomes_.resize(queues_.size());

        Result result;
        ScenarioStats stats;
        auto beam_width = adaptive_ ? std::min(ai_.options().scenario_start_width, ai_.options().beam_width)
                                    : ai_.options().beam_width;
        double sample_seconds = 0;
        bool full = false;

        for (;;) {
            const auto started = Clock::now();
            const auto previous_nodes = nodes_;
            const auto previous_prefix_nodes = prefix_nodes_;
            const auto previous_prefix_seconds = prefix_seconds_;
            auto [trial, progress] = run_pass(beam_width, 0, base_samples_);
            passes_++;

            const bool complete = progress.rollouts && progress.completed_rollouts == progress.rollouts;
            if (complete || result.candidates.empty()) {
                result = std::move(trial);
                stats = progress;
                stats.beam_width = beam_width;
            } else if (Solo && !trial.candidates.empty()) {
                result.candidates = std::move(trial.candidates);
            }
            completed_passes_ += complete;

            const auto now = Clock::now();
            if (complete) {
                sample_seconds = std::chrono::duration<double>(now - started).count() -
                                 (prefix_seconds_ - previous_prefix_seconds);
                sample_seconds /= base_samples_;
                report_pass(result);
            }
            full = adaptive_ && complete && beam_width == ai_.options().beam_width;
            if (!adaptive_ || !complete || beam_width == ai_.options().beam_width || is_stopped()) {
                break;
            }

            const bool node_only = !limits_.timed();
            const double cost =
                node_only ? double(std::max<std::uint64_t>(1, nodes_ - previous_nodes -
                                                                  (prefix_nodes_ - previous_prefix_nodes)))
                          : std::max(1e-9, std::chrono::duration<double>(now - started).count() -
                                               (prefix_seconds_ - previous_prefix_seconds));
            const double remaining =
                node_only ? double(ai_.options().node_limit - nodes_)
                          : std::chrono::duration<double>(limits_.budget().deadline - now).count();
            const auto next = next_beam_width(beam_width, ai_.options().beam_width, cost, remaining);
            if (!next) {
                break;
            }
            beam_width = next;
        }

        // Spend what remains on more rollouts, each estimated to cost as much as the last.
        double cost = sample_seconds;
        for (std::size_t samples = base_samples_; full && samples < queues_.size() && !is_stopped();
             samples++) {
            const auto started = Clock::now();
            if (std::chrono::duration<double>(limits_.budget().deadline - started).count() < cost) {
                break;
            }
            auto [trial, progress] = run_pass(beam_width, samples, samples + 1);
            passes_++;
            result.candidates = std::move(trial.candidates);
            if (progress.completed_rollouts != samples + 1) {
                break;
            }
            completed_passes_++;
            result.rollout_samples = trial.rollout_samples;
            stats.rollouts = progress.rollouts;
            stats.completed_rollouts = progress.completed_rollouts;
            stats.closed_rollouts += progress.closed_rollouts;
            stats.min_depth = std::min(stats.min_depth, progress.min_depth);
            stats.max_depth = std::max(stats.max_depth, progress.max_depth);
            cost = std::chrono::duration<double>(Clock::now() - started).count();
            report_pass(result);
        }

        stats.passes = passes_;
        stats.completed_passes = completed_passes_;
        if constexpr (Solo) {
            stats.board_cache = evaluator_->stats();
        }
        result.scenarios = stats;

        return finish(std::move(result));
    }
};

} // namespace

Result search_solo_scenarios(const Searcher &ai, const State &initial, std::span<const Pair> known,
                             const MoveGenerator &generate, const SoloContext &context, std::size_t samples,
                             const SearchBudget &budget) {
    ScenarioSearcher searcher(ai, initial, known, generate, context, samples, budget);
    return searcher.search();
}

Result search_versus_scenarios(const Searcher &ai, const State &initial, std::span<const Pair> known,
                               const MoveGenerator &generate, const VersusSearchContext &context,
                               std::size_t samples, const SearchBudget &budget) {
    ScenarioSearcher searcher(ai, initial, known, generate, context, samples, budget);
    return searcher.search();
}

SearchLimits::SearchLimits(const SearchOptions &options, const SearchBudget &budget, Clock::duration margin)
    : began_(Clock::now()), budget_(budget), node_limit_(options.node_limit) {
    auto &until = budget_.deadline;
    if (options.search_frames >= 0) {
        until = std::min(until,
                         began_ + std::chrono::ceil<Clock::duration>(
                                      std::chrono::duration<int, std::ratio<1, 60>>(options.search_frames)));
    }
    if (timed() && until > began_) {
        until -= std::min(until - began_, margin);
    }
}

bool SearchLimits::interrupted(std::uint64_t nodes) const {
    if (nodes >= node_limit_ || budget_.stop.stop_requested()) {
        return true;
    }
    // Reading the clock on every check took a few percent of the search, so read it every few nodes.
    if (timed() && !expired_ && nodes >= next_clock_check_) {
        next_clock_check_ = nodes + 16;
        expired_ = Clock::now() >= budget_.deadline;
    }
    return expired_;
}

Result SearchLimits::finish(Result result) const {
    result.cancelled = budget_.stop.stop_requested();
    result.budget_exhausted = result.nodes >= node_limit_ || (timed() && Clock::now() >= budget_.deadline);
    result.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - began_).count();

    return result;
}

double Searcher::versus_value(const VersusState &state, const VersusSearchContext &context) const {
    if (state.position.terminal) {
        return LOSS_VALUE;
    }

    auto evaluation = context.evaluation;
    const auto &progress = state.versus;
    evaluation.totals = progress.totals;
    evaluation.incoming = progress.pending + progress.confirmed;
    evaluation.future_incoming = progress.enemy_return.amount;
    for (auto i = progress.pulse; i < context.future.size(); i++) {
        evaluation.future_incoming += context.future[i].amount;
    }
    evaluation.split_frames = int(state.position.split_frames);

    if (evaluation.opponent.busy) {
        const auto confirm_frame = *context.confirm_frame;
        // The opponent builds nothing while its own chain resolves.
        evaluation.totals.offensive_frames =
            int(std::max<std::int64_t>(0, evaluation.totals.offensive_frames - confirm_frame));
        if (state.position.frames >= confirm_frame && context.opponent_after) {
            evaluation.opponent = *context.opponent_after;
        } else {
            evaluation.opponent.ready = double(evaluation.future_incoming);
            evaluation.opponent.reserve = 0;
            evaluation.opponent.counter = context.opponent_after ? context.opponent_after->counter : 0;
        }
    }

    return evaluate_versus(state.position, evaluation);
}

VersusState Searcher::initial_versus(const State &initial, const VersusSearchContext &context) const {
    VersusState result;
    result.position = initial;
    const auto &evaluation = context.evaluation;
    auto &progress = result.versus;

    progress.totals = evaluation.totals;
    progress.confirmed = std::clamp(context.confirmed, std::int64_t{}, evaluation.incoming);
    progress.pending = evaluation.incoming - progress.confirmed;
    progress.carry = context.carry;
    progress.unconverted_points = context.unconverted_points;

    return result;
}

std::optional<VersusState> Searcher::advance_versus(const VersusState &parent, const Move &move, Pair pair,
                                                    const VersusSearchContext &context) const {
    const auto timeline = context.timeline();
    auto turn = engine_.simulate_versus_turn(parent.position, parent.versus, move, pair, timeline);
    if (!turn) {
        return {};
    }
    if (turn->chains > 0) {
        auto &totals = turn->versus.totals;
        totals.longest_fire_frames = std::max(totals.longest_fire_frames, turn->fire_frames);
        if (turn->fire_frames < 405) {
            totals.simultaneous_points += move.score - efficient_score(turn->chains);
        }
        if (turn->fire_frames >= 132 && turn->fire_frames < 403) {
            totals.reaction_frames += turn->fire_frames;
        }
        totals.offensive_frames =
            int(turn->position.frames - std::min<std::int64_t>(*turn->versus.first_fire, 60));
    }

    // Enumerate possible garbage landings and assume the worst case.
    std::optional<VersusState> worst;
    int safe = 0, dead = 0;
    const int tail = turn->garbage % width;
    for (unsigned mask = (1u << tail) - 1; mask < (1u << width); mask = enumaerate_bits(mask)) {
        safe++;
        auto outcome = engine_.finish_versus_turn(*turn, mask, timeline);
        VersusState candidate{std::move(outcome.position), std::move(outcome.versus)};
        candidate.value = versus_value(candidate, context);
        if (candidate.position.terminal) {
            dead++;
            if (!worst) {
                worst = std::move(candidate);
            }
            continue;
        }
        if (!worst || worst->position.terminal || candidate.value < worst->value) {
            worst = std::move(candidate);
        }
    }

    worst->survival = parent.survival * double(safe - dead) / double(safe);
    if (!worst->position.terminal) {
        worst->value += (1 - worst->survival) * LOSS_VALUE;
    }

    return worst;
}

double Searcher::versus_counter(const BoardData &board, std::span<const Pair> pairs) const {
    const Searcher counter(engine_.rules(), {.beam_width = 10, .max_depth = 13, .node_limit = 5692});
    const Movegen moves{.rules = engine_.rules()};
    const auto result = search_solo_scenarios(counter, {.board = board}, pairs, spawn_moves(moves),
                                              {.budget_frames = 961, .remaining_frames = 924}, 1);
    double best = 0;
    for (const auto &candidate : result.candidates) {
        best = std::max(best, candidate.fire);
    }

    return best;
}

} // namespace lemoni
