#pragma once
#include "module_abi.h"
#include "protocol.hpp"
#include <filesystem>
#include <memory>

namespace lemoni::selfplay {
class BotModule {
  public:
    static Expected<std::shared_ptr<const BotModule>> load(const std::filesystem::path &,
                                                           std::string_view parameters = "");
    ~BotModule();
    BotModule(const BotModule &) = delete;
    BotModule &operator=(const BotModule &) = delete;

  private:
    friend class BotClient;
    BotModule() = default;
    void *library_{};
    const LemoniBotModuleApi *api_{};
};

// A client belongs to an engine identity, not a board seat: the runner swaps
// clients and options for the second game of a pair.
class BotClient {
  public:
    explicit BotClient(std::shared_ptr<const BotModule> module) : module_(std::move(module)) {}

    ~BotClient();
    BotClient(const BotClient &) = delete;
    BotClient &operator=(const BotClient &) = delete;
    // Starts a new game, replacing the previous bot.
    void start(int player, const BotOptions &);
    BotReply tick(const lemoni::GameSnapshot &);

  private:
    std::shared_ptr<const BotModule> module_;
    void *bot_{};
    std::uint64_t replans_{};
};
} // namespace lemoni::selfplay
