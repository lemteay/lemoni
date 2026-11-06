#include "board.hpp"
#include <algorithm>

#include <cstring>
#include <immintrin.h>

namespace lemoni {

static constexpr std::array<Mask, width> col_masks = {{
    {{0xffff, 0, 0, 0, 0, 0, 0, 0}},
    {{0, 0xffff, 0, 0, 0, 0, 0, 0}},
    {{0, 0, 0xffff, 0, 0, 0, 0, 0}},
    {{0, 0, 0, 0xffff, 0, 0, 0, 0}},
    {{0, 0, 0, 0, 0xffff, 0, 0, 0}},
    {{0, 0, 0, 0, 0, 0xffff, 0, 0}},
}};

void GridBoard::set(int x, int y, Cell c) {
    assert(in_bounds(x, y) && static_cast<unsigned>(c) <= 6);
    cells_[index(x, y)] = y == rows - 1 && c != Cell::Empty ? Cell::Garbage : c;
}

int GridBoard::height(int x) const {
    assert(x >= 0 && x < width);
    for (int y = gravity_rows - 1; y >= 0; y--) {
        if (cell(x, y) != Cell::Empty) {
            return y + 1;
        }
    }
    return 0;
}

bool GridBoard::all_clear() const {
    for (int y = 0; y < gravity_rows; y++) {
        for (int x = 0; x < width; x++) {
            if (cell(x, y) != Cell::Empty) {
                return false;
            }
        }
    }
    return true;
}

ClearInfo GridBoard::find_clear() const {
    ClearInfo info;
    std::array<bool, cell_count> visited{};
    std::array<int, cell_count> queue{};
    constexpr std::array<int, 4> nx{1, -1, 0, 0}, ny{0, 0, 1, -1};

    for (int y = 0; y < visible_rows; y++) {
        for (int x = 0; x < width; x++) {
            const auto c = cell(x, y);
            const int start = index(x, y);
            if (!colored(c) || visited[start]) {
                continue;
            }

            int head = 0, tail = 1;
            queue[0] = start;
            visited[start] = true;

            while (head < tail) {
                const int pos = queue[head], px = pos % width, py = pos / width;
                head++;
                for (int d = 0; d < 4; d++) {
                    const int tx = px + nx[d], ty = py + ny[d];
                    if (tx < 0 || tx >= width || ty < 0 || ty >= visible_rows) {
                        continue;
                    }
                    const int next = index(tx, ty);
                    if (!visited[next] && cell(tx, ty) == c) {
                        visited[next] = true;
                        queue[tail] = next;
                        tail++;
                    }
                }
            }

            if (tail < 4) {
                continue;
            }

            info.groups[info.group_count] = {c, tail, start};
            info.group_count++;

            for (int i = 0; i < tail; i++) {
                const int px = queue[i] % width, py = queue[i] / width;
                info.colored_cells.set(px, py);
                for (int d = 0; d < 4; d++) {
                    const int tx = px + nx[d], ty = py + ny[d];
                    if (in_bounds(tx, ty) && ty < gravity_rows && cell(tx, ty) == Cell::Garbage) {
                        info.garbage_cells.set(tx, ty);
                    }
                }
            }
        }
    }

    finish_clear_info(info);
    return info;
}

void GridBoard::erase(const ClearInfo &info) {
    for (int y = 0; y < gravity_rows; y++) {
        for (int x = 0; x < width; x++) {
            if (info.colored_cells.contains(x, y) || info.garbage_cells.contains(x, y)) {
                set(x, y, Cell::Empty);
            }
        }
    }
}

DropInfo GridBoard::gravity() {
    DropInfo drop;

    for (int x = 0; x < width; x++) {
        int dest = 0;
        for (int y = 0; y < gravity_rows; y++) {
            const auto c = cell(x, y);
            if (c == Cell::Empty) {
                continue;
            }

            drop.destination[index(x, y)] = static_cast<std::int8_t>(dest);
            drop.max_distance = std::max(drop.max_distance, y - dest);
            if (colored(c)) {
                drop.colored_distance = std::max(drop.colored_distance, y - dest);
            }

            cells_[index(x, y)] = Cell::Empty;
            cells_[index(x, dest)] = c;
            dest++;
        }

        if (cell(x, rows - 1) != Cell::Empty) {
            drop.destination[index(x, rows - 1)] = rows - 1;
        }
    }

    return drop;
}

namespace {
__m128i load(const Mask &mask) {
    return _mm_load_si128(reinterpret_cast<const __m128i *>(mask.col.data()));
}

Mask store(__m128i v) {
    Mask out;
    _mm_store_si128(reinterpret_cast<__m128i *>(out.col.data()), v);
    return out;
}

inline std::uint32_t movemask_epi8(__m256i v) {
    return static_cast<std::uint32_t>(_mm256_movemask_epi8(v));
}

inline std::uint16_t movemask_epi8(__m128i v) {
    return static_cast<std::uint16_t>(_mm_movemask_epi8(v));
}

inline int popcount128(__m128i v) {
    const auto lo = static_cast<std::uint64_t>(_mm_cvtsi128_si64(v));
    const auto hi = static_cast<std::uint64_t>(_mm_extract_epi64(v, 1));
    return std::popcount(lo) + std::popcount(hi);
}

inline int popcount256(__m256i v) {
    return popcount128(_mm256_castsi256_si128(v)) + popcount128(_mm256_extracti128_si256(v, 1));
}

__m128i row_mask(unsigned value) {
    return _mm_setr_epi16(value, value, value, value, value, value, 0, 0);
}

__m256i pack(__m128i a, __m128i b) {
    return _mm256_inserti128_si256(_mm256_castsi128_si256(a), b, 1);
}

__m256i edges(__m256i v) {
    return _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi16(v, 1), _mm256_srli_epi16(v, 1)),
                           _mm256_or_si256(_mm256_slli_si256(v, 2), _mm256_srli_si256(v, 2)));
}

