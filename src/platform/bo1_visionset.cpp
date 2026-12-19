#include "platform/bo1_visionset.h"

#include <android/log.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <strings.h>

#include <database/db_registry.h>
#include <universal/q_parse.h>
#include <universal/q_shared.h>
#include <zlib.h>

#define VIS_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "BO1-VIS", __VA_ARGS__)

namespace bo1::engine {
namespace {

struct Bo1VisionVars {
    bool  filmEnable = false;
    float midStart = 0.32f, midEnd = 0.65f;
    float darkFeather = 0.8f, lightFeather = 0.8f;
    float filmContrast[3]   = { 1.0f, 1.0f, 1.0f };
    float filmSaturation[3] = { 1.0f, 1.0f, 1.0f };
    float filmDarkTint[3]   = { 1.0f, 1.0f, 1.0f };
    float filmMidTint[3]    = { 1.0f, 1.0f, 1.0f };
    float filmLightTint[3]  = { 1.0f, 1.0f, 1.0f };
    float filmBleach[3]     = { 0.0f, 0.0f, 0.0f };
    float reviveEdgeSat     = 1.0f;
    bool  reviveEnable      = false;
    char  name[64]          = "";
};

struct VisionLerpChannel {
    Bo1VisionVars from{};
    Bo1VisionVars to{};
    int  startMs    = 0;
    int  durationMs = 0;
    bool active     = false;
};

static Bo1VisionVars     g_cache[8]{};
static char              g_cacheNames[8][64]{};
static VisionLerpChannel g_naked{};
static VisionLerpChannel g_damage{};
static bool              g_damageActive = false;
static char              g_nakedName[64] = "default";
static bool              g_sunOverrideActive = false;
static float             g_sunOverride[3] = { 1.0f, 1.0f, 1.0f };

struct Bo1FogVars {
    float startDist  = 120.0f;
    float density    = 0.00055f; // 1.0 / halfwayDist
    float color[3]   = { 0.008f, 0.009f, 0.012f };
    float maxOpacity = 0.92f;
};
struct FogLerpChannel {
    Bo1FogVars from{};
    Bo1FogVars to{};
    int  startMs    = 0;
    int  durationMs = 0;
    bool active     = false;
};
static FogLerpChannel g_fog{};

static Bo1FogVars EvalFogChannel(const FogLerpChannel& ch, int nowMs) {
    if (!ch.active) return Bo1FogVars{};
    if (ch.durationMs <= 0 || nowMs >= ch.startMs + ch.durationMs) return ch.to;
    if (nowMs <= ch.startMs) return ch.from;
    const float t = std::max(0.0f, std::min(1.0f, static_cast<float>(nowMs - ch.startMs) / static_cast<float>(ch.durationMs)));
    const float inv = 1.0f - t;
    Bo1FogVars cur{};
    cur.startDist  = ch.from.startDist  * inv + ch.to.startDist  * t;
    cur.density    = ch.from.density    * inv + ch.to.density    * t;
    cur.maxOpacity = ch.from.maxOpacity * inv + ch.to.maxOpacity * t;
    for (int i = 0; i < 3; ++i) cur.color[i] = ch.from.color[i] * inv + ch.to.color[i] * t;
    return cur;
}

static bool ParseVisionBuffer(const char* buf, Bo1VisionVars& out) {
    if (!buf || !buf[0]) return false;
    const char* p = buf;
    Com_BeginParseSession("vision");
    while (true) {
        // Com_ParseOnLine reuses the parser's token buffer.
        const std::string key = Com_Parse(&p)->token;
        if (key.empty()) break;
        const char* tok = key.c_str();
        const char* val = Com_ParseOnLine(&p)->token;
        if (val && val[0]) {
            if (strcasecmp(tok, "r_filmEnable") == 0) {
                int iv = 0;
                if (std::sscanf(val, "%i", &iv) == 1) out.filmEnable = (iv != 0);
            } else if (strcasecmp(tok, "r_filmMidStart") == 0) {
                std::sscanf(val, "%f", &out.midStart);
            } else if (strcasecmp(tok, "r_filmMidEnd") == 0) {
                std::sscanf(val, "%f", &out.midEnd);
            } else if (strcasecmp(tok, "r_filmDarkFeather") == 0) {
                std::sscanf(val, "%f", &out.darkFeather);
            } else if (strcasecmp(tok, "r_filmLightFeather") == 0) {
                std::sscanf(val, "%f", &out.lightFeather);
            } else if (strcasecmp(tok, "r_filmContrast") == 0) {
                float v[3]{};
                int n = std::sscanf(val, "%f %f %f", &v[0], &v[1], &v[2]);
                if (n == 3) { out.filmContrast[0] = v[0]; out.filmContrast[1] = v[1]; out.filmContrast[2] = v[2]; }
                else if (n == 1) { out.filmContrast[0] = out.filmContrast[1] = out.filmContrast[2] = v[0]; }
            } else if (strcasecmp(tok, "r_filmSaturation") == 0) {
                float v[3]{};
                int n = std::sscanf(val, "%f %f %f", &v[0], &v[1], &v[2]);
                if (n == 3) { out.filmSaturation[0] = v[0]; out.filmSaturation[1] = v[1]; out.filmSaturation[2] = v[2]; }
                else if (n == 1) { out.filmSaturation[0] = out.filmSaturation[1] = out.filmSaturation[2] = v[0]; }
            } else if (strcasecmp(tok, "r_filmDarkTint") == 0) {
                std::sscanf(val, "%f %f %f", &out.filmDarkTint[0], &out.filmDarkTint[1], &out.filmDarkTint[2]);
            } else if (strcasecmp(tok, "r_filmMidTint") == 0) {
                std::sscanf(val, "%f %f %f", &out.filmMidTint[0], &out.filmMidTint[1], &out.filmMidTint[2]);
            } else if (strcasecmp(tok, "r_filmLightTint") == 0) {
                std::sscanf(val, "%f %f %f", &out.filmLightTint[0], &out.filmLightTint[1], &out.filmLightTint[2]);
            } else if (strcasecmp(tok, "r_filmBleach") == 0) {
                float v[3]{};
                int n = std::sscanf(val, "%f %f %f", &v[0], &v[1], &v[2]);
                if (n == 3) { out.filmBleach[0] = v[0]; out.filmBleach[1] = v[1]; out.filmBleach[2] = v[2]; }
                else if (n == 1) { out.filmBleach[0] = out.filmBleach[1] = out.filmBleach[2] = v[0]; }
            } else if (strcasecmp(tok, "r_reviveFX_enable") == 0) {
                int iv = 0;
                if (std::sscanf(val, "%i", &iv) == 1) out.reviveEnable = (iv != 0);
            } else if (strcasecmp(tok, "r_reviveFX_edgeSaturation") == 0) {
                std::sscanf(val, "%f", &out.reviveEdgeSat);
            }
        }
        Com_SkipRestOfLine(&p);
    }
    Com_EndParseSession();
    return true;
}

static bool LoadVisionFromRawFile(const char* name, Bo1VisionVars& out) {
    if (!name || !name[0]) return false;
    char path[128];
    std::snprintf(path, sizeof(path), "vision/%s.vision", name);
    XAssetHeader hdr = DB_FindXAssetHeader(ASSET_TYPE_RAWFILE, path, false, -1);
    const RawFile* rf = hdr.rawfile;
    if (!rf || !rf->buffer || rf->len <= 0) {
        return false;
    }

    // RawFile in BO1 FastFiles may be plain text or zlib-compressed (same check as Com_LoadRawTextFile)
    const char* textPtr = rf->buffer;
    std::string decompressed;
    if (rf->len > 8 && static_cast<unsigned char>(rf->buffer[8]) == 0x78) {
        uLongf outLen = 0;
        std::memcpy(&outLen, rf->buffer, 4);
        if (outLen > 0 && outLen < 65536) {
            decompressed.resize(outLen + 1, '\0');
            uLongf dstLen = outLen;
            if (uncompress(reinterpret_cast<Bytef*>(&decompressed[0]), &dstLen,
                           reinterpret_cast<const Bytef*>(rf->buffer + 8),
                           static_cast<uLong>(rf->len - 8)) == Z_OK) {
                textPtr = decompressed.c_str();
            }
        }
    }

    const bool ok = ParseVisionBuffer(textPtr, out);
    VIS_LOGI("Vision source %s len=%d film=%d sat=%.2f con=%.2f", name, rf->len,
             out.filmEnable, out.filmSaturation[0], out.filmContrast[0]);
    if (ok) {
        std::snprintf(out.name, sizeof(out.name), "%s", name);
    }
    return ok;
}

// Authentic 8-slot cache from cg_visionsets.cpp:GetVisionSet
static bool GetCachedVisionSet(const char* name, Bo1VisionVars& out) {
    if (!name || !name[0]) return false;
    for (int i = 0; i < 8; ++i) {
        if (g_cacheNames[i][0] && strcasecmp(g_cacheNames[i], name) == 0) {
            out = g_cache[i];
            return true;
        }
    }
    int slot = 0;
    while (slot < 8 && g_cacheNames[slot][0]) ++slot;
    if (slot == 8) slot = 0;

    // Preserve previous occupant defaults if fields are omitted (authentic BO1 SP behavior)
    Bo1VisionVars parsed = g_cacheNames[slot][0] ? g_cache[slot] : Bo1VisionVars{};
    if (!LoadVisionFromRawFile(name, parsed)) {
        if (strcasecmp(name, "default") != 0 && LoadVisionFromRawFile("default", parsed)) {
            std::snprintf(parsed.name, sizeof(parsed.name), "%s", name);
        } else {
            return false;
        }
    }
    g_cache[slot] = parsed;
    std::snprintf(g_cacheNames[slot], sizeof(g_cacheNames[slot]), "%s", name);
    out = parsed;
    VIS_LOGI("[VISION] Loaded 'vision/%s.vision' -> filmEnable=%d sat=%.2f contrast=%.2f midTint=(%.2f,%.2f,%.2f) darkTint=(%.2f,%.2f,%.2f)",
             name, parsed.filmEnable ? 1 : 0, parsed.filmSaturation[0], parsed.filmContrast[0],
             parsed.filmMidTint[0], parsed.filmMidTint[1], parsed.filmMidTint[2],
             parsed.filmDarkTint[0], parsed.filmDarkTint[1], parsed.filmDarkTint[2]);
    return true;
}

static float SmoothStep01(float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    return t * t * (3.0f - 2.0f * t);
}

static void LerpVisionVars(const Bo1VisionVars& a, const Bo1VisionVars& b, float frac, Bo1VisionVars& out) {
    const float inv = 1.0f - frac;
    out.filmEnable = (frac > 0.5f) ? b.filmEnable : a.filmEnable;
    out.reviveEnable = (frac > 0.5f) ? b.reviveEnable : a.reviveEnable;
    out.midStart = a.midStart * inv + b.midStart * frac;
    out.midEnd = a.midEnd * inv + b.midEnd * frac;
    out.darkFeather = a.darkFeather * inv + b.darkFeather * frac;
    out.lightFeather = a.lightFeather * inv + b.lightFeather * frac;
    out.reviveEdgeSat = a.reviveEdgeSat * inv + b.reviveEdgeSat * frac;
    for (int i = 0; i < 3; ++i) {
        out.filmContrast[i]   = a.filmContrast[i]   * inv + b.filmContrast[i]   * frac;
        out.filmSaturation[i] = a.filmSaturation[i] * inv + b.filmSaturation[i] * frac;
        out.filmDarkTint[i]   = a.filmDarkTint[i]   * inv + b.filmDarkTint[i]   * frac;
        out.filmMidTint[i]    = a.filmMidTint[i]    * inv + b.filmMidTint[i]    * frac;
        out.filmLightTint[i]  = a.filmLightTint[i]  * inv + b.filmLightTint[i]  * frac;
        out.filmBleach[i]     = a.filmBleach[i]     * inv + b.filmBleach[i]     * frac;
    }
    std::snprintf(out.name, sizeof(out.name), "%s", b.name);
}

static Bo1VisionVars EvalChannel(const VisionLerpChannel& ch, int nowMs) {
    if (!ch.active) return Bo1VisionVars{};
    if (ch.durationMs <= 0 || nowMs >= ch.startMs + ch.durationMs) return ch.to;
    if (nowMs <= ch.startMs) return ch.from;
    const float raw = static_cast<float>(nowMs - ch.startMs) / static_cast<float>(ch.durationMs);
    Bo1VisionVars cur{};
    LerpVisionVars(ch.from, ch.to, SmoothStep01(raw), cur);
    return cur;
}

} // namespace

void ResetVisionSets() {
    for (int i = 0; i < 8; ++i) {
        g_cache[i] = Bo1VisionVars{};
        g_cacheNames[i][0] = '\0';
    }
    g_naked = VisionLerpChannel{};
    g_damage = VisionLerpChannel{};
    g_damageActive = false;
    std::snprintf(g_nakedName, sizeof(g_nakedName), "default");
    g_sunOverrideActive = false;
    g_sunOverride[0] = g_sunOverride[1] = g_sunOverride[2] = 1.0f;
    g_fog = FogLerpChannel{};
}

void StartFogLerp(float startDist, float density, float r, float g, float b, float maxOpacity, int durationMs, int nowMs) {
    Bo1FogVars target{};
    target.startDist  = std::max(0.0f, startDist);
    target.density    = std::max(0.0f, std::min(1.0f, density));
    target.color[0]   = std::max(0.0f, std::min(1.0f, r));
    target.color[1]   = std::max(0.0f, std::min(1.0f, g));
    target.color[2]   = std::max(0.0f, std::min(1.0f, b));
    target.maxOpacity = std::max(0.0f, std::min(1.0f, maxOpacity));

    const Bo1FogVars cur = g_fog.active ? EvalFogChannel(g_fog, nowMs) : target;
    g_fog.from       = cur;
    g_fog.to         = target;
    g_fog.startMs    = nowMs;
    g_fog.durationMs = std::max(0, durationMs);
    g_fog.active     = true;
    VIS_LOGI("[FOG] start=%.1f density=%.6f (half=%.1f) rgb=(%.3f,%.3f,%.3f) maxOp=%.2f dur=%dms",
             target.startDist, target.density,
             (target.density > 1e-6f) ? (1.0f / target.density) : 0.0f,
             target.color[0], target.color[1], target.color[2],
             target.maxOpacity, g_fog.durationMs);
}

void ParseServerFogConfigString(const char* fogStr, int nowMs) {
    if (!fogStr || !fogStr[0] || (fogStr[0] == '0' && fogStr[1] == '\0')) {
        return;
    }
    // Authentic BO1 Scr_SetFog format (g_scr_main_mp.cpp:9583):
    // start density heightDensity baseHeight r g b timeMs colorScale sunR sunG sunB sunDirX sunDirY sunDirZ sunStartAng sunEndAng maxFogOpacity
    float startDist = 0.0f, density = 0.0f, heightDens = 0.0f, baseHeight = 0.0f;
    float r = 0.0f, g = 0.0f, b = 0.0f, colorScale = 1.0f;
    float sunR = 0.0f, sunG = 0.0f, sunB = 0.0f;
    float sdx = 0.0f, sdy = 0.0f, sdz = 0.0f, sAng0 = 0.0f, sAng1 = 0.0f, maxOp = 1.0f;
    int timeMs = 0;
    const int n = std::sscanf(fogStr,
        "%f %f %f %f %f %f %f %d %f %f %f %f %f %f %f %f %f %f",
        &startDist, &density, &heightDens, &baseHeight,
        &r, &g, &b, &timeMs, &colorScale,
        &sunR, &sunG, &sunB, &sdx, &sdy, &sdz, &sAng0, &sAng1, &maxOp);
    if (n >= 7) {
        if (n < 18) maxOp = 1.0f;
        if (n >= 9 && colorScale > 0.0f) {
            r *= colorScale; g *= colorScale; b *= colorScale;
        }
        StartFogLerp(startDist, density, r, g, b, maxOp, timeMs, nowMs);
    }
}

bool StartVisionSetNakedLerp(const char* name, int durationMs, int nowMs) {
    if (!name || !name[0]) return false;
    Bo1VisionVars target{};
    if (!GetCachedVisionSet(name, target)) return false;

    Bo1VisionVars cur = g_naked.active ? EvalChannel(g_naked, nowMs) : target;
    g_naked.from       = cur;
    g_naked.to         = target;
    VIS_LOGI("Film bands enabled=%d saturation=%.2f/%.2f/%.2f range=%.2f..%.2f",
             target.filmEnable, target.filmSaturation[0], target.filmSaturation[1],
             target.filmSaturation[2], target.midStart, target.midEnd);
    g_naked.startMs    = nowMs;
    g_naked.durationMs = std::max(0, durationMs);
    g_naked.active     = true;
    std::snprintf(g_nakedName, sizeof(g_nakedName), "%s", name);
    VIS_LOGI("[VISION] VisionSetNaked -> '%s' (duration=%dms)", name, g_naked.durationMs);
    return true;
}

bool StartVisionSetDamageLerp(bool enable, const char* name, int durationMs, int nowMs) {
    const char* targetName = enable ? ((name && name[0]) ? name : "low_health") : g_nakedName;
    Bo1VisionVars target{};
    if (!GetCachedVisionSet(targetName, target)) {
        g_damageActive = false;
        return false;
    }
    Bo1VisionVars cur = g_damage.active ? EvalChannel(g_damage, nowMs)
                                        : (g_naked.active ? EvalChannel(g_naked, nowMs) : target);
    g_damage.from       = cur;
    g_damage.to         = target;
    g_damage.startMs    = nowMs;
    g_damage.durationMs = std::max(0, durationMs);
    g_damage.active     = true;
    g_damageActive      = enable;
    return true;
}

void SetSunLightOverride(float r, float g, float b) {
    g_sunOverrideActive = true;
    g_sunOverride[0] = std::max(0.15f, std::min(2.5f, r));
    g_sunOverride[1] = std::max(0.15f, std::min(2.5f, g));
    g_sunOverride[2] = std::max(0.15f, std::min(2.5f, b));
}

void ResetSunLightOverride() {
    g_sunOverrideActive = false;
    g_sunOverride[0] = g_sunOverride[1] = g_sunOverride[2] = 1.0f;
}

const char* GetCurrentVisionSetNakedName() {
    return g_nakedName;
}

void EvaluateVisionSet(int nowMs, VisionSetRenderParams& out) {
    out = VisionSetRenderParams{};
    Bo1VisionVars cur{};
    if (g_damage.active && (g_damageActive || nowMs < g_damage.startMs + g_damage.durationMs)) {
        cur = EvalChannel(g_damage, nowMs);
    } else if (g_naked.active) {
        cur = EvalChannel(g_naked, nowMs);
    } else {
        return;
    }

    // rb_postfx.cpp: preserve per-band parameters instead of averaging the three grades.
    auto clamp01 = [](float x) { return std::max(0.0f, std::min(1.0f, x)); };
    const float* tints[] = {cur.filmDarkTint, cur.filmMidTint, cur.filmLightTint};
    auto& grade = out.grade;
    for (int i=0; i<3; ++i) {
        for (int c=0; c<3; ++c) {
            const float tint = tints[i][c] * (g_sunOverrideActive ? g_sunOverride[c] : 1.0f);
            grade.bands[i][c] = std::max(0.0f, std::min(2.0f, tint));
        }
        const float sat = cur.reviveEnable ? std::min(cur.filmSaturation[i], cur.reviveEdgeSat)
                                          : cur.filmSaturation[i];
        grade.bands[i][3] = std::max(0.0f, std::min(2.0f, sat));
        grade.contrast[i] = std::max(0.5f, std::min(2.0f, cur.filmContrast[i]));
        grade.bleach[i] = clamp01(cur.filmBleach[i]);
    }
    grade.contrast[3] = cur.filmEnable ? 0.65f : 0.0f;
    const float midS = clamp01(cur.midStart);
    const float midE = std::max(midS, clamp01(cur.midEnd));
    const float edges[] = {midS * (1.0f - clamp01(cur.darkFeather)), midS, midE,
                           midE + (1.0f - midE) * clamp01(cur.lightFeather)};
    for (int i=0; i<4; ++i)
        grade.edges |= static_cast<uint32_t>(edges[i] * 255.0f + 0.5f) << (8*i);

    // Authentic BO1 GfxFog (from server CS 10 or CSC setVolFog/setExpFog)
    if (g_fog.active) {
        const Bo1FogVars fg = EvalFogChannel(g_fog, nowMs);
        out.fogColorDensity[0] = fg.color[0];
        out.fogColorDensity[1] = fg.color[1];
        out.fogColorDensity[2] = fg.color[2];
        out.fogColorDensity[3] = fg.density;
        out.fogStart           = fg.startDist;
        out.filmParams[3]      = fg.maxOpacity;
    } else {
        out.fogColorDensity[0] = 0.008f * std::max(0.4f, std::min(2.0f, cur.filmDarkTint[0]));
        out.fogColorDensity[1] = 0.009f * std::max(0.4f, std::min(2.0f, cur.filmDarkTint[1]));
        out.fogColorDensity[2] = 0.012f * std::max(0.4f, std::min(2.0f, cur.filmDarkTint[2]));
        out.fogColorDensity[3] = 0.00055f;
        out.fogStart           = 120.0f;
        out.filmParams[3]      = 0.92f;
    }

    std::snprintf(out.activeName, sizeof(out.activeName), "%s", cur.name[0] ? cur.name : g_nakedName);
}

} // namespace bo1::engine
