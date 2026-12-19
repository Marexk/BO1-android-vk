// Puente JNI limpio de Fase 1: conecta Android SurfaceView + Vulkan 1.1
// directamente al motor REAL de BO1 (database/ + universal/ + xanim/ + cm_trace.cpp + bg_pmove.cpp)
// CERO fisica ni logica de juego inventadas a mano!

#include "compat/bo1_android_compat.h"
#include "platform/bo1_audio_android.h"
#include "platform/bo1_db_bridge.h"
#include "platform/bo1_textures.h"
#include <stringed/stringed_hooks.h>
#include "platform/bo1_engine_runtime.h"
#include "platform/bo1_skinned_scene.h"
#include "renderer_vk/vk_context.h"
#include <database/db_registry.h>
#include <gfx_d3d/r_font.h>
#include <gfx_d3d/r_material.h>

extern int __cdecl DB_GetAllXAssetOfType(XAssetType type, XAssetHeader* assets, int maxCount);

#include <jni.h>
#include <android/log.h>
#include <android/native_window_jni.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define JNI_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-JNI", __VA_ARGS__)
#define JNI_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-JNI", __VA_ARGS__)

namespace {

struct EngineRuntime {
    std::mutex vkMtx;
    std::mutex inputMtx;

    bo1::vk::VulkanContext vk;
    ANativeWindow* window = nullptr;
    std::thread renderThread;
    std::atomic<bool> running{false};
    std::atomic<bool> mapLoading{false};
    bo1::vk::GraphicsOptions graphics; // guarded by inputMtx
    std::atomic<bool> needsSwapchainRecreate{false};

    // Entradas tactiles (UI -> Pmove real)
    bo1::engine::PlayerControlInput input{};
    float pendingDYawDeg   = 0.0f;
    float pendingDPitchDeg = 0.0f;
    bool  pendingReset     = false;
    bool  mapLoaded        = false;

    // Ultimo estado producido por el servidor/Pmove real
    bo1::engine::RealPlayerView view{};
    std::string hudJson = "{}";
    std::string cursorHintStr;

    bool hasPendingMesh = false;
    bo1::LoadedWorldMesh pendingMesh{};