__m128i edges128(__m128i v) {
    return _mm_or_si128(_mm_or_si128(_mm_slli_epi16(v, 1), _mm_srli_epi16(v, 1)),
                        _mm_or_si128(_mm_slli_si128(v, 2), _mm_srli_si128(v, 2)));
}

__m256i clear_candidates(__m256i cells) {
    const auto left = _mm256_slli_si256(cells, 2), right = _mm256_srli_si256(cells, 2);
    const auto up = _mm256_slli_epi16(cells, 1), down = _mm256_srli_epi16(cells, 1);
    const auto horizontal = _mm256_or_si256(left, right), vertical = _mm256_or_si256(up, down);
    const auto lr = _mm256_and_si256(left, right), ud = _mm256_and_si256(up, down);
    const auto two = _mm256_and_si256(
        cells, _mm256_or_si256(_mm256_or_si256(lr, ud), _mm256_and_si256(horizontal, vertical)));
    const auto three = _mm256_or_si256(_mm256_and_si256(lr, vertical), _mm256_and_si256(ud, horizontal));
    // Every >=4 component has a degree-3 cell or adjacent degree-2 cells.
    return _mm256_and_si256(cells, _mm256_or_si256(three, _mm256_and_si256(two, edges(two))));
}

__m128i clear_candidates(__m128i cells) {
    return _mm256_castsi256_si128(clear_candidates(_mm256_castsi128_si256(cells)));
}

Mask seed(const Mask &mask) {
    Mask out;
    for (int x = 0; x < width; x++) {
        if (mask.col[x]) {
            out.col[x] = std::uint16_t(1u << std::countr_zero(mask.col[x]));
            break;
        }
    }
    return out;
}

void record_group(ClearInfo &out, const Mask &group, Cell color) {
    const int size = group.count();
    if (size < 4) {
        return;
    }
    int first = cell_count;
    for (int x = 0; x < width; x++) {
        out.colored_cells.col[x] |= group.col[x];
        if (group.col[x]) {
            first = std::min(first, index(x, std::countr_zero(group.col[x])));
        }
    }
    out.groups[out.group_count] = {color, size, first};
    out.group_count++;
}

struct SummaryClear {
    __m128i removed{};
    int count{}, garbage_count{}, colors{}, bonus{}, groups{};
};

void record_summary_group_large(SummaryClear &out, __m128i mask_v) {
    auto remaining = store(mask_v);
    while (!remaining.empty()) {
        auto group = pack(load(seed(remaining)), _mm_setzero_si128());
        const auto allowed_group = pack(mask_v, _mm_setzero_si128());
        for (;;) {
            const auto expanded = _mm256_or_si256(group, _mm256_and_si256(edges(group), allowed_group));
            if (_mm256_testc_si256(group, expanded)) {
                break;
            }
            group = expanded;
        }

        const auto cells = _mm256_castsi256_si128(group);
        const int count = popcount128(cells);
        out.groups++;
        out.bonus += count == 4 ? 0 : count >= 11 ? 10 : count - 3;
        remaining = store(_mm_andnot_si128(cells, load(remaining)));
    }
}

