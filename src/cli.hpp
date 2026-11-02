#pragma once
#include "misc.hpp"
#include <algorithm>
#include <cassert>
#include <charconv>
#include <cmath>
#include <concepts>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace lemoni::cli {
// Integer base 0 accepts decimal, octal or 0x hexadecimal.
template <class T> Expected<T> parse(std::string_view text, std::string_view label, int base = 10) {
    const auto invalid = [&] {
        return std::unexpected("Invalid " + std::string(label) + ": " + std::string(text));
    };

    if constexpr (std::is_same_v<T, bool>) {
        if (text == "true" || text == "1") {
            return true;
        }
        if (text == "false" || text == "0") {
            return false;
        }

        return invalid();
    } else if constexpr (std::is_arithmetic_v<T>) {
        std::string_view input = text;
        T parsed{};
        const auto [end, error] = [&] {
            if constexpr (std::is_integral_v<T>) {
                if (base == 0) {
                    base = 10;
                    if (input.starts_with("0x") || input.starts_with("0X")) {
                        input.remove_prefix(2);
                        base = 16;
                    } else if (input.starts_with('0')) {
                        base = 8;
                    }
                }

                return std::from_chars(input.data(), input.data() + input.size(), parsed, base);
            } else {
                return std::from_chars(input.data(), input.data() + input.size(), parsed);
            }
        }();

        if (input.empty() || error != std::errc{} || end != input.data() + input.size()) {
            return invalid();
        }

        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isfinite(parsed)) {
                return invalid();
            }
        }

        return parsed;
    } else if constexpr (std::is_same_v<T, std::string_view>) {
        return text;
    } else {
        return T(std::string(text));
    }
}

namespace detail {
template <class T> struct Unwrap {
    using type = T;
};

template <class T> struct Unwrap<std::optional<T>> {
    using type = T;
};

template <class T> std::string text(const T &value) {
    if constexpr (requires { value.has_value(); }) {
        return value ? text(*value) : "";
    } else if constexpr (requires { value.string(); }) {
        return text(value.string());
    } else if constexpr (std::is_convertible_v<T, std::string_view>) {
        return std::string_view(value).empty() ? "\"\"" : std::string(value);
    } else {
        return std::format("{}", value);
    }
}

struct Entry {
    std::string name, description, default_text, range;
    bool takes_value = true, positional = false, seen = false;
    virtual ~Entry() = default;
    virtual Expected<void> set(std::string_view input) = 0;
};
} // namespace detail

template <class T> class Option final : public detail::Entry {
  public:
    using Value = typename detail::Unwrap<T>::type;
    using Setter = std::function<Expected<void>(Value)>;

    Option(std::string_view name, Setter setter) : setter_(std::move(setter)) { this->name = name; }

    Option &help(std::string_view text) {
        description = text;
        return *this;
    }

    // Applies the value now and shows it in the help.
    Option &default_value(Value value) {
        default_text = detail::text(value);

        [[maybe_unused]] const auto applied = setter_(std::move(value));
        assert(applied);

        return *this;
    }

    Option &min(Value value)
        requires std::totally_ordered<Value>
    {
        min_ = std::move(value);
        describe_range();
        return *this;
    }

    Option &max(Value value)
        requires std::totally_ordered<Value>
    {
        max_ = std::move(value);
        describe_range();
        return *this;
    }

    Option &base(int base)
        requires std::integral<Value>
    {
        base_ = base;
        return *this;
    }

    Expected<void> set(std::string_view input) override {
        LEMONI_TRY(value, parse<Value>(input, name, base_));

        if constexpr (std::totally_ordered<Value>) {
            if ((min_ && value < *min_) || (max_ && *max_ < value)) {
                return std::unexpected(std::format("Invalid {}: {}; expected {}", name, input, range));
            }
        }

        return setter_(std::move(value));
    }

  private:
    void describe_range() {
        range = min_ && max_ ? std::format("{}..{}", *min_, *max_)
                : min_       ? std::format(">= {}", *min_)
                             : std::format("<= {}", *max_);
    }

    Setter setter_;
    std::optional<Value> min_, max_;
    int base_ = 10;
};

class Flag final : public detail::Entry {
  public:
    Flag(std::string_view name, bool *destination, bool value) : destination_(destination), value_(value) {
        this->name = name;
        takes_value = false;
    }