    std::string activeMapName = "Ningun mapa";
    uint32_t activeTris = 0;
    int activeTextures = 0;
    float fps = 0.0f;
    std::string gpuInfo = "Vulkan 1.1";
};

EngineRuntime g_rt;

void Mat4Mul(const float a[16], const float b[16], float out[16]) {
    float r[16]{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    std::memcpy(out, r, sizeof(r));
}

void BuildMvpFromBo1Angles(const float eyePos[3], const float anglesDeg[3],
                           uint32_t width, uint32_t height,
                           VkSurfaceTransformFlagBitsKHR preTransform,
                           float adsFrac, float verticalFov, float outMvp[16]) {
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    // Convencion Quake/BO1: pitch negativo = mirar arriba, yaw positivo = izquierda (CCW)
    const float pitchRad = -anglesDeg[0] * kDegToRad;
    const float yawRad   =  anglesDeg[1] * kDegToRad;

    const float cy = std::cos(yawRad), sy = std::sin(yawRad);
    const float cp = std::cos(pitchRad), sp = std::sin(pitchRad);

    const float fx = cy * cp, fy = sy * cp, fz = sp;
    const float rx = sy, ry = -cy, rz = 0.0f;
    const float ux = ry * fz - rz * fy;
    const float uy = rz * fx - rx * fz;
    const float uz = rx * fy - ry * fx;

    float view[16] = {
        rx,  ux, -fx, 0.0f,
        ry,  uy, -fy, 0.0f,
        rz,  uz, -fz, 0.0f,
        -(rx * eyePos[0] + ry * eyePos[1] + rz * eyePos[2]),
        -(ux * eyePos[0] + uy * eyePos[1] + uz * eyePos[2]),
         (fx * eyePos[0] + fy * eyePos[1] + fz * eyePos[2]),
        1.0f
    };

    const bool rotated90 = (preTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
                            preTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR);
    const float effW = static_cast<float>(rotated90 ? height : width);
    const float effH = static_cast<float>(rotated90 ? width : height);
    const float aspect = (effH > 0.0f) ? (effW / effH) : 1.777f;

    const float fovY = (verticalFov - 16.0f * std::max(0.0f, std::min(1.0f, adsFrac))) * kDegToRad;
    const float f = 1.0f / std::tan(fovY * 0.5f);
    const float zNear = 2.0f;
    const float zFar  = 25000.0f;

    float proj[16] = {};
    proj[0]  = f / aspect;
    proj[5]  = -f; // Vulkan Y invertido
    // Reversed Z: near maps to 1, far to 0 for floating-point depth.
    proj[10] = zNear / (zFar - zNear);
    proj[11] = -1.0f;
    proj[14] = (zFar * zNear) / (zFar - zNear);

    if (preTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
        preTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ||
        preTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) {
        float angle = 0.0f;
        if (preTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)       angle =  1.5707963f;
        else if (preTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) angle =  3.1415926f;
        else if (preTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) angle = -1.5707963f;
        const float ca = std::cos(angle), sa = std::sin(angle);
        float rot[16] = {
             ca, sa, 0, 0,
            -sa, ca, 0, 0,
              0,  0, 1, 0,
              0,  0, 0, 1
        };
        float pv[16];
        Mat4Mul(proj, view, pv);
        Mat4Mul(rot, pv, outMvp);
    } else {
        Mat4Mul(proj, view, outMvp);
    }
}

void RenderLoop() {
    bo1::engine::InitPhase1Core();

    auto lastTick = std::chrono::steady_clock::now();
    auto fpsTimer = lastTick;
    int frameCounter = 0;

    const std::vector<bo1::vk::DynamicDrawCall> kEmptyDyn;
    bo1::engine::SkinnedFrameData skinnedFrame;

    while (g_rt.running.load()) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - lastTick).count();
        lastTick = now;
        if (dt > 0.05f) dt = 0.05f;

        bo1::LoadedWorldMesh meshToUpload{};
        bool doUpload = false;
        bool doReset = false;
        bo1::engine::PlayerControlInput inSnap{};
        using Opt = bo1::vk::GraphicsOptions;
        Opt graphics;

        {
            std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
            if (g_rt.hasPendingMesh) {
                meshToUpload = std::move(g_rt.pendingMesh);
                g_rt.pendingMesh = {};
                g_rt.hasPendingMesh = false;
                doUpload = true;
            }
            g_rt.input.yawDeg   += g_rt.pendingDYawDeg;
            g_rt.input.pitchDeg += g_rt.pendingDPitchDeg;
            g_rt.pendingDYawDeg   = 0.0f;
            g_rt.pendingDPitchDeg = 0.0f;
            if (g_rt.input.pitchDeg >  85.0f) g_rt.input.pitchDeg =  85.0f;
            if (g_rt.input.pitchDeg < -85.0f) g_rt.input.pitchDeg = -85.0f;

            inSnap = g_rt.input;
            graphics = g_rt.graphics;
            g_rt.input.swapWeapon = false; // one-shot pulse
            doReset = g_rt.pendingReset;
            g_rt.pendingReset = false;
        }

        bool frameOk = false;
        {
            std::lock_guard<std::mutex> vlk(g_rt.vkMtx);
            if (!g_rt.vk.IsReady() || !g_rt.window || g_rt.mapLoading.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
                continue;
            }

            const bool rebuild = g_rt.vk.graphics.rebuild(graphics);
            g_rt.vk.graphics = graphics;
            if (g_rt.needsSwapchainRecreate.exchange(false) || rebuild) {
                if (!g_rt.vk.RecreateSwapchain(g_rt.window)) {
                    g_rt.needsSwapchainRecreate.store(true);
                    continue;
                }
            }

            if (doUpload) {
                if (g_rt.vk.UploadWorldMesh(meshToUpload)) {
                    bo1::engine::OnClipMapLoaded(meshToUpload.spawnPos, meshToUpload.spawnYawRad);
                    float initYawDeg = meshToUpload.spawnYawRad * (180.0f / 3.14159265f);
                    float initPitchDeg = 0.0f;
                    bo1::engine::GetLocalServerSpawnAngles(initYawDeg, initPitchDeg);
                    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
                    g_rt.input.yawDeg   = initYawDeg;
                    g_rt.input.pitchDeg = initPitchDeg;
                    g_rt.input.noclip   = false;
                    g_rt.input.crouch   = false;
                    g_rt.input.prone    = false;
                    g_rt.input.sprint   = false;
                    g_rt.input.fire     = false;
                    g_rt.input.fireAfterAds = false;
                    g_rt.input.use      = false;
                    g_rt.input.reload   = false;
                    g_rt.input.melee    = false;
                    g_rt.input.ads      = false;
                    inSnap = g_rt.input;
                    g_rt.mapLoaded      = true;
                    g_rt.activeMapName  = meshToUpload.zoneName;
                    g_rt.activeTris     = static_cast<uint32_t>(meshToUpload.indices.size() / 3);
                    g_rt.activeTextures = meshToUpload.decodedTextures;
                }
            }

            bo1::engine::RealPlayerView viewSnap{};
            bo1::vk::SkinnedWorldPass skinnedPass{};
            const bo1::vk::SkinnedWorldPass* skinnedPtr = nullptr;

            if (g_rt.mapLoaded) {
                if (bo1::engine::IsLocalServerActive()) {
                    // Fase 2b/3: Servidor Zombies local REAL + skinning DObj/XAnim en vivo
                    bo1::engine::StepLocalServerFrame(inSnap, dt, viewSnap, &skinnedFrame);
                    if (!skinnedFrame.vertices.empty() && !skinnedFrame.indices.empty() && !skinnedFrame.batches.empty()) {
                        skinnedPass.vertices    = skinnedFrame.vertices.data();
                        skinnedPass.vertexCount = static_cast<uint32_t>(skinnedFrame.vertices.size());
                        skinnedPass.indices     = skinnedFrame.indices.data();
                        skinnedPass.indexCount  = static_cast<uint32_t>(skinnedFrame.indices.size());
                        skinnedPass.batches         = skinnedFrame.batches.data();
                        skinnedPass.batchCount      = static_cast<uint32_t>(skinnedFrame.batches.size());
                        skinnedPass.worldBatchCount = skinnedFrame.worldBatchCount;
                        skinnedPass.fxBatchCount    = skinnedFrame.fxBatchCount;
                        skinnedPass.lights          = &skinnedFrame.lights;
                        skinnedPtr = &skinnedPass;
                    }
                } else {
                    if (doReset) {
                        bo1::engine::ResetPlayerToSpawn();
                    }
                    bo1::engine::StepRealPmove(inSnap, dt, viewSnap);
                }
            }

            float camEye[3] = { viewSnap.eyePos[0], viewSnap.eyePos[1], viewSnap.eyePos[2] };
            if (inSnap.thirdPerson) {
                constexpr float kDegToRad = 3.14159265f / 180.0f;
                const float pitchRad = -viewSnap.viewAngles[0] * kDegToRad;
                const float yawRad   =  viewSnap.viewAngles[1] * kDegToRad;
                const float cy = std::cos(yawRad), sy = std::sin(yawRad);
                const float cp = std::cos(pitchRad), sp = std::sin(pitchRad);
                const float fx = cy * cp, fy = sy * cp, fz = sp;
                const float rx = sy, ry = -cy;
                // Over-the-shoulder 3rd-person camera (95 units behind, 14 right, 16 up)
                camEye[0] -= fx * 95.0f - rx * 14.0f;
                camEye[1] -= fy * 95.0f - ry * 14.0f;
                camEye[2] -= fz * 95.0f - 16.0f;
            }
            float mvp[16];
            BuildMvpFromBo1Angles(camEye, viewSnap.viewAngles,
                                  g_rt.vk.Width(), g_rt.vk.Height(), g_rt.vk.PreTransform(),
                                  inSnap.thirdPerson ? 0.0f : viewSnap.adsFrac, float(graphics[Opt::Fov]), mvp);
            bo1::vk::VisionUniforms visU{};
            visU.grade = viewSnap.grade;
            std::memcpy(visU.filmTint,        viewSnap.visionFilmTint,        sizeof(visU.filmTint));
            std::memcpy(visU.filmParams,      viewSnap.visionFilmParams,      sizeof(visU.filmParams));
            std::memcpy(visU.fogColorDensity, viewSnap.visionFogColorDensity, sizeof(visU.fogColorDensity));
            visU.fogStart = viewSnap.visionFogStart;
            frameOk = g_rt.vk.DrawWorldFrame(mvp, camEye, kEmptyDyn, kEmptyDyn, skinnedPtr, &visU);
            if (!frameOk && g_rt.running.load() && g_rt.window) {
                g_rt.vk.RecreateSwapchain(g_rt.window);
            }

            // Structured JSON HUD state for authentic BO1 Zombies HUD in MainActivity
            auto escapeJson = [](const char* s) -> std::string {
                std::string out;
                if (!s) return out;
                for (; *s; ++s) {
                    if (*s == '"' || *s == '\\') out.push_back('\\');
                    if (static_cast<unsigned char>(*s) >= 32) out.push_back(*s);
                }
                return out;
            };
            const std::string escWeap = escapeJson(viewSnap.weaponDisplay[0] ? viewSnap.weaponDisplay : viewSnap.weaponName);
            const std::string escHint = escapeJson(viewSnap.cursorHint);
            const bool isGameOver = viewSnap.serverActive && (viewSnap.health <= 0 || viewSnap.sessionState == 1);
            char dmgArr[192] = "[]";
            if (viewSnap.damageDirCount > 0) {
                size_t p = 0;
                p += static_cast<size_t>(std::snprintf(dmgArr + p, sizeof(dmgArr) - p, "["));
                for (int d = 0; d < viewSnap.damageDirCount && p + 32 < sizeof(dmgArr); ++d) {
                    if (d > 0) dmgArr[p++] = ',';
                    p += static_cast<size_t>(std::snprintf(dmgArr + p, sizeof(dmgArr) - p,
                                                           "[%.1f,%.2f]",
                                                           viewSnap.damageDirs[d].angleDeg,
                                                           viewSnap.damageDirs[d].alpha));
                }
                std::snprintf(dmgArr + p, sizeof(dmgArr) - p, "]");
            }
            std::string heJson = "[";
            for (int hi = 0; hi < viewSnap.hudElemCount; ++hi) {
                const auto& he = viewSnap.hudElems[hi];
                if (hi > 0) heJson += ',';
                char item[384];
                if (he.type == 8) {
                    const std::string escMat = escapeJson(he.material);
                    if (std::fabs(he.rotation) > 0.1f) {
                        std::snprintf(item, sizeof(item),
                            "{\"t\":8,\"m\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"r\":%.1f,\"ao\":%u,\"as\":%u,\"c\":[%u,%u,%u,%u]}",
                            escMat.c_str(), he.x, he.y, he.width, he.height, he.rotation,
                            unsigned(he.alignOrg), unsigned(he.alignScreen),
                            unsigned(he.r), unsigned(he.g), unsigned(he.b), unsigned(he.a));
                    } else {
                        std::snprintf(item, sizeof(item),
                            "{\"t\":8,\"m\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"ao\":%u,\"as\":%u,\"c\":[%u,%u,%u,%u]}",
                            escMat.c_str(), he.x, he.y, he.width, he.height,
                            unsigned(he.alignOrg), unsigned(he.alignScreen),
                            unsigned(he.r), unsigned(he.g), unsigned(he.b), unsigned(he.a));
                    }
                } else {
                    const std::string escTxt = escapeJson(he.text);
                    std::snprintf(item, sizeof(item),
                        "{\"t\":%u,\"s\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"fs\":%.2f,\"ao\":%u,\"as\":%u,\"c\":[%u,%u,%u,%u]}",
                        unsigned(he.type), escTxt.c_str(), he.x, he.y, he.fontScale,
                        unsigned(he.alignOrg), unsigned(he.alignScreen),
                        unsigned(he.r), unsigned(he.g), unsigned(he.b), unsigned(he.a));
                }
                heJson += item;
            }
            heJson += "]";

            char hudHead[1024];
            std::snprintf(
                hudHead, sizeof(hudHead),
                "{\"sv\":%d,\"r\":%d,\"hp\":%d,\"mhp\":%d,\"pts\":%d,\"clip\":%d,\"stk\":%d,\"frag\":%d,"
                "\"k\":%d,\"z\":%d,\"fps\":%.0f,\"ads\":%d,\"lh\":%.3f,\"df\":%.3f,\"dd\":%s,\"perks\":%u,\"over\":%d,\"weap\":\"%s\",\"hint\":\"%s\",\"he\":",
                viewSnap.serverActive ? 1 : 0,
                viewSnap.roundNumber,
                viewSnap.health,
                viewSnap.maxHealth > 0 ? viewSnap.maxHealth : 100,
                viewSnap.score,
                viewSnap.clipAmmo,
                viewSnap.stockAmmo,
                viewSnap.fragAmmo,
                viewSnap.kills,
                viewSnap.liveActors,
                g_rt.fps,
                (viewSnap.adsFrac > 0.25f) ? 1 : 0,
                viewSnap.lowHealthAlpha,
                viewSnap.damageFlashAlpha,
                dmgArr,
                viewSnap.perksMask,
                isGameOver ? 1 : 0,
                escWeap.c_str(),
                escHint.c_str());
            std::string hudFull = hudHead;
            hudFull += heJson;
            hudFull += "}";
            {
                std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
                g_rt.view = viewSnap;
                g_rt.hudJson = std::move(hudFull);
                g_rt.cursorHintStr = viewSnap.cursorHint;
            }
        }

        if (frameOk) {
            constexpr int caps[] = {0,30,45,60,90};
            if (int fps = caps[graphics[Opt::FrameCap]])
                std::this_thread::sleep_until(now + std::chrono::microseconds(1000000 / fps));
            ++frameCounter;
            float fpsElapsed = std::chrono::duration<float>(now - fpsTimer).count();
            if (fpsElapsed >= 0.5f) {
                std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
                g_rt.fps = frameCounter / fpsElapsed;
                frameCounter = 0;
                fpsTimer = now;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }
}

void StopRenderThread() {
    g_rt.running.store(false);
    if (g_rt.renderThread.joinable()) {
        g_rt.renderThread.join();
    }
}

} // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeOnSurfaceCreated(JNIEnv* env, jobject, jobject surface) {
    StopRenderThread();
    std::lock_guard<std::mutex> vlk(g_rt.vkMtx);