ALWAYS_INLINE SummaryClear summary_clear(const std::array<Mask, 5> &planes, unsigned initial_colors,
                                         int first_changed_row) {
    SummaryClear out;
    const auto visible = row_mask(0x0fff);
    // A new >=4 component contains four connected cells within three steps
    // of a changed cell. Use that halo to find a seed, then grow against the
    // full visible planes so lower unchanged cells are counted and erased.
    const unsigned region_rows =
        0x0fff & (0xffffu << std::max(0, std::clamp(first_changed_row, 0, visible_rows) - 3));
    const auto region = _mm256_set1_epi16(region_rows);
    unsigned colors = 0;
    __m128i colored = _mm_setzero_si128();

    auto record_lane = [&] [[gnu::always_inline]] (__m128i group_lane, int color) {
        if (_mm_testz_si128(group_lane, group_lane)) {
            return;
        }
        const int size = popcount128(group_lane);
        out.count += size;
        colors |= 1u << color;
        colored = _mm_or_si128(colored, group_lane);
        if (size < 8) {
            out.groups++;
            out.bonus += size == 4 ? 0 : size - 3;
        } else {
            record_summary_group_large(out, group_lane);
        }
    };

    for (unsigned active = initial_colors & 0x0f; active;) {
        const int p0 = std::countr_zero(active);
        active &= active - 1;
        const auto a = _mm_and_si128(load(planes[p0]), visible);
        const int p1 = active ? std::countr_zero(active) : -1;
        if (p1 < 0) {
            if (_mm_testz_si128(a, a)) {
                break;
            }
            const auto region128 = _mm256_castsi256_si128(region);
            const auto local = _mm_and_si128(a, region128);
            const auto candidates = clear_candidates(local);
            if (_mm_testz_si128(candidates, candidates)) {
                break;
            }
            auto groups = _mm_or_si128(candidates, _mm_and_si128(edges128(candidates), a));
            if (region_rows != 0x0fff) {
                for (;;) {
                    const auto expanded = _mm_or_si128(groups, _mm_and_si128(edges128(groups), a));
                    if (_mm_testc_si128(groups, expanded)) {
                        break;
                    }
                    groups = expanded;
                }
            }
            record_lane(groups, p0);
            break;
        }
        active &= active - 1;
        const auto b = _mm_and_si128(load(planes[p1]), visible);
        const auto allowed = pack(a, b);
        if (_mm256_testz_si256(allowed, allowed)) {
            continue;
        }
        const auto local = _mm256_and_si256(allowed, region);
        const auto candidates = clear_candidates(local);
        if (_mm256_testz_si256(candidates, candidates)) {
            continue;
        }
        auto groups = _mm256_or_si256(candidates, _mm256_and_si256(edges(candidates), allowed));
        if (region_rows != 0x0fff) {
            for (;;) {
                const auto expanded = _mm256_or_si256(groups, _mm256_and_si256(edges(groups), allowed));
                if (_mm256_testc_si256(groups, expanded)) {
                    break;
                }
                groups = expanded;
            }
        }
        record_lane(_mm256_castsi256_si128(groups), p0);
        record_lane(_mm256_extracti128_si256(groups, 1), p1);
    }

    if (!out.count) {
        return out;
    }

    out.colors = std::popcount(colors);
    const auto garbage = _mm_and_si128(_mm_and_si128(edges128(colored), load(planes[4])), row_mask(0x1fff));
    out.garbage_count = popcount128(garbage);
    out.removed = _mm_or_si128(colored, garbage);

    return out;
}

struct CompactChanges {
    unsigned colors{}, rows{};
    int max_distance{}, colored_distance{};
};

template <bool Track, bool Timed = false>
inline CompactChanges compact_planes(std::array<Mask, 5> &planes, const Mask &occupied_columns) {
    CompactChanges changed;
    const auto occ = _mm_and_si128(load(occupied_columns), row_mask(0x1fff));
    const auto holes = _mm_and_si128(occ, _mm_add_epi16(occ, _mm_set1_epi16(1)));
    if (_mm_testz_si128(holes, holes)) {
        return changed;
    }

    // Bit x is set when column x has a hole.
    const unsigned columns =
        _pext_u32(~unsigned(movemask_epi8(_mm_cmpeq_epi16(holes, _mm_setzero_si128()))), 0x555);
    for (unsigned rest = columns; rest; rest &= rest - 1) {
        const int x = std::countr_zero(rest);
        const unsigned survivors = occupied_columns.col[x] & 0x1fff;

        if constexpr (Timed) {
            changed.max_distance =
                std::max(changed.max_distance, int(std::bit_width(survivors)) - std::popcount(survivors));
            if (const unsigned colored = survivors & ~unsigned(planes[4].col[x])) {
                const int top = int(std::bit_width(colored));
                changed.colored_distance =
                    std::max(changed.colored_distance, top - std::popcount(survivors & ((1u << top) - 1)));
            }
        }

        for (int p = 0; p < 4; p++) {
            const unsigned before = planes[p].col[x];
            const unsigned after = _pext_u32(before, survivors);
            planes[p].col[x] = static_cast<std::uint16_t>(after);
            if constexpr (Track) {
                const unsigned added = after & ~before;
                changed.colors |= unsigned(added != 0) << p;
                changed.rows |= added;
            }
        }

        const unsigned garbage = planes[4].col[x];
        planes[4].col[x] = static_cast<std::uint16_t>(_pext_u32(garbage, survivors) | (garbage & 0x2000));
    }

    return changed;
}

