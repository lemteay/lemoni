#include "commands.hpp"
#include "build_identity.hpp"
#include "misc.hpp"
#include "tune.hpp"
#include <print>

namespace lemoni::commands {
namespace {
int tune_parameters(int, char **) {
    for (const auto &parameter : lemoni::tune::parameters()) {
        std::println("{} {} {} {}", parameter.name, *parameter.value, parameter.minimum, parameter.maximum);
    }

    return 0;
}

constexpr Command commands[] = {
    {"bench", "Run the deterministic benchmark", lemoni::commands::bench},
    {"solo", "Run solo games", lemoni::commands::solo},
#ifdef __linux__
    {"selfplay", "Run paired bot matches", lemoni::commands::selfplay},
#endif
    {"tune-params", "List tunable parameters: name value min max", tune_parameters},
};

void help(std::span<const Command> commands) {
    std::println("Usage: lemoni <command> [arguments]\n\nCommands:");
    for (const auto &command : commands) {
        std::println("  {:12} {}", command.name, command.description);
    }
    std::println("\nUse lemoni <command> --help for command options.");
}
} // namespace

void register_commands(std::vector<Command> &registry) {
    registry.insert(registry.end(), std::begin(commands), std::end(commands));
}

int dispatch(int argc, char **argv, std::span<const Command> commands) {
    lemoni::require_cpu_support();

    if (argc < 2 || std::string_view(argv[1]) == "--help") {
        help(commands);
        return 0;
    }
    if (std::string_view(argv[1]) == "--version") {
        std::println("lemoni {}", LEMONI_BUILD_REVISION);
        return 0;
    }

    for (const auto &command : commands) {
        if (command.name == argv[1]) {
            if (command.name != "selfplay") {
                const auto configured = lemoni::tune::apply_environment();
                if (!configured) {
                    std::println(stderr, "{}", configured.error());
                    return 2;
                }
            }
            return command.run(argc - 1, argv + 1);
        }
    }

    std::println(stderr, "Unknown command: {}. Use lemoni --help.", argv[1]);
    return 2;
}
} // namespace lemoni::commands
