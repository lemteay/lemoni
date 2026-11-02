#include "tune.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>

#ifndef _WIN32
extern char **environ;
#endif

namespace lemoni::tune {
namespace {
Expected<Override> parse_override(std::string_view text) {
    const auto separator = text.find('=');
    if (separator == text.npos || separator + 1 == text.size()) {
        return std::unexpected("Invalid tuning parameter: " + std::string(text));
    }

    const auto number = text.substr(separator + 1);
    double value{};
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) {
        return std::unexpected("Invalid tuning parameter: " + std::string(text));
    }

    return Override{std::string(text.substr(0, separator)), value};
}
} // namespace

std::vector<Parameter> &parameters() {
    static std::vector<Parameter> registered;
    return registered;
}

bool add(const char *name, double &value, double minimum, double maximum) {
    parameters().push_back({name, &value, minimum, maximum});
    return true;
}

Expected<void> apply(std::span<const Override> overrides) {
    std::vector<std::pair<double *, double>> updates;
    for (const auto &[name, value] : overrides) {
        const auto parameter = std::ranges::find(parameters(), name, &Parameter::name);
        if (parameter == parameters().end()) {
            return std::unexpected("Unknown tuning parameter: " + name);
        }
        if (!std::isfinite(value) || value < parameter->minimum || value > parameter->maximum) {
            return std::unexpected("Invalid tuning parameter: " + name + "=" + std::to_string(value));
        }
        updates.emplace_back(parameter->value, value);
    }

    for (const auto &[destination, value] : updates) {
        *destination = value;
    }

    return {};
}

Expected<void> apply_text(std::string_view text) {
    std::vector<Override> overrides;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        if (line.empty()) {
            continue;
        }

        LEMONI_TRY(parsed, parse_override(line));
        overrides.push_back(std::move(parsed));
    }

    return apply(overrides);
}

Expected<void> apply_environment() {
    constexpr std::string_view prefix = "LEMONI_TUNE_";
    std::vector<Override> overrides;

    for (char **entry = environ; *entry; entry++) {
        std::string_view text = *entry;
        if (!text.starts_with(prefix)) {
            continue;
        }

        text.remove_prefix(prefix.size());
        LEMONI_TRY(parsed, parse_override(text));
        overrides.push_back(std::move(parsed));
    }

    return apply(overrides);
}
} // namespace lemoni::tune