inline __m128i combine_planes(const std::array<Mask, 5> &planes) {
    const auto p01 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(planes.data()));
    const auto p23 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(planes.data() + 2));
    const auto combined = _mm256_or_si256(p01, p23);
    return _mm_or_si128(_mm_or_si128(_mm256_castsi256_si128(combined), _mm256_extracti128_si256(combined, 1)),
                        load(planes[4]));
}

template <bool Track, bool Timed = false> inline CompactChanges compact_planes(std::array<Mask, 5> &planes) {
    return compact_planes<Track, Timed>(planes, store(combine_planes(planes)));
}
} // namespace

int visible_empty_cells(const BoardData &data) {
    static_assert(width * visible_rows == 72);
    const auto *ptr = reinterpret_cast<const char *>(data.data());
    const auto zero = _mm256_setzero_si256();
    const auto v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(ptr));
    const auto v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(ptr + 32));
    const auto v2 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ptr + 64));

    return std::popcount(movemask_epi8(_mm256_cmpeq_epi8(v0, zero))) +
           std::popcount(movemask_epi8(_mm256_cmpeq_epi8(v1, zero))) +
           std::popcount(std::uint16_t(movemask_epi8(_mm_cmpeq_epi8(v2, _mm_setzero_si128())) & 0xff));
}

BitBoard::BitBoard(const BoardData &data) {
    static_assert(width == 6 && cell_count == 84);
    assert(std::all_of(data.begin(), data.end(), [](Cell c) { return unsigned(c) <= 6; }));
    assert(std::none_of(data.begin(), data.begin() + width * gravity_rows,
                        [](Cell c) { return c == Cell::Purple; }));
    const auto *bytes = reinterpret_cast<const char *>(data.data());
    const auto first = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(bytes));
    const auto second = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(bytes + 32));
    const auto third = _mm_loadu_si128(reinterpret_cast<const __m128i *>(bytes + 64));
    std::uint32_t tail;
    std::memcpy(&tail, bytes + 80, sizeof(tail));

    LOOP_UNROLL for (int p = 0; p <= 4; p++) {
        const auto color = _mm256_set1_epi8(p == 4 ? int(Cell::Garbage) : p + 1);
        const auto color128 = _mm256_castsi256_si128(color);
        const auto low = std::uint64_t(movemask_epi8(_mm256_cmpeq_epi8(first, color))) |
                         (std::uint64_t(movemask_epi8(_mm256_cmpeq_epi8(second, color))) << 32);
        const auto high = movemask_epi8(_mm_cmpeq_epi8(third, color128)) |
                          ((movemask_epi8(_mm_cmpeq_epi8(_mm_cvtsi32_si128(tail), color128)) & 15) << 16);
        // Every sixth bit belongs to the same column in the row-major input.
        for (int x = 0; x < width; x++) {
            const auto column = _pext_u64(low, 0x1041041041041041ULL << x) |
                                (std::uint64_t(_pext_u32(high, 0x41041u << ((x + 2) % width)))
                                 << ((64 + width - 1 - x) / width));
            planes_[p].col[x] = std::uint16_t(column & 0x1fff);
        }
    }

    for (int x = 0; x < width; x++) {
        planes_[4].col[x] |= std::uint16_t(data[index(x, rows - 1)] != Cell::Empty) << (rows - 1);
    }
}

BoardData BitBoard::data() const {
    struct alignas(32) DecodeControl {
        std::array<std::uint8_t, 96> indices{}, bits{};
    };

    static constexpr auto control = [] {
        DecodeControl out;
        for (int i = 0; i < cell_count; i++) {
            const int x = i % width, y = i / width;
            out.indices[i] = std::uint8_t(2 * x + y / 8);
            out.bits[i] = std::uint8_t(1u << (y % 8));
        }
        return out;
    }();

    const auto bit0 = _mm_or_si128(load(planes_[0]), load(planes_[2]));
    const auto bit1 = _mm_or_si128(_mm_or_si128(load(planes_[1]), load(planes_[2])), load(planes_[4]));
    const auto bit2 = _mm_or_si128(load(planes_[3]), load(planes_[4]));
    const auto b0 = _mm256_broadcastsi128_si256(bit0);
    const auto b1 = _mm256_broadcastsi128_si256(bit1);
    const auto b2 = _mm256_broadcastsi128_si256(bit2);

    auto decode = [&](int offset) {
        const auto indices =
            _mm256_load_si256(reinterpret_cast<const __m256i *>(control.indices.data() + offset));
        const auto bits = _mm256_load_si256(reinterpret_cast<const __m256i *>(control.bits.data() + offset));
        auto unpack = [&](__m256i plane, int value) {
            const auto selected = _mm256_and_si256(_mm256_shuffle_epi8(plane, indices), bits);
            return _mm256_and_si256(_mm256_cmpeq_epi8(selected, bits), _mm256_set1_epi8(value));
        };
        return _mm256_or_si256(_mm256_or_si256(unpack(b0, 1), unpack(b1, 2)), unpack(b2, 4));
    };

    BoardData data;
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(data.data()), decode(0));
    _mm256_storeu_si256(reinterpret_cast<__m256i *>(data.data() + 32), decode(32));
    const auto tail = decode(64);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(data.data() + 64), _mm256_castsi256_si128(tail));
    const auto last = static_cast<std::uint32_t>(_mm_cvtsi128_si32(_mm256_extracti128_si256(tail, 1)));
    std::memcpy(data.data() + 80, &last, sizeof(last));

    return data;
}

