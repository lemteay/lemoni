#pragma once

#include "misc.hpp"
#include <vector>

namespace lemoni::tune {
struct Parameter {
    const char *name;
    double *value;
    double minimum, maximum;
};

struct Override {
    std::string name;
    double value;
};

std::vector<Parameter> &parameters();
bool add(const char *name, double &value, double minimum, double maximum);
Expected<void> apply(std::span<const Override>);
Expected<void> apply_text(std::string_view);
Expected<void> apply_environment();
} // namespace lemoni::tune

#define LEMONI_TUNE_JOIN_IMPL(a, b) a##b
#define LEMONI_TUNE_JOIN(a, b) LEMONI_TUNE_JOIN_IMPL(a, b)
#define TUNE(x, lo, hi)                                                                                      \
    namespace {                                                                                              \
    const bool LEMONI_TUNE_JOIN(tune_, __LINE__) = ::lemoni::tune::add(#x, x, lo, hi);                       \
    }
