#pragma once
#include <span>
#include <string_view>
#include <vector>

namespace lemoni::commands {
struct Command {
    std::string_view name, description;
    int (*run)(int, char **);
};

void register_commands(std::vector<Command> &);
int dispatch(int argc, char **argv, std::span<const Command>);

int solo(int argc, char **argv);
#ifdef __linux__
int selfplay(int argc, char **argv);
#endif
int bench(int argc, char **argv);
} // namespace lemoni::commands
