#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace lemoni {
inline constexpr std::uint64_t fnv1a_offset_basis = 0xcbf29ce484222325ull;

constexpr std::uint64_t hash_combine(std::uint64_t hash, std::uint64_t value) {
    return (hash ^ value) * 0x100000001b3ull;
}

constexpr std::uint64_t hash_finalize(std::uint64_t hash) {
    hash = (hash ^ (hash >> 30)) * 0xbf58476d1ce4e5b9ull;
    hash = (hash ^ (hash >> 27)) * 0x94d049bb133111ebull;
    return hash ^ (hash >> 31);
}

constexpr std::uint64_t hash_fold(std::uint64_t hash) {
    return hash ^ (hash >> 32);
}

inline std::uint64_t hash_bytes(std::span<const std::byte> bytes) {
    auto hash = fnv1a_offset_basis;
    std::size_t i = 0;
    for (; i + sizeof(std::uint64_t) <= bytes.size(); i += sizeof(std::uint64_t)) {
        std::uint64_t part;
        std::memcpy(&part, bytes.data() + i, sizeof(part));
        hash = hash_combine(hash, part);
    }

    std::uint64_t tail = 0;
    if (i < bytes.size()) {
        std::memcpy(&tail, bytes.data() + i, bytes.size() - i);
    }
    return hash_finalize(hash_combine(hash, tail));
}

struct Fnv1a {
    std::uint64_t value = fnv1a_offset_basis;

    constexpr void add(std::uint8_t byte) { value = hash_combine(value, byte); }

    constexpr void add(std::span<const std::uint8_t> bytes) {
        for (auto byte : bytes) {
            add(byte);
        }
    }

    constexpr void add(std::string_view text) {
        for (unsigned char c : text) {
            add(c);
        }
    }
};

inline std::uint64_t fnv1a(std::span<const std::uint8_t> bytes) {
    Fnv1a hash;
    hash.add(bytes);
    return hash.value;
}
} // namespace lemoni
