#include "movegen.hpp"
#include "board.hpp"
#include "tt.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <limits>
#include <optional>
#include <queue>
#include <vector>

namespace lemoni {
namespace {
using Cols = std::array<std::uint16_t, width>;

struct CollisionBoard {
    Cols cols;

    explicit CollisionBoard(const Cols &cols) : cols(cols) {}

    Cell cell(int x, int y) const {
        if (!in_bounds(x, y)) {
            return Cell::Garbage;
        }
        return (cols[x] >> y & 1) ? Cell::Garbage : Cell::Empty;
    }

    int height(int x) const { return std::bit_width(cols[x] & ((1u << gravity_rows) - 1)); }

    void set(int x, int y, Cell) { cols[x] |= std::uint16_t(1u << y); }
};

struct Timing {
    std::uint16_t ignition{};
    std::uint8_t y{}, split{}, drop_points{};
};

// Indexed by x * 4 + rotation.
using Timings = std::array<std::optional<Timing>, width * 4>;

int placement_key(Placement placement) {
    return placement.x * 4 + int(placement.rotation);
}

std::optional<Timing> lock_timing(const CollisionBoard &board, const ControlState &locked, int frames,
                                  int drop_points, const RuleConfig &rules) {
    auto settled = board;
    const auto landing = settle_pair(settled, locked.active, rules);
    if (!landing.valid) {
        return std::nullopt;
    }
    return Timing{std::uint16_t(frames + post_lock_frames(locked, landing.frames, rules)),
                  std::uint8_t(locked.active.y), std::uint8_t(landing.frames), std::uint8_t(drop_points)};
}

// An input sequence from the turn's initial state and the timing it achieves.
struct PlannedRoute {
    Timing timing;
    std::vector<InputFrame> inputs;
};

constexpr int pose_count = width * gravity_rows * 4 * 2 * 2 * 6;

int pose_key(const ControlState &state) {
    const auto &a = state.active;
    const int phase = a.offset >= 0x8000;
    const int quick = state.quick_remaining > 0;
    return a.x + width * (a.y + gravity_rows * (int(a.rotation) +
                                                4 * (phase + 2 * (quick + 2 * int(state.fall_motion)))));
}

struct Route {
    ControlState state;
    int frames{}, drop_points{};
    std::size_t order{};
    std::size_t path{};
};

struct Path {
    std::size_t parent{};
    InputFrame input;
    int frames{};
};

constexpr auto earlier = [](const Route &a, const Route &b) {
    return a.frames != b.frames ? a.frames > b.frames : a.order > b.order;
};

struct Drop {
    Timing timing;
    int frames{};
};

std::optional<Drop> direct_drop(const CollisionBoard &board, const ControlState &control, int frames,
                                int points, const RuleConfig &rules, int max_frames) {
    const auto &a = control.active;
    const auto &t = rules.timing;
    if (control.fall_motion != FallMotion::None || control.bounce_remaining || a.offset == 0xfff0 ||
        control.landing_cancel != LandingCancel::None || control.support_crossings ||
        t.soft_speed < t.normal_speed || !t.soft_speed || t.soft_speed > 0x10000 ||
        t.max_support_crossings <= 1) {
        return {};
    }

    const int r = int(a.rotation);
    const int axis_height = board.height(a.x), child_height = board.height(a.x + dx[r]);
    const int y = std::max(axis_height, child_height - dy[r]);
    if (y > a.y || !control_fits(board, a.x, y, a.rotation)) {
        return {};
    }

    const int distance = a.y - y;
    const int fall = (std::int64_t(distance + 1) * 0x10000 - a.offset + t.soft_speed - 1) / t.soft_speed;
    const auto contact_offset =
        std::int64_t(a.offset) + std::int64_t(fall - 1) * t.soft_speed - std::int64_t(distance) * 0x10000;
    if (contact_offset == 0xfff0) {
        return {};
    }

    const int lock = std::max(fall, control.rotation_remaining);
    if (frames + lock > max_frames) {
        return {};
    }

    const int diff = axis_height - child_height;
    const int split = r & 1 ? split_fall_frames(diff < 0 ? -diff : diff, rules) : 0;
    const int ignition = frames + (split ? lock + split + t.bounce_frames
                                         : std::max(fall + t.bounce_frames, control.rotation_remaining));
    const int drop_points = points + distance + (rules.soft_drop_landing_bonus ? 2 : 0);

    return Drop{{std::uint16_t(ignition), std::uint8_t(y), std::uint8_t(split), std::uint8_t(drop_points)},
                lock};
}

// Earliest-arrival search over inputs, merging states by pose_key.
class ControlSearch {
  public:
    ControlSearch(const CollisionBoard &board, const RuleConfig &rules, int max_frames,
                  const ControlState &initial, bool track_paths = false)
        : board_(board), rules_(rules), max_frames_(max_frames), track_paths_(track_paths) {
        earliest_.fill(std::numeric_limits<int>::max());
        if (track_paths_) {
            paths_.emplace_back();
        }
        enqueue(initial, 0, 0, 0, {}, 0, 0);
    }

