#pragma once
#include <cstdlib>
#include <expected>
#include <print>
#include <string>

#define ALWAYS_INLINE [[gnu::always_inline]] inline

#if defined(__clang__)
#define LOOP_UNROLL _Pragma("clang loop unroll(full)")
#elif defined(__GNUC__)
#define LOOP_UNROLL _Pragma("GCC unroll 65534")
#else
#define LOOP_UNROLL
#endif

#define LEMONI_TRY(name, expression)                                                                         \
    auto name##_result = (expression);                                                                       \
    if (!name##_result)                                                                                      \
        return std::unexpected(name##_result.error());                                                       \
    auto name = std::move(*name##_result)

#define LEMONI_CHECK(expression)                                                                             \
    do {                                                                                                     \
        auto lemoni_result = (expression);                                                                   \
        if (!lemoni_result)                                                                                  \
            return std::unexpected(lemoni_result.error());                                                   \
    } while (false)

namespace lemoni {
template <class T> using Expected = std::expected<T, std::string>;

inline void require_cpu_support() {
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("bmi2") ||
        !__builtin_cpu_supports("popcnt")) {
        std::println(stderr, "Unsupported CPU.");
        std::exit(1);
    }
}

} // namespace lemoni
