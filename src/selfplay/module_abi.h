#ifndef LEMONI_BOT_MODULE_ABI_H
#define LEMONI_BOT_MODULE_ABI_H

#ifndef __linux__
#error "linux only"
#endif

#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LEMONI_BOT_MODULE_ABI_VERSION 1u

typedef struct LemoniBotModuleApi {
    uint32_t abi_version;
    uint32_t protocol_version;
    // Apply name=value tuning lines once before creating bots. Returns 1 on success.
    int (*configure)(const uint8_t *parameters, uint32_t size, char *error, uint32_t capacity);
    // Encoded player and BotOptions.
    void *(*create)(const uint8_t *options, uint32_t size);
    void (*destroy)(void *);
    // Encoded observation in, encoded reply out; returns the reply size.
    uint32_t (*tick)(void *, const uint8_t *request, uint32_t size, uint8_t *reply);
} LemoniBotModuleApi;

typedef const LemoniBotModuleApi *(*LemoniBotModuleEntry)(void);
const LemoniBotModuleApi *lemoni_bot_module(void);
const char *lemoni_bot_identity(void);

#ifdef __cplusplus
}
#endif
#endif