    const Timings &run(int until = -1) {
        while (!pending_.empty() && (until < 0 || !timings_[until])) {
            const auto route = pending_.top();
            pending_.pop();
            const int key = pose_key(route.state);
            if (route.frames != earliest_[key] || route.frames >= max_frames_) {
                continue;
            }

            if (const auto drop =
                    direct_drop(board_, route.state, route.frames, route.drop_points, rules_, max_frames_)) {
                record(route.state.active.x * 4 + int(route.state.active.rotation), drop->timing, route.path,
                       0, {Down}, drop->frames);
            } else {
                auto dropped = route.state;
                int dropped_points = route.drop_points;
                for (int frame = route.frames + 1; frame <= max_frames_; frame++) {
                    const auto tick = control_frame(board_, dropped, rules_, {Down});
                    dropped_points += tick.drop_points;
                    if (tick.locked) {
                        record(dropped, frame, route.path, 0, {Down}, frame - route.frames, dropped_points);
                        break;
                    }
                }
            }

            for (const int soft : {0, int(Down)}) {
                for (const int horizontal : {0, int(Left), int(Right)}) {
                    for (const int turn : {0, int(Counterclockwise), int(Clockwise)}) {
                        const auto buttons = std::uint8_t(soft | horizontal | turn);
                        auto control = route.state;
                        int frame = route.frames;
                        int points = route.drop_points;
                        int release = 0;
                        bool locked = false;

                        if (buttons & control.previous.buttons &
                            (Left | Right | Counterclockwise | Clockwise)) {
                            locked = control_frame(board_, control, rules_, {}).locked;
                            frame++;
                            release = 1;
                        }
                        if (!locked && frame < max_frames_) {
                            do {
                                const auto tick = control_frame(board_, control, rules_, {buttons});
                                locked = tick.locked;
                                points += tick.drop_points;
                                frame++;
                            } while (!locked && !horizontal && !turn && frame < max_frames_ &&
                                     pose_key(control) == key);
                        }

                        if (locked) {
                            record(control, frame, route.path, release, {buttons},
                                   frame - route.frames - release, points);
                        } else if (frame < max_frames_) {
                            enqueue(control, frame, route.path, release, {buttons},
                                    frame - route.frames - release, points);
                        }
                    }
                }
            }
        }

        return timings_;
    }

    std::vector<InputFrame> inputs(int key) const {
        const auto &lock = locks_[key];
        std::vector<std::size_t> history;
        for (auto at = lock.parent; at; at = paths_[at].parent) {
            history.push_back(at);
        }

        std::vector<InputFrame> result;
        for (auto it = history.rbegin(); it != history.rend(); it++) {
            const auto &step = paths_[*it];
            result.insert(result.end(), step.frames, step.input);
        }

        result.insert(result.end(), lock.release, InputFrame{});
        result.insert(result.end(), lock.held, lock.input);

        return result;
    }

  private:
    struct Lock {
        std::size_t parent{};
        int release{};
        InputFrame input;
        int held{};
    };

    const CollisionBoard &board_;
    const RuleConfig &rules_;
    int max_frames_;
    bool track_paths_ = false;
    std::array<int, pose_count> earliest_;
    std::priority_queue<Route, std::vector<Route>, decltype(earlier)> pending_;
    std::vector<Path> paths_;
    std::size_t order_ = 0;
    Timings timings_;
    std::array<Lock, width * 4> locks_;