std::array<std::uint16_t, width> BitBoard::occupied_cols() const {
    const auto cols = store(combine_planes(planes_));
    return {cols.col[0], cols.col[1], cols.col[2], cols.col[3], cols.col[4], cols.col[5]};
}

std::array<int, width> BitBoard::heights() const {
    const auto cols = occupied_cols();
    return {std::bit_width(unsigned(cols[0] & 0x1fff)), std::bit_width(unsigned(cols[1] & 0x1fff)),
            std::bit_width(unsigned(cols[2] & 0x1fff)), std::bit_width(unsigned(cols[3] & 0x1fff)),
            std::bit_width(unsigned(cols[4] & 0x1fff)), std::bit_width(unsigned(cols[5] & 0x1fff))};
}

double BitBoard::height_average() const {
    auto v = _mm_and_si128(combine_planes(planes_), row_mask(0x1fff));
    v = _mm_or_si128(v, _mm_srli_epi16(v, 1));
    v = _mm_or_si128(v, _mm_srli_epi16(v, 2));
    v = _mm_or_si128(v, _mm_srli_epi16(v, 4));
    v = _mm_or_si128(v, _mm_srli_epi16(v, 8));
    return double(popcount128(v)) / width;
}

bool BitBoard::all_clear() const {
    return _mm_testz_si128(combine_planes(planes_), row_mask(0x1fff));
}

ClearInfo BitBoard::find_clear() const {
    ClearInfo info;
    const auto visible = row_mask(0x0fff);

    for (int p = 0; p < 4; p += 2) {
        const auto a = _mm_and_si128(load(planes_[p]), visible);
        const auto b = _mm_and_si128(load(planes_[p + 1]), visible);
        const auto allowed = pack(a, b);
        if (_mm256_testz_si256(allowed, allowed)) {
            continue;
        }

        const auto candidates = clear_candidates(allowed);
        if (_mm256_testz_si256(candidates, candidates)) {
            continue;
        }

        Mask remaining_a = store(_mm256_castsi256_si128(candidates));
        Mask remaining_b = store(_mm256_extracti128_si256(candidates, 1));
        while (!remaining_a.empty() || !remaining_b.empty()) {
            auto group = pack(load(seed(remaining_a)), load(seed(remaining_b)));
            for (;;) {
                const auto expanded = _mm256_or_si256(group, _mm256_and_si256(edges(group), allowed));
                const auto change = _mm256_xor_si256(expanded, group);
                if (_mm256_testz_si256(change, change)) {
                    break;
                }
                group = expanded;
            }

            const auto a = _mm256_castsi256_si128(group), b = _mm256_extracti128_si256(group, 1);
            record_group(info, store(a), static_cast<Cell>(p + 1));
            record_group(info, store(b), static_cast<Cell>(p + 2));

            remaining_a = store(_mm_andnot_si128(a, load(remaining_a)));
            remaining_b = store(_mm_andnot_si128(b, load(remaining_b)));
        }
    }

    if (!info.group_count) {
        return info;
    }

    const auto cleared = load(info.colored_cells);
    const auto neighbors = edges128(cleared);
    info.garbage_cells = store(_mm_and_si128(_mm_and_si128(neighbors, load(planes_[4])), row_mask(0x1fff)));
    finish_clear_info(info);

    return info;
}

