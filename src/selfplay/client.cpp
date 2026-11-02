#include "client.hpp"
#include <dlfcn.h>

namespace lemoni::selfplay {
Expected<std::shared_ptr<const BotModule>> BotModule::load(const std::filesystem::path &path,
                                                           std::string_view parameters) {
    std::shared_ptr<BotModule> module(new BotModule);
    module->library_ = ::dlopen(std::filesystem::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module->library_) {
        return std::unexpected("Cannot load bot module: " + std::string(::dlerror()));
    }

    const auto entry = reinterpret_cast<LemoniBotModuleEntry>(::dlsym(module->library_, "lemoni_bot_module"));
    if (!entry) {
        return std::unexpected("Missing lemoni_bot_module entry");
    }

    const auto *api = entry();
    if (!api || api->abi_version != LEMONI_BOT_MODULE_ABI_VERSION ||
        api->protocol_version != protocol_version) {
        return std::unexpected("Incompatible bot module ABI");
    }
    module->api_ = api;

    std::array<char, 1024> error{};
    if (!api->configure(reinterpret_cast<const std::uint8_t *>(parameters.data()),
                        std::uint32_t(parameters.size()), error.data(), std::uint32_t(error.size()))) {
        return std::unexpected("Cannot configure bot module " + path.string() + ": " + error.data());
    }

    return module;
}

BotModule::~BotModule() {
    if (library_) {
        ::dlclose(library_);
    }
}

BotClient::~BotClient() {
    if (bot_) {
        module_->api_->destroy(bot_);
    }
}

void BotClient::start(int player, const BotOptions &options) {
    Encoder e;
    e.i32(player);
    e.options(options);

    if (bot_) {
        module_->api_->destroy(bot_);
    }

    bot_ = module_->api_->create(e.data.data(), std::uint32_t(e.data.size()));
    replans_ = 0;
}

BotReply BotClient::tick(const lemoni::GameSnapshot &o) {
    Encoder e;
    e.observation(o);

    std::array<std::uint8_t, 256> buffer;
    const auto size = module_->api_->tick(bot_, e.data.data(), std::uint32_t(e.data.size()), buffer.data());

    Decoder d({buffer.data(), size});
    auto reply = d.reply();
    reply.decision = reply.metrics.finished && reply.metrics.replans != replans_;
    replans_ = reply.metrics.replans;

    return reply;
}
} // namespace lemoni::selfplay
