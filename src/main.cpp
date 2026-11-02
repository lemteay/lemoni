#include "commands.hpp"

int main(int argc, char **argv) {
    std::vector<lemoni::commands::Command> commands;
    lemoni::commands::register_commands(commands);

    return lemoni::commands::dispatch(argc, argv, commands);
}