int BitBoard::needed(int x, int height, Cell color, int max_cost, int *support, Mask *reached_out) const {
    assert(colored(color) && unsigned(color) <= 4);
    const int limit = std::min(max_cost, visible_rows - height);
    if (limit <= 0) {
        return 0;
    }

    const auto &plane = planes_[unsigned(color) - 1];
    const unsigned window = ((1u << limit) - 1u) << height;
    const unsigned side = (x > 0 ? plane.col[x - 1] : 0) | (x + 1 < width ? plane.col[x + 1] : 0);
    const unsigned below = height > 0 ? ((unsigned(plane.col[x]) >> (height - 1)) & 1u) << height : 0;
    const unsigned touches = (side | below) & window;
    if (!touches) {
        return 0;
    }

    const auto allowed = _mm_and_si128(load(plane), row_mask(0x0fff));
    const auto col_x = load(col_masks[x]);
    __m128i reached = _mm_setzero_si128();
    int connected = 0;

    for (int cost = 1; cost <= limit; cost++) {
        const int row = height + cost - 1;
        if (!(touches & (1u << row))) {
            if (cost + connected >= 4) {
                if (support) {
                    *support = connected;
                }
                if (reached_out) {
                    *reached_out = store(reached);
                }
                return cost;
            }
            continue;
        }

        const auto cell = _mm_and_si128(_mm_set1_epi16(static_cast<short>(1u << row)), col_x);
        auto group = _mm_or_si128(reached, _mm_and_si128(edges128(cell), allowed));
        if (!_mm_testc_si128(reached, group)) {
            for (;;) {
                const auto next = _mm_or_si128(group, _mm_and_si128(edges128(group), allowed));
                if (_mm_testc_si128(group, next)) {
                    break;
                }
                group = next;
            }
            reached = group;
            connected = popcount128(reached);
        }

        if (cost + connected >= 4) {
            if (support) {
                *support = connected;
            }
            if (reached_out) {
                *reached_out = store(reached);
            }
            return cost;
        }
    }

    return 0;
}

unsigned BitBoard::single_cell_columns(Cell color) const {
    assert(colored(color) && unsigned(color) <= 4);
    const auto visible = row_mask(0x0fff);
    const auto plane = _mm_and_si128(load(planes_[unsigned(color) - 1]), visible);
    const auto occupied = combine_planes(planes_);
    const auto next =
        _mm_and_si128(_mm_andnot_si128(occupied, _mm_add_epi16(occupied, _mm_set1_epi16(1))), visible);
    const auto left = _mm_slli_si128(plane, 2), right = _mm_srli_si128(plane, 2);
    const auto up = _mm_slli_epi16(plane, 1), down = _mm_srli_epi16(plane, 1);
    const auto two = _mm_or_si128(_mm_or_si128(_mm_and_si128(left, right), _mm_and_si128(up, down)),
                                  _mm_and_si128(_mm_or_si128(left, right), _mm_or_si128(up, down)));
    // Resolved groups have at most three cells, so a cell with two neighbors is the middle of a triple.
    const auto middles = _mm_and_si128(plane, two);
    const auto triples = _mm_or_si128(middles, _mm_and_si128(edges128(middles), plane));
    // One added cell reaches three others only through a triple or at least two neighbors.
    const auto cells = _mm_and_si128(next, _mm_or_si128(two, edges128(triples)));
    return _pext_u32(~unsigned(movemask_epi8(_mm_cmpeq_epi16(cells, _mm_setzero_si128()))), 0x555);
}

