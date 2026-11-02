#include "build_identity.hpp"
#include "module_abi.h"
#include "protocol.hpp"
#include "tune.hpp"
#include <cstdio>
#include <cstring>

namespace {
using namespace lemoni;
using namespace lemoni::selfplay;

int configure(const std::uint8_t *bytes, std::uint32_t size, char *error, std::uint32_t capacity) noexcept {
    const auto result = tune::apply_text({reinterpret_cast<const char *>(bytes), size});
    if (!result) {
        std::snprintf(error, capacity, "%s", result.error().c_str());
    }

    return result.has_value();
}

void *create(const std::uint8_t *bytes, std::uint32_t size) noexcept {
    Decoder d({bytes, size});
    const auto player = d.i32();
    const auto options = d.options();

    return new BotController(player, options);
}

void destroy(void *bot) noexcept {
    delete static_cast<BotController *>(bot);
}

std::uint32_t tick(void *handle, const std::uint8_t *request, std::uint32_t size,
                   std::uint8_t *reply) noexcept {
    auto &controller = *static_cast<BotController *>(handle);
    Decoder d({request, size});
    Encoder e;
    e.reply({controller.tick(d.observation()), controller.metrics()});

    std::memcpy(reply, e.data.data(), e.data.size());
    return std::uint32_t(e.data.size());
}

const LemoniBotModuleApi api{
    LEMONI_BOT_MODULE_ABI_VERSION, protocol_version, configure, create, destroy, tick};
} // namespace

extern "C" __attribute__((visibility("default"))) const LemoniBotModuleApi *lemoni_bot_module() {
    return &api;
}

extern "C" __attribute__((visibility("default"))) const char *lemoni_bot_identity() {
    return LEMONI_BOT_REVISION;
}
