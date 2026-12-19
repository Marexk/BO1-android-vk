#pragma once
#include <cstdint>

namespace bo1::engine {

// Authentic BO1 VisionSet parameters evaluated each frame for Vulkan shader push constants
// (ported from engine/cgame/cg_visionsets.cpp: visionDefFields, LoadVisionFile, LerpVisionSet).
struct FilmGrade {
    float bands[3][4]{};   // Tint RGB, saturation for shadows, midtones and highlights
    float contrast[4]{};   // Per-band contrast, film strength
    float bleach[3]{};
    uint32_t edges{};      // Four UNORM8 thresholds
};
static_assert(sizeof(FilmGrade) == 80);

struct VisionSetRenderParams {
    FilmGrade grade{};
    float filmTint[4]        = { 1.0f, 1.0f, 1.0f, 0.0f }; // rgb = midTint*lightTint, a = filmEnable (0..1)
    float filmParams[4]      = { 1.0f, 1.0f, 0.0f, 0.92f }; // x = saturation, y = contrast, z = bleach, w = fogMaxOpacity
    float fogColorDensity[4] = { 0.008f, 0.009f, 0.012f, 0.00055f }; // rgb = fog color, a = density (1/halfwayDist)
    float fogStart           = 120.0f; // authentic GfxFog::fogStart
    char  activeName[64]     = "default";
};

void ResetVisionSets();
bool StartVisionSetNakedLerp(const char* name, int durationMs, int nowMs);
bool StartVisionSetDamageLerp(bool enable, const char* name, int durationMs, int nowMs);
void SetSunLightOverride(float r, float g, float b);
void ResetSunLightOverride();
// Authentic BO1 GfxFog (g_cmds_mp.cpp:G_setfog CS 10 + cg_scr_sp_client.cpp:setVolFog/setExpFog)
void StartFogLerp(float startDist, float density, float r, float g, float b, float maxOpacity, int durationMs, int nowMs);
void ParseServerFogConfigString(const char* fogStr, int nowMs);
const char* GetCurrentVisionSetNakedName();
void EvaluateVisionSet(int nowMs, VisionSetRenderParams& out);

} // namespace bo1::engine