ChainResult BitBoard::fire_probe(int x, int height, Cell color, int cost, int support, const Mask &reached,
                                 BitBoard *after_out, int initial_chains, std::int64_t initial_score,
                                 std::int64_t initial_four_cell_score) const {
    assert(colored(color) && unsigned(color) <= 4);
    const auto reached_v = load(reached);
    __m128i garbage = _mm_setzero_si128();
    int garbage_count = 0;
    const auto garbage_cells = _mm_and_si128(load(planes_[4]), row_mask(0x1fff));
    if (!_mm_testz_si128(garbage_cells, garbage_cells)) {
        const unsigned added_span = ((1u << cost) - 1u) << height;
        const auto added_cell =
            _mm_and_si128(_mm_set1_epi16(static_cast<short>(added_span)), load(col_masks[x]));
        const auto colored = _mm_or_si128(reached_v, added_cell);
        garbage = _mm_and_si128(edges128(colored), garbage_cells);
        garbage_count = popcount128(garbage);
    }

    const int total_cleared = support + cost;
    const int step = initial_chains + 1;
    const std::int64_t step1_score =
        initial_score + chain_score(step, total_cleared, 1, group_bonus(total_cleared));
    const std::int64_t step1_four_cell_score = initial_four_cell_score + chain_score(step, 4, 1, 0);

    const auto orig_visible_occ = _mm_and_si128(combine_planes(planes_), row_mask(0x1fff));
    const auto existing_removed = _mm_or_si128(reached_v, garbage);
    const auto surviving_occ = _mm_andnot_si128(existing_removed, orig_visible_occ);

    if (_mm_testz_si128(surviving_occ, surviving_occ)) {
        if (after_out) {
            *after_out = *this;
            after_out->planes_[unsigned(color) - 1] =
                store(_mm_andnot_si128(reached_v, load(planes_[unsigned(color) - 1])));
            if (garbage_count) {
                after_out->planes_[4] = store(_mm_andnot_si128(garbage, load(planes_[4])));
            }
        }
        return ChainResult{
            .chains = step,
            .score = step1_score,
            .colored_removed = total_cleared,
            .garbage_removed = garbage_count,
            .all_clear = true,
            .four_cell_score = step1_four_cell_score,
        };
    }

    const auto holes = _mm_and_si128(surviving_occ, _mm_add_epi16(surviving_occ, _mm_set1_epi16(1)));
    if (_mm_testz_si128(holes, holes)) {
        if (after_out) {
            *after_out = *this;
            after_out->planes_[unsigned(color) - 1] =
                store(_mm_andnot_si128(reached_v, load(planes_[unsigned(color) - 1])));
            if (garbage_count) {
                after_out->planes_[4] = store(_mm_andnot_si128(garbage, load(planes_[4])));
            }
        }
        return ChainResult{
            .chains = step,
            .score = step1_score,
            .colored_removed = total_cleared,
            .garbage_removed = garbage_count,
            .all_clear = false,
            .four_cell_score = step1_four_cell_score,
        };
    }

    BitBoard board = *this;
    board.planes_[unsigned(color) - 1] =
        store(_mm_andnot_si128(reached_v, load(board.planes_[unsigned(color) - 1])));
    if (garbage_count) {
        board.planes_[4] = store(_mm_andnot_si128(garbage, load(board.planes_[4])));
    }

    const auto changed = compact_planes<true, false>(board.planes_, store(surviving_occ));
    if (!changed.colors) {
        if (after_out) {
            *after_out = board;
        }
        return ChainResult{
            .chains = step,
            .score = step1_score,
            .colored_removed = total_cleared,
            .garbage_removed = garbage_count,
            .all_clear = false,
            .four_cell_score = step1_four_cell_score,
        };
    }

    auto res = board.resolve_chain(changed.colors, std::countr_zero(changed.rows), step, step1_score,
                                   step1_four_cell_score);
    res.colored_removed += total_cleared;
    res.garbage_removed += garbage_count;
    if (after_out) {
        *after_out = board;
    }
    return res;
}

void BitBoard::erase(const ClearInfo &info) {
    const auto removed = _mm_or_si128(load(info.colored_cells), load(info.garbage_cells));
    for (auto &plane : planes_) {
        plane = store(_mm_andnot_si128(removed, load(plane)));
    }
}

DropInfo BitBoard::gravity() {
    DropInfo drop;
    for (int x = 0; x < width; x++) {
        unsigned occupied = 0;
        for (auto &plane : planes_) {
            occupied |= plane.col[x];
        }

        const unsigned survivors = occupied & 0x1fff;
        unsigned bits = survivors;
        int dest = 0;
        while (bits) {
            const int y = std::countr_zero(bits);
            drop.destination[index(x, y)] = static_cast<std::int8_t>(dest);
            drop.max_distance = std::max(drop.max_distance, y - dest);
            if (!(planes_[4].col[x] >> y & 1)) {
                drop.colored_distance = std::max(drop.colored_distance, y - dest);
            }
            dest++;
            bits &= bits - 1;
        }

        if (occupied & 0x2000) {
            drop.destination[index(x, 13)] = 13;
        }

        for (auto &plane : planes_) {
            plane.col[x] =
                static_cast<std::uint16_t>(_pext_u32(plane.col[x], survivors) | (plane.col[x] & 0x2000));
        }
    }

    return drop;
}

void BitBoard::compact() {
    compact_planes<false>(planes_);
}

Step1State BitBoard::step_once(unsigned initial_colors, int first_changed_row) {
    const auto clear = summary_clear(planes_, initial_colors, first_changed_row);
    auto occupied_planes = _mm_setzero_si128();
    for (auto &plane : planes_) {
        const auto remaining = _mm_andnot_si128(clear.removed, load(plane));
        plane = store(remaining);
        occupied_planes = _mm_or_si128(occupied_planes, remaining);
    }

    const auto changed = compact_planes<true, false>(planes_, store(occupied_planes));
    return {
        .score = chain_score(1, clear.count, clear.colors, clear.bonus),
        .colors = changed.colors,
        .first_row = changed.rows ? std::countr_zero(changed.rows) : visible_rows,
        .four_cell_score = clear.count ? chain_score(1, 4 * clear.groups, clear.colors, 0) : 0,
    };
}

ChainResult BitBoard::resolve_chain(unsigned initial_colors, int first_changed_row, int initial_chains,
                                    std::int64_t initial_score, std::int64_t initial_four_cell_score) {
    return resolve_chain_impl<false>(initial_colors, first_changed_row, nullptr, initial_chains,
                                     initial_score, initial_four_cell_score);
}