    Flag &help(std::string_view text) {
        description = text;
        return *this;
    }

    Expected<void> set(std::string_view) override {
        *destination_ = value_;
        return {};
    }

  private:
    bool *destination_;
    bool value_;
};

class Arguments {
  public:
    explicit Arguments(std::string program, std::string description = {})
        : program_(std::move(program)), description_(std::move(description)) {}

    template <class T> Option<T> &option(std::string_view name, T *destination) {
        auto &option = add(std::make_unique<Option<T>>(
            name, [destination](typename Option<T>::Value value) -> Expected<void> {
                *destination = std::move(value);
                return {};
            }));
        option.default_text = detail::text(*destination);

        return option;
    }

    // The setter receives each parsed value and may still reject it.
    template <class T> Option<T> &option(std::string_view name, typename Option<T>::Setter setter) {
        return add(std::make_unique<Option<T>>(name, std::move(setter)));
    }

    template <class T> Option<T> &positional(std::string_view name, T *destination) {
        auto &option = this->option(name, destination);
        option.positional = true;

        return option;
    }

    Flag &flag(std::string_view name, bool *destination, bool value = true) {
        return add(std::make_unique<Flag>(name, destination, value));
    }

    void parse(int argc, const char *const *argv) {
        bool help = false;
        for (auto &entry : entries_) {
            entry->seen = false;
        }

        for (int i = 1; i < argc; i++) {
            const std::string_view text = argv[i];
            if (text == "--help") {
                help = true;
                continue;
            }

            auto found = std::ranges::find_if(
                entries_, [&](const auto &entry) { return !entry->positional && entry->name == text; });
            std::string_view input;

            if (found != entries_.end()) {
                if ((*found)->takes_value) {
                    if (i + 1 == argc || std::string_view(argv[i + 1]).starts_with("--")) {
                        fail("Missing value for " + (*found)->name);
                    }
                    i++;
                    input = argv[i];
                }
            } else {
                if (text.starts_with('-')) {
                    fail("Unknown option: " + std::string(text));
                }

                found = std::ranges::find_if(
                    entries_, [](const auto &entry) { return entry->positional && !entry->seen; });
                if (found == entries_.end()) {
                    fail("Unexpected argument: " + std::string(text));
                }

                input = text;
            }

            if (const auto result = (*found)->set(input); !result) {
                fail(result.error());
            }

            (*found)->seen = true;
        }

        if (help) {
            std::print("{}", this->help());
            std::exit(0);
        }
    }

    // Checks a constraint between parsed options.
    void require(bool ok, std::string_view message) const {
        if (!ok) {
            fail(message);
        }
    }

    [[noreturn]] void fail(std::string_view message) const {
        std::println(stderr, "{}: {}", program_, message);
        std::println(stderr, "Use {} --help for options.", program_);
        std::exit(1);
    }

    bool specified(std::string_view name) const {
        return std::ranges::any_of(entries_,
                                   [name](const auto &entry) { return entry->name == name && entry->seen; });
    }

    std::string help() const {
        std::string text = "Usage: " + program_ + " [options]";
        for (const auto &entry : entries_) {
            if (entry->positional) {
                text += " [" + entry->name + ']';
            }
        }
        text += '\n';

        if (!description_.empty()) {
            text += '\n' + description_ + '\n';
        }

        text += "\nOptions:\n";
        for (const auto &entry : entries_) {
            const auto label = entry->name + (entry->takes_value && !entry->positional ? " <value>" : "");
            text += std::format("  {:28} {}", label, entry->description);
            if (!entry->range.empty()) {
                text += " [" + entry->range + ']';
            }
            if (!entry->default_text.empty()) {
                text += " (default: " + entry->default_text + ')';
            }
            text += '\n';
        }

        text += std::format("  {:28} Show this help\n", "--help");
        return text;
    }

  private:
    template <class Entry> Entry &add(std::unique_ptr<Entry> entry) {
        auto &added = *entry;
        entries_.push_back(std::move(entry));
        return added;
    }

    std::string program_, description_;
    std::vector<std::unique_ptr<detail::Entry>> entries_;
};

inline int exit_status(std::string_view command, const Expected<int> &result) {
    if (!result) {
        std::println(stderr, "{}: {}", command, result.error());
        return 1;
    }
    return *result;
}
} // namespace lemoni::cli
