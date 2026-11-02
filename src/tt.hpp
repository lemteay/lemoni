#pragma once
#include "engine.hpp"
#include "hash.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace lemoni {
struct TTStats {
    std::uint64_t probes{}, hits{}, replacements{};
};

std::uint64_t state_hash(const State &);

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
        if (entry.valid && entry.hash == hash && entry.key == key) {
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
