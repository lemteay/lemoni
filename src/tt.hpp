#pragma once
#include "engine.hpp"
#include "hash.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

namespace lemoni {
struct TTStats {
    std::uint64_t probes{}, hits{}, replacements{};
};

std::uint64_t state_hash(const State &);

// std::equal compares enum arrays such as BoardData one byte at a time.
template <class Key> bool same_key(const Key &a, const Key &b) {
    if constexpr (std::has_unique_object_representations_v<Key>) {
        return std::memcmp(&a, &b, sizeof(Key)) == 0;
    } else {
        return a == b;
    }
}

template <class Key, class Value, std::uint64_t (*Hash)(const Key &)> class TT {
    struct Entry {
        Key key{};
        Value value{};
        std::uint64_t hash{};
        bool valid{};
    };

    std::size_t capacity_;
    std::vector<Entry> entries_;
    TTStats stats_;

  public:
    explicit TT(std::size_t capacity = 4096) : capacity_(std::bit_ceil(capacity)) {}

    template <class Compute> Value &get(const Key &key, Compute &&compute) {
        stats_.probes++;
        if (entries_.empty()) {
            entries_.resize(capacity_);
        }

        const auto hash = Hash(key);
        auto &entry = entries_[hash & (capacity_ - 1)];
        if (entry.valid && entry.hash == hash && same_key(entry.key, key)) {
            stats_.hits++;
            return entry.value;
        }

        auto value = std::forward<Compute>(compute)();
        stats_.replacements += entry.valid;
        entry = {key, std::move(value), hash, true};
        return entry.value;
    }

    void clear() {
        for (auto &entry : entries_) {
            entry.valid = false;
        }
        stats_ = {};
    }

    const TTStats &stats() const { return stats_; }
};
} // namespace lemoni