    if (g_rt.window) {
        ANativeWindow_release(g_rt.window);
        g_rt.window = nullptr;
    }
    g_rt.window = ANativeWindow_fromSurface(env, surface);
    {
        std::lock_guard<std::mutex> lock(g_rt.inputMtx);
        g_rt.vk.graphics = g_rt.graphics;
    }
    if (g_rt.window && g_rt.vk.Init(g_rt.window)) {
        const auto& c = g_rt.vk.Caps();
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s · VK %u.%u · BO1 Pmove/CM",
                      c.deviceName, VK_VERSION_MAJOR(c.apiVersion), VK_VERSION_MINOR(c.apiVersion));
        {
            std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
            g_rt.gpuInfo = buf;
        }
        JNI_LOGI("Surface Vulkan lista: %s (sizeof(void*)=%zu)", buf, sizeof(void*));

        g_rt.running.store(true);
        g_rt.renderThread = std::thread(RenderLoop);
    }
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeOnSurfaceChanged(JNIEnv*, jobject, jint w, jint h) {
    JNI_LOGI("Surface resized: %dx%d", w, h);
    g_rt.needsSwapchainRecreate.store(true);
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeOnSurfaceDestroyed(JNIEnv*, jobject) {
    StopRenderThread();
    std::lock_guard<std::mutex> vlk(g_rt.vkMtx);
    g_rt.vk.Shutdown();
    if (g_rt.window) {
        ANativeWindow_release(g_rt.window);
        g_rt.window = nullptr;
    }
}

JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetGpuInfo(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    return env->NewStringUTF(g_rt.gpuInfo.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeLoadMap(JNIEnv* env, jobject, jstring jPath, jstring jZone, jstring jSlug, jstring jRoot) {
    auto toStr = [env](jstring js) -> std::string {
        if (!js) return "";
        const char* c = env->GetStringUTFChars(js, nullptr);
        std::string s = c ? c : "";
        env->ReleaseStringUTFChars(js, c);
        return s;
    };
    const std::string path = toStr(jPath);
    const std::string zone = toStr(jZone);
    const std::string slug = toStr(jSlug);
    const std::string root = toStr(jRoot);

    JNI_LOGI("Cargando mapa BO1 (motor real Fase 1): %s (slug=%s)", zone.c_str(), slug.c_str());
    // Pause RenderLoop safely before ResetZoneState() frees ::cm / FastFile blocks!
    g_rt.mapLoading.store(true);
    {
        std::lock_guard<std::mutex> vlk(g_rt.vkMtx);
        g_rt.mapLoaded = false;
    }
    bo1::LoadedWorldMesh mesh = bo1::LoadMapWorldMesh(path, zone, slug, root);
    if (!mesh.ok) {
        g_rt.mapLoading.store(false);
        JNI_LOGE("Error cargando %s: %s", zone.c_str(), mesh.error.c_str());
        return env->NewStringUTF(mesh.error.c_str());
    }

    {
        std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
        g_rt.pendingMesh = std::move(mesh);
        g_rt.hasPendingMesh = true;
    }
    g_rt.mapLoading.store(false);
    return env->NewStringUTF("");
}

JNIEXPORT jboolean JNICALL
Java_com_zona_bo1vk_MainActivity_nativeRestartLevel(JNIEnv*, jobject) {
    g_rt.mapLoading.store(true);
    bool ok = false;
    {
        std::lock_guard<std::mutex> vlk(g_rt.vkMtx);
        ok = bo1::engine::RestartCurrentLocalServer();
        if (ok) {
            float initYawDeg = 0.0f, initPitchDeg = 0.0f;
            bo1::engine::GetLocalServerSpawnAngles(initYawDeg, initPitchDeg);
            std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
            g_rt.input.yawDeg   = initYawDeg;
            g_rt.input.pitchDeg = initPitchDeg;
            g_rt.input.forward  = 0.0f;
            g_rt.input.right    = 0.0f;
            g_rt.input.fire     = false;
            g_rt.input.fireAfterAds = false;
            g_rt.input.use      = false;
            g_rt.input.reload   = false;
            g_rt.input.melee    = false;
            g_rt.input.ads      = false;
            g_rt.input.frag     = false;
            g_rt.input.paused   = false;
        }
    }
    g_rt.mapLoading.store(false);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeSetMoveInput(JNIEnv*, jobject, jfloat fwd, jfloat right, jfloat up) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.input.forward = fwd;
    g_rt.input.right   = right;
    g_rt.input.up      = up;
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeAddLookDelta(JNIEnv*, jobject, jfloat dYawDeg, jfloat dPitchDeg) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.pendingDYawDeg   += dYawDeg;
    g_rt.pendingDPitchDeg += dPitchDeg;
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeSetButton(JNIEnv*, jobject, jint btnId, jboolean pressed) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    const bool p = (pressed == JNI_TRUE);
    switch (btnId) {
        case 0: g_rt.input.jump   = p; break;
        case 1: g_rt.input.sprint = p; break;
        case 2: g_rt.input.crouch = p; if (p) g_rt.input.prone = false; break;
        case 3: g_rt.input.prone  = p; if (p) g_rt.input.crouch = false; break;
        case 4: g_rt.input.fire   = p; break;
        case 5: g_rt.input.use    = p; break;
        case 6: g_rt.input.reload = p; break;
        case 7: g_rt.input.melee  = p; break;
        case 8:  g_rt.input.ads        = p; break;
        case 9:  g_rt.input.frag       = p; break;
        case 10: g_rt.input.tactical   = p; break;
        case 11: g_rt.input.scoreboard = p; break;
        case 12: g_rt.input.fireAfterAds = p; break;
        default: break;
    }
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeSwapWeapon(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.input.swapWeapon = true;
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeSetPaused(JNIEnv*, jobject, jboolean paused) {
    const bool p = (paused == JNI_TRUE);
    {
        std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
        g_rt.input.paused = p;
        if (p) {
            g_rt.input.forward = 0.0f;
            g_rt.input.right   = 0.0f;
            g_rt.input.fire    = false;
            g_rt.input.fireAfterAds = false;
            g_rt.input.use     = false;
            g_rt.input.melee   = false;
        }
    }
    bo1::audio::SetAudioMuted(p);
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeSetAudioMuted(JNIEnv*, jobject, jboolean muted) {
    bo1::audio::SetAudioMuted(muted == JNI_TRUE);
}

JNIEXPORT jboolean JNICALL
Java_com_zona_bo1vk_MainActivity_nativeToggleNoclip(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.input.noclip = !g_rt.input.noclip;
    return g_rt.input.noclip ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_zona_bo1vk_MainActivity_nativeToggleThirdPerson(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.input.thirdPerson = !g_rt.input.thirdPerson;
    return g_rt.input.thirdPerson ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeResetCamera(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    g_rt.pendingReset = true;
}

JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetHudStats(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    return env->NewStringUTF(g_rt.hudJson.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetCursorHint(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> ilk(g_rt.inputMtx);
    return env->NewStringUTF(g_rt.cursorHintStr.c_str());
}

JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeAddTestPoints(JNIEnv*, jobject, jint delta) {
    bo1::engine::AddLocalPlayerTestPoints(static_cast<int>(delta));
}

// Decodes an authentic BO1 .iwi UI texture from the mounted .iwd store into [w, h, ARGB...]
JNIEXPORT jintArray JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetBo1UiTexture(JNIEnv* env, jobject, jstring jName) {
    if (!jName) return nullptr;
    const char* cname = env->GetStringUTFChars(jName, nullptr);
    std::string name = cname ? cname : "";
    env->ReleaseStringUTFChars(jName, cname);
    if (name.empty()) return nullptr;

    bo1::RgbaTexture tex;
    bool ok = false;
    if (strcasecmp(name.c_str(), "white") == 0 || strcasecmp(name.c_str(), "black") == 0) {
        const uint8_t v = (name[0] == 'w' || name[0] == 'W') ? 255 : 0;
        tex.width = 2;
        tex.height = 2;
        tex.pixels = { v,v,v,255, v,v,v,255, v,v,v,255, v,v,v,255 };
        ok = true;
    } else {
        const std::string resolvedImg = bo1::ResolveMaterialDiffuseImageName(name.c_str());
        const uint32_t maxDim = (name.find("font") != std::string::npos ||
                                 resolvedImg.find("font") != std::string::npos)
                                    ? 2048u
                                    : 512u;
        if (!resolvedImg.empty()) {
            ok = bo1::audio::DecodeMountedIwiTexture(resolvedImg.c_str(), tex, maxDim);
        }
        if (!ok) {
            ok = bo1::audio::DecodeMountedIwiTexture(name.c_str(), tex, maxDim);
        }
    }
    if (!ok || tex.width == 0 || tex.height == 0 ||
        tex.pixels.size() < static_cast<size_t>(tex.width) * tex.height * 4u) {
        JNI_LOGI("UI texture '%s' not found in mounted .iwd store", name.c_str());
        return nullptr;
    }

    const size_t pixCount = static_cast<size_t>(tex.width) * tex.height;
    std::vector<jint> out(2 + pixCount);
    out[0] = static_cast<jint>(tex.width);
    out[1] = static_cast<jint>(tex.height);
    for (size_t i = 0; i < pixCount; ++i) {
        const uint32_t r = tex.pixels[i * 4 + 0];
        const uint32_t g = tex.pixels[i * 4 + 1];
        const uint32_t b = tex.pixels[i * 4 + 2];
        const uint32_t a = tex.pixels[i * 4 + 3];
        out[2 + i] = static_cast<jint>((a << 24) | (r << 16) | (g << 8) | b);
    }

    jintArray arr = env->NewIntArray(static_cast<jsize>(out.size()));
    if (arr) {
        env->SetIntArrayRegion(arr, 0, static_cast<jsize>(out.size()), out.data());
    }
    JNI_LOGI("[UI-TEX] Decoded authentic BO1 '%s' (%ux%u)", name.c_str(), tex.width, tex.height);
    return arr;
}

// Exports an authentic BO1 Font_s asset (ASSET_TYPE_FONT -> Material atlas + Glyph table) as JSON
JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetBo1FontJson(JNIEnv* env, jobject, jstring jPref) {
    std::string pref;
    if (jPref) {
        const char* c = env->GetStringUTFChars(jPref, nullptr);
        if (c) pref = c;
        env->ReleaseStringUTFChars(jPref, c);
    }

    XAssetHeader fonts[32]{};
    const int nFonts = DB_GetAllXAssetOfType(ASSET_TYPE_FONT, fonts, 32);
    const Font_s* best = nullptr;
    for (int i = 0; i < nFonts; ++i) {
        const Font_s* f = fonts[i].font;
        if (!f || !f->glyphs || f->glyphCount <= 0 || !f->material || !f->material->info.name) continue;
        JNI_LOGI("[BO1-FONT] Loaded Font_s[%d]: '%s' h=%d glyphs=%d mat='%s'",
                 i, f->fontName ? f->fontName : "?", f->pixelHeight, f->glyphCount, f->material->info.name);
        if (!pref.empty() && f->fontName && strcasecmp(f->fontName, pref.c_str()) == 0) {
            best = f;
        }
        if (!best) {
            best = f;
        } else if (pref.empty() || !best->fontName || strcasecmp(best->fontName, pref.c_str()) != 0) {
            // Prefer high-res normal/big/objective font (pixelHeight ~ 24..64) with full ASCII
            auto scoreFont = [](const Font_s* fn) -> int {
                int s = fn->glyphCount;
                if (fn->pixelHeight >= 24 && fn->pixelHeight <= 64) s += 500;
                if (fn->fontName && (std::strstr(fn->fontName, "big") || std::strstr(fn->fontName, "normal") ||
                                     std::strstr(fn->fontName, "objective") || std::strstr(fn->fontName, "extraBig"))) {
                    s += 300;
                }
                return s;
            };
            if (scoreFont(f) > scoreFont(best)) best = f;
        }
    }
    if (!best) return env->NewStringUTF("");

    std::string out;
    out.reserve(8192);
    char hdr[256];
    std::snprintf(hdr, sizeof(hdr), "{\"name\":\"%s\",\"mat\":\"%s\",\"h\":%d,\"g\":{",
                  best->fontName ? best->fontName : "",
                  best->material->info.name,
                  best->pixelHeight > 0 ? best->pixelHeight : 32);
    out += hdr;
    bool first = true;
    for (int i = 0; i < best->glyphCount; ++i) {
        const Glyph& g = best->glyphs[i];
        if (g.letter < 32u || g.letter > 255u) continue;
        char entry[128];
        std::snprintf(entry, sizeof(entry),
                      "%s\"%u\":[%d,%d,%u,%u,%u,%.5f,%.5f,%.5f,%.5f]",
                      first ? "" : ",",
                      unsigned(g.letter),
                      int(g.x0), int(g.y0),
                      unsigned(g.dx), unsigned(g.pixelWidth), unsigned(g.pixelHeight),
                      g.s0, g.t0, g.s1, g.t1);
        out += entry;
        first = false;
    }
    out += "}}";
    JNI_LOGI("[BO1-FONT] Exported authentic BO1 font '%s' (h=%d, mat='%s', bytes=%zu)",
             best->fontName ? best->fontName : "?", best->pixelHeight, best->material->info.name, out.size());
    return env->NewStringUTF(out.c_str());
}

// Resolves an authentic BO1 LocalizeEntry string from loaded FastFiles (en_*.ff)
JNIEXPORT jstring JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGetBo1Localize(JNIEnv* env, jobject, jstring jRef, jstring jFallback) {
    const char* cref = jRef ? env->GetStringUTFChars(jRef, nullptr) : nullptr;
    const char* cfb  = jFallback ? env->GetStringUTFChars(jFallback, nullptr) : nullptr;
    std::string ref = cref ? cref : "";
    std::string fb  = cfb ? cfb : "";
    if (cref) env->ReleaseStringUTFChars(jRef, cref);
    if (cfb)  env->ReleaseStringUTFChars(jFallback, cfb);

    const char* loc = ref.empty() ? nullptr : SEH_LocalizeTextMessage(ref.c_str(), "UI", LOCMSG_SAFE);
    if (loc && loc[0] && std::strcmp(loc, ref.c_str()) != 0) {
        return env->NewStringUTF(loc);
    }
    return env->NewStringUTF(fb.c_str());
}

} // extern "C"

extern "C" JNIEXPORT void JNICALL
Java_com_zona_bo1vk_MainActivity_nativeGraphics(JNIEnv* env, jobject, jintArray values) {
    using Opt = bo1::vk::GraphicsOptions;
    if (!values || env->GetArrayLength(values) != Opt::Count) return;
    Opt next;
    env->GetIntArrayRegion(values, 0, Opt::Count, next.values.data());
    if (env->ExceptionCheck()) return;
    next.validate();
    std::lock_guard<std::mutex> lock(g_rt.inputMtx);
    g_rt.graphics = next;
    __android_log_print(ANDROID_LOG_INFO, "BO1-VK", "Graphics: scale=%d lights=%d bloom=%d debug=%d",
        next[Opt::Scale], next[Opt::Lights], next[Opt::Bloom], next[Opt::Debug]);
}
