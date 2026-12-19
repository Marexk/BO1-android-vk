#include "compat/bo1_android_compat.h"
#include "platform/bo1_db_bridge.h"
#include "renderer_vk/vk_context.h"

#include <android_native_app_glue.h>
#include <android/log.h>
#include <cmath>
#include <string>

#define APP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "BO1-APP", __VA_ARGS__)

namespace {

struct AppState {
    bo1::vk::VulkanContext vk;
    int zonesPassed = 0;
    int zonesTested = 0;
    float timeSec = 0.0f;
};

void RunRealDatabaseSuite(AppState* state) {
    if (state->zonesPassed > 0) return;

    const std::string bo1Root = "/storage/emulated/0/BO1/data";

    struct ZoneTarget {
        const char* name;
        const char* relPath;
    };
    const ZoneTarget zones[] = {
        { "code_pre_gfx_mp",  "/game/zone/Common/code_pre_gfx_mp.ff" },
        { "code_post_gfx",    "/maps/five/zone/Common/code_post_gfx.ff" },
        { "common_zombie",    "/maps/five/zone/Common/common_zombie.ff" },
        { "zombie_theater",   "/game/zone/Common/zombie_theater.ff" },
        { "zombie_pentagon",  "/game/zone/Common/zombie_pentagon.ff" },
    };

    state->zonesPassed = 0;
    state->zonesTested = 0;

    APP_LOGI("=== Deserializacion REAL con BO1 database/ (db_load.cpp 32-bit) ===");
    for (const auto& z : zones) {
        ++state->zonesTested;
        const auto rep = bo1::LoadZoneWithRealEngine(bo1Root + z.relPath, z.name);
        if (rep.ok) {
            ++state->zonesPassed;
        }
    }
    APP_LOGI("=== Resumen motor BO1 database/: %d / %d zonas deserializadas OK ===",
             state->zonesPassed, state->zonesTested);
}

void HandleAppCmd(android_app* app, int32_t cmd) {
    auto* state = static_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window) {
                state->vk.Init(app->window);
                RunRealDatabaseSuite(state);
            }
            break;
        case APP_CMD_GAINED_FOCUS:
            if (state->zonesPassed == 0) {
                RunRealDatabaseSuite(state);
            }
            break;
        case APP_CMD_TERM_WINDOW:
            state->vk.Shutdown();
            break;
        default:
            break;
    }
}

} // namespace

void android_main(android_app* app) {
    AppState state{};
    app->userData = &state;
    app->onAppCmd = HandleAppCmd;

    APP_LOGI("BO1 Android VK 32-bit + real database/ iniciado (armeabi-v7a, ptr=%zu bytes)", sizeof(void*));

    while (true) {
        int events = 0;
        android_poll_source* source = nullptr;
        const int timeoutMs = state.vk.IsReady() ? 0 : -1;

        while (ALooper_pollOnce(timeoutMs, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) {
                state.vk.Shutdown();
                return;
            }
        }

        if (state.vk.IsReady()) {
            state.timeSec += 0.016f;
            const float pulse = 0.08f + 0.05f * std::sin(state.timeSec * 2.0f);
            if (state.zonesPassed == state.zonesTested && state.zonesPassed > 0) {
                // Verde brillante: todas las zonas deserializadas al 100% con db_load.cpp!
                state.vk.DrawClearFrame(0.02f, 0.22f + pulse, 0.06f);
            } else if (state.zonesPassed > 0) {
                // Amarillo/ambar: algunas zonas cargaron
                state.vk.DrawClearFrame(0.22f + pulse, 0.16f, 0.02f);
            } else {
                // Rojo oscuro: fallo o faltan permisos
                state.vk.DrawClearFrame(0.18f + pulse, 0.02f, 0.02f);
            }
        }
    }
}