    std::size_t extend(std::size_t parent, InputFrame input, int frames) {
        if (!track_paths_ || !frames) {
            return parent;
        }
        paths_.push_back({parent, input, frames});
        return paths_.size() - 1;
    }

    void enqueue(const ControlState &control, int frames, std::size_t parent, int release, InputFrame input,
                 int held, int drop_points) {
        const int key = pose_key(control);
        if (frames < earliest_[key]) {
            earliest_[key] = frames;
            const auto path = extend(extend(parent, {}, release), input, held);
            pending_.push({control, frames, drop_points, order_, path});
            order_++;
        }
    }

    void record(int key, std::optional<Timing> timing, std::size_t parent, int release, InputFrame input,
                int held) {
        auto &best = timings_[key];
        if (!timing || (best && best->ignition <= timing->ignition)) {
            return;
        }
        best = timing;
        if (track_paths_) {
            locks_[key] = {parent, release, input, held};
        }
    }

    void record(const ControlState &locked, int frames, std::size_t parent, int release, InputFrame input,
                int held, int drop_points) {
        record(locked.active.x * 4 + int(locked.active.rotation),
               lock_timing(board_, locked, frames, drop_points, rules_), parent, release, input, held);
    }
};

struct Script {
    bool late{};
    int wait{};
    std::uint8_t half_turn = Clockwise;
};

InputFrame script_input(const ControlState &control, Placement target, Script script, int frame) {
    const int turn = (int(target.rotation) - int(control.active.rotation) + 4) % 4;
    const int shift = target.x - control.active.x;
    auto buttons = std::uint8_t(shift > 0 ? Right : shift < 0 ? Left : 0);

    if (!script.late || !shift) {
        buttons |= turn == 1 ? Clockwise : turn == 3 ? Counterclockwise : turn == 2 ? script.half_turn : 0;
    }
    buttons &= ~control.previous.buttons;

    if (frame > script.wait || (!turn && !shift)) {
        buttons |= Down;
    }

    return {buttons};
}

std::optional<Timing> run_script(const CollisionBoard &board, ControlState control, Placement target,
                                 Script script, const RuleConfig &rules, int max_frames,
                                 std::vector<InputFrame> *inputs = nullptr) {
    if (inputs) {
        inputs->clear();
    }
    int points = 0;

    for (int frame = 1; frame <= max_frames; frame++) {
        if (control.active.x == target.x && control.active.rotation == target.rotation) {
            if (const auto drop = direct_drop(board, control, frame - 1, points, rules, max_frames)) {
                if (inputs) {
                    inputs->insert(inputs->end(), drop->frames, InputFrame{Down});
                }
                return drop->timing;
            }
        }

        const auto input = script_input(control, target, script, frame);
        if (inputs) {
            inputs->push_back(input);
        }

        const auto tick = control_frame(board, control, rules, input);
        points += tick.drop_points;
        if (tick.locked) {
            if (control.active.x != target.x || control.active.rotation != target.rotation) {
                return std::nullopt;
            }
            return lock_timing(board, control, frame, points, rules);
        }
    }

    return std::nullopt;
}

std::optional<PlannedRoute> best_script(const CollisionBoard &board, const ControlState &initial,
                                        Placement target, const RuleConfig &rules, int max_frames,
                                        bool want_inputs = true) {
    const int turn = (int(target.rotation) - int(initial.active.rotation) + 4) % 4;
    const bool shift = target.x != initial.active.x;
    std::optional<PlannedRoute> best;
    std::vector<InputFrame> inputs;
    std::vector<InputFrame> *inputs_ptr = want_inputs ? &inputs : nullptr;

    for (const bool late : {false, true}) {
        for (const int wait : {0, 1, 2, 3, 4, max_frames}) {
            for (const std::uint8_t half_turn : {Clockwise, Counterclockwise}) {
                if ((late && (!turn || !shift)) || (wait && !turn && !shift) ||
                    (half_turn == Counterclockwise && turn != 2)) {
                    continue;
                }

                const auto timing = run_script(board, initial, target, {late, wait, half_turn}, rules,
                                               max_frames, inputs_ptr);
                if (timing && (!best || timing->ignition < best->timing.ignition)) {
                    best = PlannedRoute{*timing, inputs};
                }
            }
        }
    }

    return best;
}

std::uint64_t cols_hash(const Cols &cols) {
    return hash_bytes(std::as_bytes(std::span(cols)));
}

std::uint32_t reachable_placements(const CollisionBoard &board, const RuleConfig &rules) {
    std::array<int, width * gravity_rows * 4> queue;
    std::array<bool, width * gravity_rows * 4> seen{};
    int head = 0, tail = 0;

    auto add = [&](int x, int y, Rotation r) {
        if (x < 0 || x >= width || y < 0 || y >= gravity_rows) {
            return;
        }
        const int key = x + width * (y + gravity_rows * int(r));
        if (seen[key]) {
            return;
        }
        seen[key] = true;
        if (control_fits(board, x, y, r)) {
            queue[tail] = key;
            tail++;
        }
    };

    add(2, visible_rows - 1, Rotation::Up);
    std::uint32_t mask = 0;

    while (head < tail) {
        const int key = queue[head], x = key % width, y = (key / width) % gravity_rows;
        head++;
        const auto r = Rotation(key / (width * gravity_rows));
        if (!control_fits(board, x, y - 1, r)) {
            mask |= 1u << (x * 4 + int(r));
        }

        for (const int dir : {-1, 1}) {
            add(x + dir, y, r);
            ControlState turned{};
            turned.active = {{}, x, y, r};
            turned.quick_remaining = rules.timing.quick_turn_frames;
            if (control_rotate(board, turned, rules, dir)) {
                add(turned.active.x, turned.active.y, turned.active.rotation);
            }
        }
        add(x, y - 1, r);
    }

    return mask;
}

constexpr std::uint8_t prefix_frames[24] = {3, 3, 3, 0, 1, 1, 3, 1, 0, 1, 3, 1,
                                            1, 1, 3, 1, 3, 3, 3, 3, 5, 0, 5, 5};
constexpr std::uint8_t prefix_rotation[24] = {0, 5, 7, 0, 0, 7, 7, 7, 0, 7, 7, 7,
                                              0, 7, 7, 7, 0, 5, 7, 5, 0, 0, 5, 3};

// Each byte covers rows 6..13 of one column. Prefixes delay soft drop by 0..4 frames.
constexpr std::uint64_t prefix_reads[24][5] = {
    {0x7038, 0x7070, 0x7070, 0x7070, 0x7070},
    {0x20383818, 0x20303030, 0x20303030, 0x20303030, 0x20303030},
    {0x2030381c, 0x20303838, 0x20303038, 0x20303038, 0x20303038},
    {},
    {0x7000, 0x7000, 0x7000, 0x7000, 0x7000},
    {0x20303000, 0x20303000, 0x20303000, 0x20303000, 0x20303000},
    {0x20303c00, 0x20303800, 0x20303800, 0x20303800, 0x20303800},
    {0x203030, 0x203030, 0x203030, 0x203030, 0x203030},
    {},
    {0x30300000, 0x30300000, 0x30300000, 0x30300000, 0x30300000},
    {0x303c0000, 0x30380000, 0x30380000, 0x30380000, 0x30380000},
    {0x303000, 0x303000, 0x303000, 0x303000, 0x303000},
    {0x70000000, 0x70000000, 0x70000000, 0x70000000, 0x70000000},
    {0x3030200000, 0x3030200000, 0x3030200000, 0x3030200000, 0x3030200000},
    {0x303c200000, 0x3038200000, 0x3038200000, 0x3038200000, 0x3038200000},
    {0x30302000, 0x30302000, 0x30302000, 0x30302000, 0x30302000},
    {0x3870000000, 0x7070000000, 0x7070000000, 0x7070000000, 0x7070000000},
    {0x183838200000, 0x303030200000, 0x303030200000, 0x303030200000, 0x303030200000},
    {0x3c38200000, 0x3838200000, 0x3830200000, 0x3830200000, 0x3830200000},
    {0x1838382000, 0x3030302000, 0x3030302000, 0x3030302000, 0x3030302000},
    {0x1c3870000000, 0x387870000000, 0x387070000000, 0x707070000000, 0x707070000000},
    {},
    {0xe3c38200000, 0x1c3c38200000, 0x1c3830200000, 0x383830200000, 0x383830200000},
    {0xc1c3c382000, 0x183838302000, 0x183838302000, 0x303030302000, 0x303030302000}};

Timings spawn_timings(const CollisionBoard &board, const RuleConfig &rules, int max_frames) {
    Timings timings{};
    if (!control_fits(board, 2, visible_rows - 1, Rotation::Up)) {
        return timings;
    }

    const auto &rt = rules.timing;
    bool eligible = rt.normal_speed >= 2000 && rt.normal_speed <= 3000 && rt.soft_speed == 32768 &&
                    rt.bounce_frames == 16 && rt.rotation_frames == 8 && rt.quick_turn_frames == 20 &&
                    rt.max_support_crossings >= 8 && max_frames >= 64;

    std::uint64_t board_top64 = 0;
    std::array<int, width> heights{};
    for (int x = 0; x < width; x++) {
        const int h = board.height(x);
        eligible &= ((board.cols[x] & ((1u << gravity_rows) - 1)) == ((1u << h) - 1));
        heights[x] = h;
        board_top64 |= std::uint64_t(board.cols[x] >> 6) << (x * 8);
    }

    auto resolve_blocked = [&](std::uint32_t mask) {
        const auto reachable = reachable_placements(board, rules) & mask;
        std::optional<ControlSearch> search;

        for (int k = 0; k < 24; k++) {
            if (!(reachable >> k & 1)) {
                continue;
            }
            if (const auto route =
                    best_script(board, ControlState{}, {k / 4, Rotation(k % 4)}, rules, max_frames, false)) {
                timings[k] = route->timing;
            } else {
                if (!search) {
                    search.emplace(board, rules, max_frames, ControlState{});
                }
                timings[k] = search->run(k)[k];
            }
        }

        return timings;
    };

    if (!eligible) {
        return resolve_blocked(0xffffffu);
    }

    std::uint32_t blocked = 0;
    for (int k = 0; k < 24; k++) {
        const int x = k / 4, r = k % 4, cx = x + dx[r];
        if (cx < 0 || cx >= width) {
            continue;
        }

        const int y = std::max(heights[x], heights[cx] - dy[r]);
        const int split = r & 1 ? split_fall_frames(std::abs(heights[x] - heights[cx]), rules) : 0;
        for (int wait = 0; wait < 5; wait++) {
            const int soft_frames = std::max(0, int(prefix_frames[k]) - wait);
            if ((board_top64 & prefix_reads[k][wait]) || y > visible_rows - 1 - soft_frames / 2) {
                continue;
            }

            const int fall = 2 * (visible_rows - y) - soft_frames;
            const int extra = split ? std::max(0, int(prefix_rotation[k]) - fall) : 0;
            const int cancel = wait == 0 && (k == 4 || k == 12) && heights[2] < y;
            timings[k] =
                Timing{std::uint16_t(prefix_frames[k] + rt.bounce_frames + fall + split + extra - cancel),
                       std::uint8_t(y), std::uint8_t(split), std::uint8_t(visible_rows - 1 - y)};
            break;
        }

        if (!timings[k]) {
            blocked |= 1u << k;
        }
    }

    if (!blocked) {
        return timings;
    }

    struct Cache {
        RuleConfig rules;
        int max_frames{};
        TT<Cols, Timings, cols_hash> timings{32768};
    };

    thread_local Cache cache;
    if (cache.rules != rules || cache.max_frames != max_frames) {
        cache.timings.clear();
        cache.rules = rules;
        cache.max_frames = max_frames;
    }

    return cache.timings.get(board.cols, [&] { return resolve_blocked(blocked); });
}

template <class Board>
std::vector<Move> resolve_timings(const Board &original, Pair pair, const Timings &timings,
                                  const Engine &engine) {
    std::vector<Move> result;
    result.reserve(width * 4);

    for (int key = 0; key < width * 4; key++) {
        if (!timings[key]) {
            continue;
        }
        const auto &timing = *timings[key];
        const ActivePair active{pair, key / 4, timing.y, Rotation(key % 4)};
        Board board = original;
        settle_pair(board, active, engine.rules());
        result.push_back(engine.resolve_move(board, {active.x, active.rotation}, timing.ignition,
                                             timing.split, timing.drop_points, ResolutionTiming::Compact));
    }

    return result;
}

template <class Board>
std::vector<Move> generate_accurate(const State &state, Pair pair, const Movegen &context, std::size_t depth,
                                    const Placement *target = nullptr,
                                    std::vector<InputFrame> *inputs = nullptr) {
    assert(!state.terminal && colored(pair.axis) && colored(pair.child));

    const Engine engine(context.rules);
    const auto &rules = engine.rules();
    const Board original(state.board);
    const CollisionBoard board(original.occupied_cols());
    ControlState initial = depth == 0 ? context.initial : ControlState{};
    initial.active.colors = pair;
    if (!control_fits(board, initial.active.x, initial.active.y, initial.active.rotation)) {
        return {};
    }

    ControlSearch search(board, rules, context.max_frames, initial, inputs != nullptr);
    auto timings = search.run();

    // The merged search can miss a route timed by generate(), so try that route as well.
    for (int key = 0; key < width * 4; key++) {
        const Placement placement{key / 4, Rotation(key % 4)};
        const int child_x = placement.x + dx[key % 4];
        if ((target && placement_key(*target) != key) || child_x < 0 || child_x >= width) {
            timings[key].reset();
            continue;
        }

        const auto direct =
            best_script(board, initial, placement, rules, context.max_frames, inputs != nullptr);
        const auto *route = direct ? &*direct : nullptr;
        const bool better = route && (!timings[key] || route->timing.ignition < timings[key]->ignition);
        if (better) {
            timings[key] = route->timing;
        }
        if (inputs) {
            *inputs = better ? route->inputs : search.inputs(key);
        }
    }

    return resolve_timings(original, pair, timings, engine);
}

template <class Board> std::vector<Move> generate(const State &state, Pair pair, const Movegen &context) {
    if (state.terminal || context.max_frames <= 0 || !colored(pair.axis) || !colored(pair.child)) {
        return {};
    }

    const Engine engine(context.rules);
    const Board original(state.board);
    const CollisionBoard board(original.occupied_cols());
    const auto timings = spawn_timings(board, engine.rules(), context.max_frames);

    return resolve_timings(original, pair, timings, engine);
}
} // namespace

std::uint8_t spawn_reachable_columns(const Cols &cols, const RuleConfig &rules) {
    // Every reachable pose can descend to a contact without changing its columns.
    const auto mask = reachable_placements(CollisionBoard(cols), rules);
    std::uint8_t columns = 0;
    for (int k = 0; k < 24; k++) {
        if (mask >> k & 1) {
            columns |= (1u << (k / 4)) | (1u << (k / 4 + dx[k % 4]));
        }
    }

    return columns;
}

std::uint8_t SpawnReachability::columns(const Cols &cols) {
    const auto hash = cols_hash(cols);
    auto &entry = entries_[hash & (capacity - 1)];
    if (!entry.columns || entry.cols != cols) {
        entry = {cols, spawn_reachable_columns(cols, rules_)};
    }

    return entry.columns;
}

std::vector<Move> Movegen::generate(const State &state, Pair pair) const {
    return lemoni::generate<Board>(state, pair, *this);
}

std::vector<Move> Movegen::generate_accurate(const State &state, Pair pair, std::size_t depth) const {
    return lemoni::generate_accurate<Board>(state, pair, *this, depth);
}

bool Movegen::reaches(const State &state, Pair pair, Placement target) const {
    if (state.terminal || max_frames <= 0 || !colored(pair.axis) || !colored(pair.child)) {
        return false;
    }

    const CollisionBoard board(Board(state.board).occupied_cols());
    auto start = initial;
    start.active.colors = pair;
    if (!control_fits(board, start.active.x, start.active.y, start.active.rotation)) {
        return false;
    }

    if (best_script(board, start, target, rules, max_frames, false)) {
        return true;
    }

    const int key = placement_key(target);
    return ControlSearch(board, rules, max_frames, start).run(key)[key].has_value();
}

std::optional<std::vector<InputFrame>> Movegen::route(const State &state, Pair pair, Placement target) const {
    std::vector<InputFrame> inputs;
    const auto moves = lemoni::generate_accurate<Board>(state, pair, *this, 0, &target, &inputs);
    if (moves.empty()) {
        return std::nullopt;
    }

    return inputs;
}
} // namespace lemoni