ChainResult BitBoard::resolve_chain(ChainTiming &timing) {
    timing = {};
    return resolve_chain_impl<true>(0x0f, 0, &timing);
}

template <bool Timed>
ChainResult BitBoard::resolve_chain_impl(unsigned initial_colors, int first_changed_row, ChainTiming *timing,
                                         int initial_chains, std::int64_t initial_score,
                                         std::int64_t initial_four_cell_score) {
    ChainResult result;
    result.chains = initial_chains;
    result.score = initial_score;
    result.four_cell_score = initial_four_cell_score;

    for (;;) {
        const auto clear = summary_clear(planes_, initial_colors, first_changed_row);
        if (!clear.count) {
            break;
        }

        result.chains++;
        const int score = chain_score(result.chains, clear.count, clear.colors, clear.bonus);
        result.score += score;
        if constexpr (Timed) {
            timing->scores[result.chains - 1] = score;
        }
        result.four_cell_score += chain_score(result.chains, 4 * clear.groups, clear.colors, 0);
        result.colored_removed += clear.count;
        result.garbage_removed += clear.garbage_count;

        auto occupied_planes = _mm_setzero_si128();
        for (auto &plane : planes_) {
            const auto remaining = _mm_andnot_si128(clear.removed, load(plane));
            plane = store(remaining);
            occupied_planes = _mm_or_si128(occupied_planes, remaining);
        }

        if (_mm_testz_si128(occupied_planes, row_mask(0x1fff))) {
            result.all_clear = true;
            break;
        }

        const auto visible_occ = _mm_and_si128(occupied_planes, row_mask(0x1fff));
        const auto holes = _mm_and_si128(visible_occ, _mm_add_epi16(visible_occ, _mm_set1_epi16(1)));
        if (_mm_testz_si128(holes, holes)) {
            break;
        }

        const auto changed = compact_planes<true, Timed>(planes_, store(occupied_planes));
        if constexpr (Timed) {
            timing->falls[result.chains - 1] = {changed.max_distance, changed.colored_distance};
        }

        if (!changed.colors) {
            break; // Removing cells without changing visible colors cannot ignite again.
        }

        initial_colors = changed.colors;
        first_changed_row = std::countr_zero(changed.rows);
    }

    return result;
}

StableBoardFeatures BitBoard::stable_features() const {
    StableBoardFeatures result;
    const auto visible_occ = _mm_and_si128(combine_planes(planes_), row_mask(0x1fff));
    const auto columns = store(visible_occ);
    result.occupied = popcount128(visible_occ);
    int previous = 0;

    for (int x = 0; x < width; x++) {
        const int h = std::bit_width(unsigned(columns.col[x]));
        result.high_risk += std::max(0, h - 8) * std::max(0, h - 8);
        if (x) {
            result.roughness += std::abs(h - previous);
        }
        if (x == 2) {
            result.center_risk = h * h;
        }
        previous = h;
    }

    const auto visible = row_mask(0x0fff);
    for (int p = 0; p < 4; p += 2) {
        const auto a = _mm_and_si128(load(planes_[p]), visible);
        const auto b = _mm_and_si128(load(planes_[p + 1]), visible);
        const auto allowed = pack(a, b);
        if (_mm256_testz_si256(allowed, allowed)) {
            continue;
        }
        const auto singles = _mm256_andnot_si256(edges(allowed), allowed);
        const auto left = _mm256_slli_si256(allowed, 2), right = _mm256_srli_si256(allowed, 2);
        const auto up = _mm256_slli_epi16(allowed, 1), down = _mm256_srli_epi16(allowed, 1);
        const auto two = _mm256_and_si256(
            allowed,
            _mm256_or_si256(_mm256_or_si256(_mm256_and_si256(left, right), _mm256_and_si256(up, down)),
                            _mm256_and_si256(_mm256_or_si256(left, right), _mm256_or_si256(up, down))));
        const auto three =
            _mm256_or_si256(_mm256_and_si256(_mm256_and_si256(left, right), _mm256_or_si256(up, down)),
                            _mm256_and_si256(_mm256_and_si256(up, down), _mm256_or_si256(left, right)));
        result.clearable |=
            !_mm256_testz_si256(allowed, _mm256_or_si256(three, _mm256_and_si256(two, edges(two))));
        const auto vertical = _mm256_and_si256(
            allowed, _mm256_and_si256(_mm256_srli_epi16(allowed, 1), _mm256_srli_epi16(allowed, 2)));
        const int singletons = popcount256(singles);
        result.singletons += singletons;
        // A size-2 group contributes 2, a size-3 group contributes 6 and
        // contains exactly one degree-2 cell. No flood fill is needed.
        result.connections += popcount256(allowed) - singletons + 3 * popcount256(two);
        result.vertical_triples += popcount256(vertical);
    }
    return result;
}
} // namespace lemoni
