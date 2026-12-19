// Authentic Phase 3 DObj/XAnim Skeletal Skinning for Live Server Entities in Vulkan 1.1
// Uses real Com_GetServerDObj -> G_DObjCalcPose -> DObjGetRotTransArray -> XSurface 1/2/3/4-bone skinning.

#include "platform/bo1_skinned_scene.h"
#include "platform/bo1_db_bridge.h"
#include "platform/bo1_audio_android.h"

#include <android/log.h>

#include <qcommon/common.h>
#include <qcommon/dobj_management.h>
#include <xanim/dobj.h>
#include <xanim/dobj_skel.h>
#include <xanim/dobj_utils.h>
#include <xanim/xanim.h>
#include <xanim/xmodel.h>
#include <xanim/xmodel_utils.h>
#include <database/db_registry.h>
#include <gfx_d3d/r_xsurface.h>
#include <gfx_d3d/r_material.h>
#include <game/actor.h>
#include <game_mp/g_main_mp.h>
#include <game_mp/g_utils_mp.h>
#include <server_mp/sv_init_mp.h>
#include <server_mp/sv_main_mp.h>
#include <clientscript/cscr_main.h>
#include <clientscript/cscr_stringlist.h>
#include <clientscript/cscr_variable.h>
#include <clientscript/scr_const.h>
#include <stringed/stringed_hooks.h>
#include <bgame/bg_local.h>
#include <bgame/bg_misc.h>
#include <bgame/bg_weapons.h>
#include <bgame/bg_weapons_ammo.h>
#include <bgame/bg_weapons_def.h>
#include <universal/surfaceflags.h>
#include <cgame/cg_effects_load_obj.h>
#include <bgame/bg_weapons_view.h>
#include <gfx_d3d/fxprimitives.h>
#include <universal/com_math.h>
#include <universal/com_math_anglevectors.h>
#include <universal/dvar.h>
#include <ui/ui_shared.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

extern unsigned int __cdecl SV_GetConfigstringConst(unsigned int index);
extern int __cdecl SV_DObjCreateSkelForBones(DObj* obj, int* partBits);
extern int __cdecl DB_GetAllXAssetOfType(XAssetType type, XAssetHeader* assets, int maxCount);

namespace bo1::engine {

namespace {

constexpr uint32_t kMaxSkinnedVertsPerFrame   = 260000u;
constexpr uint32_t kMaxSkinnedIndicesPerFrame = 520000u;

// Exact Treyarch math from engine/EffectsCore/fx_marks.cpp:2516
inline void QuatToSkelMat(const DObjAnimMat* mat, DObjSkelMat* out) {
    float tw = mat->transWeight;
    const float q0 = mat->quat[0], q1 = mat->quat[1], q2 = mat->quat[2], q3 = mat->quat[3];
    if (!std::isfinite(tw) || tw <= 1e-7f) {
        const float n2 = q0*q0 + q1*q1 + q2*q2 + q3*q3;
        if (n2 > 1e-7f && std::isfinite(n2)) {
            tw = 2.0f / n2;
        } else {
            out->axis[0][0] = 1.0f; out->axis[0][1] = 0.0f; out->axis[0][2] = 0.0f; out->axis[0][3] = 0.0f;
            out->axis[1][0] = 0.0f; out->axis[1][1] = 1.0f; out->axis[1][2] = 0.0f; out->axis[1][3] = 0.0f;
            out->axis[2][0] = 0.0f; out->axis[2][1] = 0.0f; out->axis[2][2] = 1.0f; out->axis[2][3] = 0.0f;
            out->origin[0] = mat->trans[0]; out->origin[1] = mat->trans[1]; out->origin[2] = mat->trans[2]; out->origin[3] = 1.0f;
            return;
        }
    }
    const float sx = tw * q0, sy = tw * q1, sz = tw * q2;
    const float xx = sx * q0, xy = sx * q1, xz = sx * q2, xw = sx * q3;
    const float yy = sy * q1, yz = sy * q2, yw = sy * q3;
    const float zz = sz * q2, zw = sz * q3;

    out->axis[0][0] = 1.0f - (yy + zz);
    out->axis[0][1] = xy + zw;
    out->axis[0][2] = xz - yw;
    out->axis[0][3] = 0.0f;
    out->axis[1][0] = xy - zw;
    out->axis[1][1] = 1.0f - (xx + zz);
    out->axis[1][2] = yz + xw;
    out->axis[1][3] = 0.0f;
    out->axis[2][0] = xz + yw;
    out->axis[2][1] = yz - xw;
    out->axis[2][2] = 1.0f - (xx + yy);
    out->axis[2][3] = 0.0f;
    out->origin[0]  = mat->trans[0];
    out->origin[1]  = mat->trans[1];
    out->origin[2]  = mat->trans[2];
    out->origin[3]  = 1.0f;
}

// Exact Treyarch math from engine/EffectsCore/fx_marks.cpp:2775
inline void QuatToInverseSkelMat(const DObjAnimMat* mat, DObjSkelMat* out) {
    DObjSkelMat fwd{};
    QuatToSkelMat(mat, &fwd);
    out->axis[0][0] = fwd.axis[0][0]; out->axis[0][1] = fwd.axis[1][0]; out->axis[0][2] = fwd.axis[2][0]; out->axis[0][3] = 0.0f;
    out->axis[1][0] = fwd.axis[0][1]; out->axis[1][1] = fwd.axis[1][1]; out->axis[1][2] = fwd.axis[2][1]; out->axis[1][3] = 0.0f;
    out->axis[2][0] = fwd.axis[0][2]; out->axis[2][1] = fwd.axis[1][2]; out->axis[2][2] = fwd.axis[2][2]; out->axis[2][3] = 0.0f;
    const float tx = mat->trans[0], ty = mat->trans[1], tz = mat->trans[2];
    out->origin[0] = -(tx * out->axis[0][0] + ty * out->axis[1][0] + tz * out->axis[2][0]);
    out->origin[1] = -(tx * out->axis[0][1] + ty * out->axis[1][1] + tz * out->axis[2][1]);
    out->origin[2] = -(tx * out->axis[0][2] + ty * out->axis[1][2] + tz * out->axis[2][2]);
    out->origin[3] = 1.0f;
}

// Exact Treyarch math from engine/gfx_d3d/r_model_skin.cpp:601
inline void MulSkelMat(const DObjSkelMat* m0, const DObjSkelMat* m1, DObjSkelMat* out) {
    for (int r = 0; r < 3; ++r) {
        out->axis[r][0] = m0->axis[r][0] * m1->axis[0][0] + m0->axis[r][1] * m1->axis[1][0] + m0->axis[r][2] * m1->axis[2][0];
        out->axis[r][1] = m0->axis[r][0] * m1->axis[0][1] + m0->axis[r][1] * m1->axis[1][1] + m0->axis[r][2] * m1->axis[2][1];
        out->axis[r][2] = m0->axis[r][0] * m1->axis[0][2] + m0->axis[r][1] * m1->axis[1][2] + m0->axis[r][2] * m1->axis[2][2];
        out->axis[r][3] = 0.0f;
    }
    out->origin[0] = m0->origin[0] * m1->axis[0][0] + m0->origin[1] * m1->axis[1][0] + m0->origin[2] * m1->axis[2][0] + m1->origin[0];
    out->origin[1] = m0->origin[0] * m1->axis[0][1] + m0->origin[1] * m1->axis[1][1] + m0->origin[2] * m1->axis[2][1] + m1->origin[1];
    out->origin[2] = m0->origin[0] * m1->axis[0][2] + m0->origin[1] * m1->axis[1][2] + m0->origin[2] * m1->axis[2][2] + m1->origin[2];
    out->origin[3] = 1.0f;
}

inline void TransformPos(const float in[3], const DObjSkelMat& m, float out[3]) {
    out[0] = in[0] * m.axis[0][0] + in[1] * m.axis[1][0] + in[2] * m.axis[2][0] + m.origin[0];
    out[1] = in[0] * m.axis[0][1] + in[1] * m.axis[1][1] + in[2] * m.axis[2][1] + m.origin[1];
    out[2] = in[0] * m.axis[0][2] + in[1] * m.axis[1][2] + in[2] * m.axis[2][2] + m.origin[2];
}

inline void TransformDir(const float in[3], const DObjSkelMat& m, float out[3]) {
    out[0] = in[0] * m.axis[0][0] + in[1] * m.axis[1][0] + in[2] * m.axis[2][0];
    out[1] = in[0] * m.axis[0][1] + in[1] * m.axis[1][1] + in[2] * m.axis[2][1];
    out[2] = in[0] * m.axis[0][2] + in[1] * m.axis[1][2] + in[2] * m.axis[2][2];
}

inline void EntityAnglesToAxis(const float angles[3], float axis[3][3]) {
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    const float sp = std::sin(angles[0] * kDegToRad), cp = std::cos(angles[0] * kDegToRad);
    const float sy = std::sin(angles[1] * kDegToRad), cy = std::cos(angles[1] * kDegToRad);
    const float sr = std::sin(angles[2] * kDegToRad), cr = std::cos(angles[2] * kDegToRad);
    axis[0][0] = cp * cy;
    axis[0][1] = cp * sy;
    axis[0][2] = -sp;
    axis[1][0] = sr * sp * cy - cr * sy;
    axis[1][1] = sr * sp * sy + cr * cy;
    axis[1][2] = sr * cp;
    axis[2][0] = cr * sp * cy + sr * sy;
    axis[2][1] = cr * sp * sy - sr * cy;
    axis[2][2] = cr * cp;
}

inline bool IsBoneHidden(const unsigned int hidePartBits[5], int boneIndex) {
    if (boneIndex < 0 || boneIndex >= 160) return false;
    return (hidePartBits[boneIndex >> 5] & (0x80000000u >> (boneIndex & 31))) != 0;
}

// =============================================================================
// Authentic Bullet Tracers, Muzzle Flashes & Impact FX driven by real server
// ET_EVENTS + EV_BULLET_HIT / EV_GRENADE_EXPLODE temp entities
// =============================================================================
struct BulletTracerFx {
    float start[3];
    float end[3];
    int   startTimeMs;
    int   durationMs;
    bool  isBlood;
};

struct ImpactParticleFx {
    float pos[3];
    float vel[3];
    float size;
    float color[3];
    uint32_t textureIndex;
    uint8_t atlasCols;
    uint8_t atlasRows;
    int   startTimeMs;
    int   durationMs;
    bool  gravity;
};

struct LoopedClientFx {
    int handle = 0;
    const FxEffectDef* fx = nullptr;
    uint32_t tex = 0;
    uint8_t cols = 1;
    uint8_t rows = 1;
    float pos[3]{};
    float dir[3]{ 0.0f, 0.0f, 1.0f };
    float size = 10.0f;
    float color[3]{ 1.2f, 1.15f, 1.05f };
    int repeatMs = 500;
    int durationMs = 600;
    int nextEmitMs = 0;
};

static std::vector<BulletTracerFx>   g_activeTracers;
static std::vector<ImpactParticleFx> g_activeParticles;
static std::vector<LoopedClientFx>   g_loopedClientFx;
static int g_nextClientFxHandle = 1;
static int g_lastSeenEventTime[1024]{};
static int g_lastEntUseCount[1024]{};
static int g_lastEntEventSeq[1024]{};
static int g_lastPlayerPredEventSeq = -1;
static int g_lastFxLevelTime = -1;

// Authentic BO1 FxEffectDef sprite texture + flipbook atlas resolution (ASSET_TYPE_FX -> FxElemDef::visuals + atlas)
struct FxSpriteInfo {
    uint32_t tex  = 0;
    uint8_t  cols = 1;
    uint8_t  rows = 1;
};
struct ResolvedFxSprites {
    bool         probed = false;
    FxSpriteInfo blood{};
    FxSpriteInfo spark{};
    FxSpriteInfo explode{};
};
static ResolvedFxSprites g_fxSprites;

static FxSpriteInfo ResolveFxEffectSprite(const FxEffectDef* fx) {
    FxSpriteInfo info{};
    if (!fx || !fx->elemDefs) return info;
    const int total = fx->elemDefCountOneShot + fx->elemDefCountLooping;
    for (int i = 0; i < total && i < 64; ++i) {
        const FxElemDef& el = fx->elemDefs[i];
        // Sprite / billboard / tail / cloud elem types (0..3) carry Material visuals
        if (el.elemType > 3u || el.visualCount == 0u) continue;
        const Material* mat = (el.visualCount == 1u)
                                  ? el.visuals.instance.material
                                  : (el.visuals.array ? el.visuals.array[0].material : nullptr);
        if (mat && mat->info.name && mat->info.name[0]) {
            const uint32_t tid = bo1::ResolveMaterialTextureIndex(mat);
            if (tid != 0u) {
                info.tex  = tid;
                info.cols = static_cast<uint8_t>(std::max(1u, std::min(16u, 1u << std::min<unsigned>(4u, el.atlas.colIndexBits))));
                info.rows = static_cast<uint8_t>(std::max(1u, std::min(16u, 1u << std::min<unsigned>(4u, el.atlas.rowIndexBits))));
                return info;
            }
        }
    }
    return info;
}

static void EnsureFxSpritesResolvedLocked() {
    if (g_fxSprites.probed) return;
    g_fxSprites.probed = true;
    g_fxSprites.blood = {};
    g_fxSprites.spark = {};
    g_fxSprites.explode = {};

    std::vector<XAssetHeader> fxs(512);
    const int nFx = DB_GetAllXAssetOfType(ASSET_TYPE_FX, fxs.data(), static_cast<int>(fxs.size()));
    for (int i = 0; i < nFx; ++i) {
        const FxEffectDef* fx = fxs[i].fx;
        if (!fx || !fx->name) continue;
        if (!g_fxSprites.blood.tex && (std::strstr(fx->name, "blood") || std::strstr(fx->name, "flesh"))) {
            g_fxSprites.blood = ResolveFxEffectSprite(fx);
        } else if (!g_fxSprites.spark.tex && (std::strstr(fx->name, "bullet") || std::strstr(fx->name, "spark") || std::strstr(fx->name, "impact"))) {
            g_fxSprites.spark = ResolveFxEffectSprite(fx);
        } else if (!g_fxSprites.explode.tex && (std::strstr(fx->name, "grenade") || std::strstr(fx->name, "explo"))) {
            g_fxSprites.explode = ResolveFxEffectSprite(fx);
        }
    }
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
        "[FX-ASSETS] Scanned %d real FxEffectDef assets -> blood=%u(%ux%u) spark=%u(%ux%u) explode=%u(%ux%u)",
        nFx,
        g_fxSprites.blood.tex, unsigned(g_fxSprites.blood.cols), unsigned(g_fxSprites.blood.rows),
        g_fxSprites.spark.tex, unsigned(g_fxSprites.spark.cols), unsigned(g_fxSprites.spark.rows),
        g_fxSprites.explode.tex, unsigned(g_fxSprites.explode.cols), unsigned(g_fxSprites.explode.rows));
}

inline void EmitBillboardQuad(std::vector<bo1::BspVertex>& verts,
                              std::vector<uint32_t>& bucket,
                              const float center[3],
                              const float right[3],
                              const float up[3],
                              float halfW, float halfH,
                              const float color[3],
                              float u0 = 0.0f, float v0 = 0.0f,
                              float u1 = 1.0f, float v1 = 1.0f) {
    const uint32_t base = static_cast<uint32_t>(verts.size());
    verts.resize(base + 4);
    const float sx[4] = { -1.0f,  1.0f,  1.0f, -1.0f };
    const float sy[4] = { -1.0f, -1.0f,  1.0f,  1.0f };
    const float su[4] = {    u0,    u1,    u1,    u0 };
    const float sv[4] = {    v1,    v1,    v0,    v0 };
    for (int k = 0; k < 4; ++k) {
        auto& v = verts[base + k];
        v.pos[0] = center[0] + right[0] * (sx[k] * halfW) + up[0] * (sy[k] * halfH);
        v.pos[1] = center[1] + right[1] * (sx[k] * halfW) + up[1] * (sy[k] * halfH);
        v.pos[2] = center[2] + right[2] * (sx[k] * halfW) + up[2] * (sy[k] * halfH);
        v.normal[0] = 0.0f; v.normal[1] = 0.0f; v.normal[2] = 1.0f;
        v.uv[0] = su[k]; v.uv[1] = sv[k];
        v.lmUv[0] = -2.0f; v.lmUv[1] = -2.0f; // Emissive FX billboard
        v.color[0] = color[0]; v.color[1] = color[1]; v.color[2] = color[2];
    }
    bucket.push_back(base + 0); bucket.push_back(base + 1); bucket.push_back(base + 2);
    bucket.push_back(base + 0); bucket.push_back(base + 2); bucket.push_back(base + 3);
}

inline void EmitBeamRibbon(std::vector<bo1::BspVertex>& verts,
                           std::vector<uint32_t>& bucket,
                           const float p0[3], const float p1[3],
                           const float camPos[3],
                           float halfWidth,
                           const float c0[3], const float c1[3]) {
    float dir[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
    float len = std::sqrt(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
    if (len < 1.0f) return;
    dir[0] /= len; dir[1] /= len; dir[2] /= len;

    float mid[3] = { 0.5f * (p0[0] + p1[0]), 0.5f * (p0[1] + p1[1]), 0.5f * (p0[2] + p1[2]) };
    float toCam[3] = { camPos[0] - mid[0], camPos[1] - mid[1], camPos[2] - mid[2] };
    // side = normalize(cross(dir, toCam))
    float side[3] = {
        dir[1] * toCam[2] - dir[2] * toCam[1],
        dir[2] * toCam[0] - dir[0] * toCam[2],
        dir[0] * toCam[1] - dir[1] * toCam[0]
    };
    float slen = std::sqrt(side[0]*side[0] + side[1]*side[1] + side[2]*side[2]);
    if (slen < 1e-4f) { side[0] = 0.0f; side[1] = 0.0f; side[2] = 1.0f; }
    else { side[0] /= slen; side[1] /= slen; side[2] /= slen; }

    const uint32_t base = static_cast<uint32_t>(verts.size());
    verts.resize(base + 4);
    auto setV = [&](uint32_t idx, const float p[3], float sgn, const float col[3]) {
        auto& v = verts[idx];
        v.pos[0] = p[0] + side[0] * (sgn * halfWidth);
        v.pos[1] = p[1] + side[1] * (sgn * halfWidth);
        v.pos[2] = p[2] + side[2] * (sgn * halfWidth);
        v.normal[0] = 0.0f; v.normal[1] = 0.0f; v.normal[2] = 1.0f;
        v.uv[0] = 0.5f; v.uv[1] = 0.5f;
        v.color[0] = col[0]; v.color[1] = col[1]; v.color[2] = col[2];
    };
    setV(base + 0, p0, -1.0f, c0);
    setV(base + 1, p0,  1.0f, c0);
    setV(base + 2, p1,  1.0f, c1);
    setV(base + 3, p1, -1.0f, c1);
    bucket.push_back(base + 0); bucket.push_back(base + 1); bucket.push_back(base + 2);
    bucket.push_back(base + 0); bucket.push_back(base + 2); bucket.push_back(base + 3);
}

// Persistent playfxontag effects belong to the spawning entity's lifetime.
enum class ChestFx : unsigned char { None, Marker, Open };
static ChestFx chestFx[1024]{};

static ChestFx ChestEffectForTag(unsigned parm) {
    if (!parm || parm >= 256) return ChestFx::None;
    const char* spec = SL_ConvertToString(SV_GetConfigstringConst(2276 + parm), SCRIPTINSTANCE_SERVER);
    if (!spec || std::strlen(spec) < 4 || std::strcmp(spec + 3, "tag_origin")) return ChestFx::None;
    const int id = (spec[0]-'0')*100 + (spec[1]-'0')*10 + spec[2]-'0';
    if (id <= 0 || id >= 196) return ChestFx::None;
    const char* name = SL_ConvertToString(SV_GetConfigstringConst(2080 + id), SCRIPTINSTANCE_SERVER);
    if (name && std::strstr(name, "fx_zombie_coast_marker")) return ChestFx::Marker;
    if (name && std::strstr(name, "fx_ray_sun_sm_short")) return ChestFx::Open;
    return ChestFx::None;
}

static void ResetLocalViewmodel();
static bool  g_vmHasFlashTag = false;
static float g_vmFlashWorldPos[3]{};

void UpdateAndEmitBulletFxLocked(const float cameraPos[3],
                                 std::vector<bo1::BspVertex>& verts,
                                 std::unordered_map<uint32_t, std::vector<uint32_t>>& buckets) {
    const int now = level.time;
    if (g_lastFxLevelTime < 0 || now < g_lastFxLevelTime) {
        std::fill_n(chestFx, 1024, ChestFx::None);
        g_activeTracers.clear();
        g_activeParticles.clear();
        g_loopedClientFx.clear();
        std::memset(g_lastSeenEventTime, 0, sizeof(g_lastSeenEventTime));
        std::memset(g_lastEntEventSeq, 0, sizeof(g_lastEntEventSeq));
        g_lastPlayerPredEventSeq = -1;
        g_fxSprites.probed = false;
        ResetLocalViewmodel();
    }
    g_lastFxLevelTime = now;
    EnsureFxSpritesResolvedLocked();

    // Update 3D AAudio listener with live player camera
    if (g_entities[0].r.inuse && g_entities[0].client) {
        const playerState_s& ps = g_entities[0].client->ps;
        bo1::audio::UpdateListener(cameraPos, ps.viewangles[1]);

        // Harvest authentic Player 0 predictable weapon events (fire, reload, melee, raise, empty)
        const int curSeq = ps.predictableEventSequence;
        if (g_lastPlayerPredEventSeq < 0 || g_lastPlayerPredEventSeq > curSeq) {
            g_lastPlayerPredEventSeq = curSeq;
        }
        if (curSeq - g_lastPlayerPredEventSeq > 4) {
            g_lastPlayerPredEventSeq = curSeq - 4;
        }
        const unsigned int wIdx = BG_GetViewmodelWeaponIndex(&ps);
        const WeaponDef* wd = wIdx ? BG_GetWeaponDef(wIdx) : nullptr;
        auto playFirst2D = [](std::initializer_list<const char*> cands, float vol) {
            for (const char* name : cands) {
                if (!name || !name[0]) continue;
                if (bo1::audio::FindSoundAliasByName(name)) {
                    bo1::audio::PlayAlias2D(name, vol);
                    return;
                }
            }
            for (const char* name : cands) {
                if (!name || !name[0]) continue;
                if (const char* matched = bo1::audio::FindFirstAliasWithPrefix(name)) {
                    bo1::audio::PlayAlias2D(matched, vol);
                    return;
                }
            }
        };

        const WeaponDef* primaryWd = ps.weapon ? BG_GetWeaponDef(ps.weapon) : wd;
        for (int seq = g_lastPlayerPredEventSeq; seq < curSeq; ++seq) {
            const int ev = ps.predictableEvents[seq & 3];
            const WeaponDef* sw = wd ? wd : primaryWd;
            if (!sw) continue;
            switch (ev) {
                case EV_FIRE_WEAPON:
                case EV_FIRE_WEAPON_LEFT:
                    bo1::audio::PlayLocalShot(sw->fireSoundPlayer && sw->fireSoundPlayer[0] ? sw->fireSoundPlayer : sw->fireSound, 0.95f);
                    break;
                case EV_FIRE_WEAPON_LASTSHOT:
                case EV_FIRE_WEAPON_LASTSHOT_LEFT:
                    bo1::audio::PlayLocalShot(sw->fireLastSoundPlayer && sw->fireLastSoundPlayer[0] ? sw->fireLastSoundPlayer : (sw->fireSoundPlayer && sw->fireSoundPlayer[0] ? sw->fireSoundPlayer : sw->fireSound), 0.95f);
                    break;
                case EV_NOAMMO:
                case EV_EMPTYCLIP:
                    bo1::audio::PlayAlias2D(sw->emptyFireSoundPlayer && sw->emptyFireSoundPlayer[0] ? sw->emptyFireSoundPlayer : sw->emptyFireSound, 0.85f);
                    break;
                case EV_RELOAD:
                    bo1::audio::PlayAlias2D(sw->reloadSoundPlayer && sw->reloadSoundPlayer[0] ? sw->reloadSoundPlayer : sw->reloadSound, 0.90f);
                    break;
                case EV_RELOAD_FROM_EMPTY:
                    bo1::audio::PlayAlias2D(sw->reloadEmptySoundPlayer && sw->reloadEmptySoundPlayer[0] ? sw->reloadEmptySoundPlayer : (sw->reloadSoundPlayer && sw->reloadSoundPlayer[0] ? sw->reloadSoundPlayer : sw->reloadSound), 0.90f);
                    break;
                case EV_MELEE_SWIPE:
                case EV_FIRE_MELEE:
                    bo1::audio::PlayAlias2D(sw->meleeSwipeSoundPlayer && sw->meleeSwipeSoundPlayer[0] ? sw->meleeSwipeSoundPlayer : sw->meleeSwipeSound, 0.95f);
                    break;
                case EV_MELEE_HIT:
                case EV_MELEE_BLOOD:
                    playFirst2D({ sw->meleeHitSound, "wpn_melee_hit", "melee_knife_hit_body", "wpn_melee_hit_body" }, 0.95f);
                    break;
                case EV_MELEE_MISS:
                    playFirst2D({ sw->meleeMissSound, "wpn_melee_hit_other", "wpn_melee_shovel_hit_other", "wpn_melee_hit" }, 0.90f);
                    break;
                case EV_RAISE_WEAPON:
                case EV_FIRST_RAISE_WEAPON:
                    bo1::audio::PlayAlias2D(sw->raiseSoundPlayer && sw->raiseSoundPlayer[0] ? sw->raiseSoundPlayer : sw->raiseSound, 0.80f);
                    break;
                case EV_PUTAWAY_WEAPON:
                    bo1::audio::PlayAlias2D(sw->putawaySoundPlayer && sw->putawaySoundPlayer[0] ? sw->putawaySoundPlayer : sw->putawaySound, 0.75f);
                    break;
                case EV_FOOTSTEP_SPRINT:
                case EV_FOOTSTEP_RUN:
                case EV_FOOTSTEP_WALK:
                case EV_FOOTSTEP_CROUCHRUN:
                case EV_FOOTSTEP_CROUCHWALK:
                case EV_FOOTSTEP_PRONE: {
                    // Authentic BO1 CG_DoFootstepEvent gate (cg_event.cpp:294) + stride cooldown
                    static int s_lastStepMs = 0;
                    const int minGapMs = (ev == EV_FOOTSTEP_SPRINT) ? 280
                                       : (ev == EV_FOOTSTEP_RUN)    ? 360 : 450;
                    if (((ps.bobCycle & 0x7Fu) <= 0x3Fu) && (now - s_lastStepMs >= minGapMs)) {
                        s_lastStepMs = now;
                        if (ev == EV_FOOTSTEP_SPRINT) {
                            playFirst2D({ "fly_step_sprint_plr_concrete", "step_sprint_plr_concrete", "fly_step_run_plr_concrete" }, 0.42f);
                        } else if (ev == EV_FOOTSTEP_RUN) {
                            playFirst2D({ "fly_step_run_plr_concrete", "step_run_plr_concrete", "fly_step_run" }, 0.38f);
                        } else {
                            playFirst2D({ "fly_step_walk_plr_concrete", "step_walk_plr_concrete", "fly_step_walk" }, 0.28f);
                        }
                    }
                    break;
                }
                case EV_JUMP:
                    playFirst2D({ "fly_jump_plr_concrete", "step_jump_plr_concrete", "fly_jump_plr", "step_run_plr" }, 0.45f);
                    break;
                default:
                    if (ev >= EV_LANDING_FIRST && ev <= EV_LANDING_LAST) {
                        playFirst2D({ "fly_land_plr_concrete", "step_land_plr_concrete", "fly_land_plr", "step_run_plr" }, 0.50f);
                    }
                    break;
            }
        }
        g_lastPlayerPredEventSeq = curSeq;
    }

    // G_ExplodeMissile uses G_AddEvent on ET_GENERAL. Bounce can also
    // arrive as a temp entity with the surface in s.surfType.
    auto projectileEvent = [now](const gentity_s& ent, int ev, unsigned surface) {
        const bool explosion = (ev >= EV_GRENADE_EXPLODE && ev <= EV_CUSTOM_EXPLODE_NOMARKS)
                            || ev == EV_FIRE_EXPLODE;
        if (!explosion && ev != EV_GRENADE_BOUNCE) return false;
        const unsigned index = ent.s.weapon;
        const WeaponDef* def = index && index < BG_GetNumWeapons() ? BG_GetWeaponDef(index) : nullptr;
        const float* pos = ent.r.currentOrigin;
        if (!explosion) {
            if (def && def->bounceSound && surface < 31 && def->bounceSound[surface])
                bo1::audio::PlayAlias3D(def->bounceSound[surface], pos, 1.0f);
            return true;
        }
        // CG_ImpactEffectForWeapon layers the surface impact with the projectile FX.
        const unsigned surf = ent.s.surfType;
        const int impact = def ? def->impactType : 0;
        const char* prefix = impact == 7 ? "wpn_grenade_explode" :
                             impact == 8 ? "wpn_rifle_grenade" :
                             (impact == 9 || impact == 10) ? "wpn_rocket_explode" : nullptr;
        const FxEffectDef* impactFx = nullptr;
        char alias[96]{};
        if (prefix && surf < 31) {
            std::snprintf(alias, sizeof(alias), "%s_%s", prefix, Com_SurfaceTypeToName(surf));
            bo1::audio::PlayAlias3D(alias, pos, 1.0f);
            char empty[] = "";
            const auto* impacts = DB_FindXAssetHeader(ASSET_TYPE_IMPACT_FX, empty, false, -1).impactFx;
            if (impacts && impacts->table)
                impactFx = impacts->table[impact <= 8 ? 12 : impact + 4].nonflesh[surf];
        }
        const char* sound = def ? def->projExplosionSound : nullptr;
        if (sound && std::strcmp(sound, alias) != 0)
            bo1::audio::PlayAlias3D(sound, pos, 1.0f);
        auto sprite = ResolveFxEffectSprite(def ? def->projExplosionEffect : nullptr);
        if (!sprite.tex) sprite = ResolveFxEffectSprite(impactFx);
        __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
            "[EXPLOSION] ev=%d weapon=%u impact=%d surface=%s found=%d projectile=%s found=%d sprite=%u",
            ev, index, impact, alias, !!(alias[0] && bo1::audio::FindSoundAliasByName(alias)),
            sound ? sound : "", !!(sound && bo1::audio::FindSoundAliasByName(sound)), sprite.tex);
        if (!sprite.tex) sprite = g_fxSprites.explode;
        for (int p = 0; p < 14 && g_activeParticles.size() < 256; ++p) {
            const float ang = static_cast<float>(p) * 0.4488f;
            const float elev = ((p % 3) - 0.5f) * 0.7f;
            const float spd = 110.0f + 35.0f * (p & 3);
            ImpactParticleFx pt{};
            pt.pos[0] = pos[0]; pt.pos[1] = pos[1]; pt.pos[2] = pos[2] + 6.0f;
            pt.vel[0] = std::cos(ang) * spd;
            pt.vel[1] = std::sin(ang) * spd;
            pt.vel[2] = (0.6f + elev) * spd;
            pt.size   = sprite.tex ? 15.0f : 8.5f;
            pt.textureIndex = sprite.tex;
            pt.atlasCols = sprite.cols;
            pt.atlasRows = sprite.rows;
            pt.color[0] = 2.8f; pt.color[1] = 1.4f; pt.color[2] = 0.25f;
            pt.startTimeMs = now;
            pt.durationMs  = 340;
            pt.gravity     = true;
            g_activeParticles.push_back(pt);
        }
        return true;
    };

    // 1. Harvest new authentic ET_EVENTS temp entities & per-entity sound events from server g_entities
    for (int i = 0; i < level.num_entities && i < 1024; ++i) {
        const gentity_s* ent = &g_entities[i];
        if (!ent->r.inuse) continue;

        if (g_lastEntUseCount[i] != ent->useCount) {
            chestFx[i] = ChestFx::None;
            g_lastEntUseCount[i] = ent->useCount;
            g_lastEntEventSeq[i] = 0;
            g_lastSeenEventTime[i] = 0;
        }
        // Per-entity queued sound events (G_AddEvent -> EV_SOUND_ALIAS on zombies, doors, boards, music)
        if (ent->s.eType < ET_EVENTS) {
            // The sequence is a 16-bit counter over four slots.
            const int curSeq = static_cast<uint16_t>(ent->s.eventSequence);
            const int pending = static_cast<uint16_t>(curSeq - g_lastEntEventSeq[i]);
            for (int seq = curSeq - std::min(pending, 4); seq < curSeq; ++seq) {
                const int ev = ent->s.events[seq & 3];
                const unsigned int parm = ent->s.eventParms[seq & 3];
                if (ev == EV_PLAY_FX_ON_TAG) {
                    const auto effect = ChestEffectForTag(parm);
                    if (effect != ChestFx::None) {
                        chestFx[i] = effect;
                        __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] tag ent=%d effect=%d", i, int(effect));
                    }
                    continue;
                }
                if (projectileEvent(*ent, ev, parm)) continue;
                if ((ev == EV_SOUND_ALIAS || ev == EV_SOUND_ALIAS_NOTIFY) && parm != 0) {
                    const bool isGlobal = (i == 0) ||
                        (ent->r.currentOrigin[0] == 0.0f && ent->r.currentOrigin[1] == 0.0f && ent->r.currentOrigin[2] == 0.0f);
                    if (isGlobal) bo1::audio::PlayAliasId2D(parm, 0.90f);
                    else          bo1::audio::PlayAliasId3D(parm, ent->r.currentOrigin, 0.95f);
                }
            }
            g_lastEntEventSeq[i] = curSeq;
            continue;
        }

        const int ev = ent->s.eType - ET_EVENTS;
        if (ent->eventTime <= 0 || g_lastSeenEventTime[i] == ent->eventTime) continue;

        if (projectileEvent(*ent, ev, ent->s.surfType)) {
            g_lastSeenEventTime[i] = ent->eventTime;
        } else if (ev == EV_SOUND_ALIAS || ev == EV_SOUND_ALIAS_NOTIFY) {
            g_lastSeenEventTime[i] = ent->eventTime;
            // Authentic BO1 G_PlaySoundAlias / G_PlaySoundAliasAtPoint (g_utils_mp.cpp:2333,2361)
            // stores the sound alias hash ID in tmp->s.loopSoundId!
            const unsigned int aliasId = ent->s.loopSoundId ? ent->s.loopSoundId : ent->s.eventParm;
            if (aliasId != 0) {
                const bool isGlobal = (ent->s.otherEntityNum == 0) ||
                    (ent->r.currentOrigin[0] == 0.0f && ent->r.currentOrigin[1] == 0.0f && ent->r.currentOrigin[2] == 0.0f);
                if (isGlobal) bo1::audio::PlayAliasId2D(aliasId, 0.95f);
                else          bo1::audio::PlayAliasId3D(aliasId, ent->r.currentOrigin, 0.95f);
            }
            continue;
        }

        if (ev == EV_MELEE_HIT || ev == EV_MELEE_BLOOD) {
            g_lastSeenEventTime[i] = ent->eventTime;
            const char* cands[] = { "wpn_melee_hit", "melee_knife_hit_body", "wpn_melee_hit_body", "melee_hit" };
            for (const char* c : cands) {
                if (bo1::audio::FindSoundAliasByName(c)) {
                    bo1::audio::PlayAlias3D(c, ent->r.currentOrigin, 0.95f);
                    break;
                }
            }
            continue;
        }

        if (ev == EV_MELEE_MISS) {
            g_lastSeenEventTime[i] = ent->eventTime;
            const char* cands[] = { "wpn_melee_hit_other", "wpn_melee_shovel_hit_other", "melee_knife_hit_other", "wpn_melee_hit" };
            for (const char* c : cands) {
                if (bo1::audio::FindSoundAliasByName(c)) {
                    bo1::audio::PlayAlias3D(c, ent->r.currentOrigin, 0.90f);
                    break;
                }
            }
            continue;
        }

        if (ev == EV_BULLET_HIT || ev == EV_BULLET_HIT_CLIENT_SMALL || ev == EV_BULLET_HIT_CLIENT_LARGE) {
            g_lastSeenEventTime[i] = ent->eventTime;
            const float* hitPos = ent->r.currentOrigin;
            float startPos[3] = {
                ent->s.lerp.u.turret.gunAngles[0],
                ent->s.lerp.u.turret.gunAngles[1],
                ent->s.lerp.u.turret.gunAngles[2]
            };
            // Authentic BO1 muzzle origin from real viewmodel DObj bone tag_flash (no hardcoded offset!)
            if (ent->s.otherEntityNum == 0 && g_entities[0].client) {
                float fwd[3], right[3], up[3];
                AngleVectors(g_entities[0].client->ps.viewangles, fwd, right, up);
                if (g_vmHasFlashTag) {
                    startPos[0] = g_vmFlashWorldPos[0];
                    startPos[1] = g_vmFlashWorldPos[1];
                    startPos[2] = g_vmFlashWorldPos[2];
                } else {
                    startPos[0] += fwd[0] * 18.0f + right[0] * 3.0f - up[0] * 3.0f;
                    startPos[1] += fwd[1] * 18.0f + right[1] * 3.0f - up[1] * 3.0f;
                    startPos[2] += fwd[2] * 18.0f + right[2] * 3.0f - up[2] * 3.0f;
                }

                // Authentic weapon muzzle flash sprite from WeaponDef::viewFlashEffect (FxEffectDef)
                const unsigned int mfWIdx = g_entities[0].client->ps.weapon;
                const WeaponDef* mfWd = mfWIdx ? BG_GetWeaponDef(mfWIdx) : nullptr;
                const FxSpriteInfo mfInfo = mfWd ? ResolveFxEffectSprite(mfWd->viewFlashEffect ? mfWd->viewFlashEffect : mfWd->worldFlashEffect) : FxSpriteInfo{};
                ImpactParticleFx mf{};
                mf.pos[0] = startPos[0]; mf.pos[1] = startPos[1]; mf.pos[2] = startPos[2];
                mf.vel[0] = fwd[0] * 18.0f; mf.vel[1] = fwd[1] * 18.0f; mf.vel[2] = fwd[2] * 18.0f;
                mf.size = mfInfo.tex ? 5.5f : 3.5f;
                mf.color[0] = 2.4f; mf.color[1] = 1.9f; mf.color[2] = 0.95f;
                mf.textureIndex = mfInfo.tex;
                mf.atlasCols = mfInfo.cols;
                mf.atlasRows = mfInfo.rows;
                mf.startTimeMs = now;
                mf.durationMs = 55;
                mf.gravity = false;
                if (g_activeParticles.size() < 256) g_activeParticles.push_back(mf);
            }

            const int hitEntNum = ent->s.groundEntityNum;
            const bool hitActor = (hitEntNum >= 0 && hitEntNum < 1024 &&
                                   g_entities[hitEntNum].r.inuse &&
                                   g_entities[hitEntNum].actor != nullptr);
            const bool isBlood = hitActor || (ent->s.surfType == 7);

            // Bullet impact audio (flesh vs world)
            if (isBlood) {
                const char* fleshCands[] = { "prj_bullet_impact_flesh", "bul_impact_flesh", "bullet_small_flesh" };
                for (const char* c : fleshCands) {
                    if (bo1::audio::FindSoundAliasByName(c)) {
                        bo1::audio::PlayAlias3D(c, hitPos, 0.85f);
                        break;
                    }
                }
            } else {
                const char* worldCands[] = { "prj_bullet_impact_concrete", "bul_impact_concrete", "bullet_small_concrete" };
                for (const char* c : worldCands) {
                    if (bo1::audio::FindSoundAliasByName(c)) {
                        bo1::audio::PlayAlias3D(c, hitPos, 0.70f);
                        break;
                    }
                }
            }

            if (g_activeTracers.size() < 48) {
                BulletTracerFx tr{};
                tr.start[0] = startPos[0]; tr.start[1] = startPos[1]; tr.start[2] = startPos[2];
                tr.end[0]   = hitPos[0];   tr.end[1]   = hitPos[1];   tr.end[2]   = hitPos[2];
                tr.startTimeMs = now;
                tr.durationMs  = 95;
                tr.isBlood     = isBlood;
                g_activeTracers.push_back(tr);
            }

            float normal[3] = { 0.0f, 0.0f, 1.0f };
            ByteToDir(ent->s.eventParm, normal);
            // Spawn radial impact sparks or zombie blood droplets
            const int count = isBlood ? 8 : 6;
            for (int p = 0; p < count && g_activeParticles.size() < 256; ++p) {
                const float ang = static_cast<float>(p) * (6.2831853f / static_cast<float>(count))
                                + static_cast<float>((now + i * 37) & 255) * 0.025f;
                const float ca = std::cos(ang), sa = std::sin(ang);
                const float spd = isBlood ? (42.0f + 18.0f * (p & 3)) : (70.0f + 24.0f * (p & 3));
                ImpactParticleFx pt{};
                pt.pos[0] = hitPos[0] + normal[0] * 1.5f;
                pt.pos[1] = hitPos[1] + normal[1] * 1.5f;
                pt.pos[2] = hitPos[2] + normal[2] * 1.5f;
                pt.vel[0] = normal[0] * spd + ca * (spd * 0.55f);
                pt.vel[1] = normal[1] * spd + sa * (spd * 0.55f);
                pt.vel[2] = normal[2] * spd + (isBlood ? 24.0f : 35.0f) + sa * 15.0f;
                const FxSpriteInfo& spInfo = isBlood ? g_fxSprites.blood : g_fxSprites.spark;
                pt.size   = isBlood ? (spInfo.tex ? 3.8f : 2.1f) : (spInfo.tex ? 2.6f : 1.5f);
                pt.textureIndex = spInfo.tex;
                pt.atlasCols = spInfo.cols;
                pt.atlasRows = spInfo.rows;
                if (isBlood) {
                    pt.color[0] = 1.45f; pt.color[1] = 0.08f; pt.color[2] = 0.06f;
                } else {
                    pt.color[0] = 2.5f;  pt.color[1] = 1.85f; pt.color[2] = 0.65f;
                }
                pt.startTimeMs = now;
                pt.durationMs  = isBlood ? 280 : 210;
                pt.gravity     = true;
                g_activeParticles.push_back(pt);
            }
        }
    }

    // 2. Render active bullet tracers
    for (size_t k = 0; k < g_activeTracers.size(); ) {
        const auto& tr = g_activeTracers[k];
        const int age = now - tr.startTimeMs;
        if (age < 0 || age >= tr.durationMs) {
            g_activeTracers[k] = g_activeTracers.back();
            g_activeTracers.pop_back();
            continue;
        }
        const float fade = 1.0f - static_cast<float>(age) / static_cast<float>(tr.durationMs);
        const float cHead[3] = { 2.6f * fade, 2.2f * fade, 1.1f * fade };
        const float cTail[3] = { 1.8f * fade, 0.9f * fade, 0.2f * fade };
        EmitBeamRibbon(verts, buckets[0], tr.start, tr.end, cameraPos, 0.65f * fade + 0.15f, cTail, cHead);
        ++k;
    }

    // 2b. Emit particles from active CSC looped FX (playloopedfx: perk lights, teleporter, fire/smoke)
    for (auto& lfx : g_loopedClientFx) {
        if (now >= lfx.nextEmitMs && g_activeParticles.size() < 384) {
            lfx.nextEmitMs = now + std::max(100, lfx.repeatMs);
            ImpactParticleFx pt{};
            pt.pos[0] = lfx.pos[0];
            pt.pos[1] = lfx.pos[1];
            pt.pos[2] = lfx.pos[2];
            pt.vel[0] = lfx.dir[0] * 12.0f;
            pt.vel[1] = lfx.dir[1] * 12.0f;
            pt.vel[2] = lfx.dir[2] * 12.0f + 8.0f;
            pt.size = lfx.size;
            pt.textureIndex = lfx.tex;
            pt.atlasCols = lfx.cols;
            pt.atlasRows = lfx.rows;
            pt.color[0] = lfx.color[0];
            pt.color[1] = lfx.color[1];
            pt.color[2] = lfx.color[2];
            pt.startTimeMs = now;
            pt.durationMs  = lfx.durationMs;
            pt.gravity     = false;
            g_activeParticles.push_back(pt);
        }
    }

    // 3. Render active sparks / blood / muzzle flash / explosion particles with authentic BO1 FxEffectDef sprites
    float camRight[3] = { 1.0f, 0.0f, 0.0f }, camUp[3] = { 0.0f, 0.0f, 1.0f };
    if (g_entities[0].client) {
        float fwd[3];
        AngleVectors(g_entities[0].client->ps.viewangles, fwd, camRight, camUp);
    }
    for (size_t k = 0; k < g_activeParticles.size(); ) {
        const auto& pt = g_activeParticles[k];
        const int age = now - pt.startTimeMs;
        if (age < 0 || age >= pt.durationMs) {
            g_activeParticles[k] = g_activeParticles.back();
            g_activeParticles.pop_back();
            continue;
        }
        const float t = static_cast<float>(age) * 0.001f;
        const float fade = 1.0f - static_cast<float>(age) / static_cast<float>(pt.durationMs);
        const float g = pt.gravity ? -380.0f : 0.0f;
        const float curPos[3] = {
            pt.pos[0] + pt.vel[0] * t,
            pt.pos[1] + pt.vel[1] * t,
            pt.pos[2] + pt.vel[2] * t + 0.5f * g * t * t
        };
        const float col[3] = { pt.color[0] * fade, pt.color[1] * fade, pt.color[2] * fade };
        const float sz = pt.size * (0.4f + 0.6f * fade);
        const uint32_t cols = std::max<uint32_t>(1u, pt.atlasCols);
        const uint32_t rows = std::max<uint32_t>(1u, pt.atlasRows);
        const uint32_t totalFrames = cols * rows;
        const uint32_t frameIdx = std::min(totalFrames - 1u,
            static_cast<uint32_t>((static_cast<float>(age) / static_cast<float>(std::max(1, pt.durationMs))) * static_cast<float>(totalFrames)));
        const uint32_t fc = frameIdx % cols;
        const uint32_t fr = frameIdx / cols;
        const float u0 = static_cast<float>(fc) / static_cast<float>(cols);
        const float v0 = static_cast<float>(fr) / static_cast<float>(rows);
        const float u1 = static_cast<float>(fc + 1u) / static_cast<float>(cols);
        const float v1 = static_cast<float>(fr + 1u) / static_cast<float>(rows);
        EmitBillboardQuad(verts, buckets[pt.textureIndex], curPos, camRight, camUp, sz, sz, col, u0, v0, u1, v1);
        ++k;
    }
}

// =============================================================================
// Authentic 1st-Person Viewmodel (Character Hands + Equipped Gun + XAnimTree)
// Mirrors engine/cgame/cg_weapons.cpp ChangeViewmodelDobj + StartWeaponAnim
// =============================================================================
struct LocalViewmodelState {
    bool         hasDObj = false;
    DObj         dobj{};
    XAnim_s*     anims = nullptr;
    XAnimTree_s* tree  = nullptr;
    DObjAnimMat  skelMats[160]{};
    unsigned int weaponIdx = 0;
    const XModel* handModel = nullptr;
    const XModel* gunModel  = nullptr;
    const WeaponVariantDef* leftVariant = nullptr;
    const WeaponVariantDef* hideVariant = nullptr;
    unsigned int hidden[3][5]{};
    int prevLeftAnim = -1;
    unsigned activeLeft = 0;
    int          prevWeapAnim = -1;
    unsigned int activeAnimIdx = 1;
    float        prevAnimTime = -0.001f;
    bool         hasAdsUpAnim = false;
    bool         hasAdsDownAnim = false;
    bool         hasFlashTag = false;
    float        flashWorldPos[3]{};
};

static LocalViewmodelState g_vmState;
static bool g_vmHidden = false;
static bool g_showScoreboard = false;

// Authentic BO1 Zombies rolling score state (engine/cgame/cg_sp_hud.cpp:71, 81-97)
static int s_scoreBarShown[32]{};
static bool s_scoreBarRectResolved = false;
static bool s_scoreBarRectFound = false;
static rectDef_s s_scoreBarRect{};

static int CG_ScoreBarColumnValue_Port(int clientNum, int score) {
    if (clientNum < 0 || clientNum >= 32) return score;
    int delta = score - s_scoreBarShown[clientNum];
    if (delta) {
        double step = static_cast<double>(delta) * 0.2 + 1.0;
        if (static_cast<unsigned int>(delta - 1) < 0xFu)
            step = 1.0;
        else if (static_cast<unsigned int>(delta + 15) < 0xFu)
            step = -1.0;
        s_scoreBarShown[clientNum] += static_cast<int>(step);
        if ((score < s_scoreBarShown[clientNum] && delta > 0) ||
            (s_scoreBarShown[clientNum] < score && delta < 0)) {
            s_scoreBarShown[clientNum] = score;
        }
        score = s_scoreBarShown[clientNum];
    }
    return score;
}

static bool ResolveOwnerDraw288RectLocked(rectDef_s& outRect) {
    if (s_scoreBarRectResolved) {
        outRect = s_scoreBarRect;
        return s_scoreBarRectFound;
    }
    s_scoreBarRectResolved = true;
    s_scoreBarRectFound = false;

    // Fallback to BO1 hud_zombies.menu competitive_scores rect only if ASSET_TYPE_MENU has no ownerDraw 288
    s_scoreBarRect.x = -110.0f;
    s_scoreBarRect.y = -78.0f;
    s_scoreBarRect.w = 100.0f;
    s_scoreBarRect.h = 20.0f;
    s_scoreBarRect.horzAlign = 3; // HORZ_RIGHT
    s_scoreBarRect.vertAlign = 3; // VERT_BOTTOM

    std::vector<XAssetHeader> menus(2048);
    const int nMenus = DB_GetAllXAssetOfType(ASSET_TYPE_MENU, menus.data(), static_cast<int>(menus.size()));
    auto checkMenu = [&](const menuDef_t* menu, bool allowSplitscreen) -> bool {
        if (!menu || !menu->items || menu->itemCount <= 0 || menu->itemCount > 256) return false;
        if (!allowSplitscreen && menu->window.name && std::strstr(menu->window.name, "splitscreen") != nullptr) {
            return false;
        }
        for (int k = 0; k < menu->itemCount; ++k) {
            const itemDef_s* item = menu->items[k];
            if (!item) continue;
            if (item->window.ownerDraw == 288) {
                // In BO1 menuDef_t, item->window.rect already stores the item's screen-space rect (do not add menu->window.rect twice)
                s_scoreBarRect = item->window.rect;
                s_scoreBarRectFound = true;
                __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
                    "[SCOREBAR MENU] Found authentic ownerDraw=288 in menu '%s': rect=(%.1f,%.1f,%.1f,%.1f) align=(%u,%u)",
                    menu->window.name ? menu->window.name : "?",
                    s_scoreBarRect.x, s_scoreBarRect.y, s_scoreBarRect.w, s_scoreBarRect.h,
                    unsigned(s_scoreBarRect.horzAlign), unsigned(s_scoreBarRect.vertAlign));
                return true;
            }
        }
        return false;
    };
    for (int pass = 0; pass < 2; ++pass) {
        const bool allowSplit = (pass == 1);
        for (int m = 0; m < nMenus; ++m) {
            if (checkMenu(menus[m].menu, allowSplit)) {
                outRect = s_scoreBarRect;
                return true;
            }
        }
        std::vector<XAssetHeader> menuLists(256);
        const int nLists = DB_GetAllXAssetOfType(ASSET_TYPE_MENULIST, menuLists.data(), static_cast<int>(menuLists.size()));
        for (int l = 0; l < nLists; ++l) {
            const MenuList* ml = menuLists[l].menuList;
            if (!ml || !ml->menus || ml->menuCount <= 0 || ml->menuCount > 512) continue;
            for (int m = 0; m < ml->menuCount; ++m) {
                if (checkMenu(ml->menus[m], allowSplit)) {
                    outRect = s_scoreBarRect;
                    return true;
                }
            }
        }
    }
    __android_log_print(ANDROID_LOG_WARN, "BO1-ENG",
        "[SCOREBAR MENU] ownerDraw=288 not found in %d menus; using default BO1 hud_zombies rect (%.1f,%.1f,%.1f,%.1f)",
        nMenus, s_scoreBarRect.x, s_scoreBarRect.y, s_scoreBarRect.w, s_scoreBarRect.h);
    outRect = s_scoreBarRect;
    return false;
}

static void* __cdecl VmHeapAlloc(unsigned int size) {
    return std::calloc(1, size ? size : 16u);
}
static void __cdecl VmHeapFree(void* ptr, int /*size*/, scriptInstance_t /*inst*/) {
    std::free(ptr);
}

static int MapPsWeapAnimToXAnimIndex(const playerState_s& ps,
                                     unsigned int weaponIdx,
                                     const WeaponVariantDef* wv) {
    auto hasAnim = [&](int idx) -> bool {
        return wv && wv->szXAnims && idx >= 1 && idx < 66 &&
               wv->szXAnims[idx] && wv->szXAnims[idx][0] != '\0';
    };
    const int idleAnim = (BG_GetAmmoInClip(&ps, weaponIdx) > 0) ? 1 : (hasAnim(2) ? 2 : 1);

    // Exact switch mapping from engine/cgame/cg_weapons.cpp:3028-3265
    switch (ps.weapAnim & 0x3FF) {
        case 0:  return idleAnim; // IDLE / EMPTY_IDLE (PlayIdleAnim)
        case 1:  return idleAnim; // IDLE / EMPTY_IDLE
        case 2:  return 3;  // FIRE
        case 3:  return 58; // FIRE_LEFT
        case 4:  return hasAnim(5) ? 5 : 3; // LASTSHOT
        case 5:  return 59; // LASTSHOT_LEFT
        case 6:  return 6;  // RECHAMBER
        case 7:  return 42; // MELEE
        case 8:  return 43; // MELEE_CHARGE
        case 9:  return 44; // MELEE_END
        case 10: return 7;  // RAISE
        case 11: return 8;  // FIRST_RAISE
        case 12: return 18; // DROP
        case 13: return 16; // RELOAD
        case 14: return hasAnim(17) ? 17 : 16; // RELOAD_EMPTY
        case 15: return 9;  // RELOAD_START
        case 16: return 11; // RELOAD_END
        case 17: return 12; // ALT_RAISE
        case 18: return 13; // ALT_DROP
        case 19: return 14; // QUICK_RAISE
        case 20: return 15; // QUICK_DROP
        case 21: return hasAnim(20) ? 20 : 7;  // EMPTY_RAISE
        case 22: return hasAnim(19) ? 19 : 18; // EMPTY_DROP
        case 23: return 22; // DTP / QUICK_EMPTY_RAISE
        case 24: return 21; // QUICK_EMPTY_DROP
        case 25: return 24;
        case 26: return 23; // ADS_FIRE
        case 27: return hasAnim(25) ? 25 : idleAnim; // SPRINT_IN
        case 28: return hasAnim(26) ? 26 : idleAnim; // SPRINT_LOOP
        case 29: return hasAnim(27) ? 27 : idleAnim; // SPRINT_OUT
        case 30: return hasAnim(28) ? 28 : (hasAnim(25) ? 25 : idleAnim); // EMPTY_SPRINT_IN
        case 31: return hasAnim(29) ? 29 : (hasAnim(26) ? 26 : idleAnim); // EMPTY_SPRINT_LOOP
        case 32: return hasAnim(30) ? 30 : (hasAnim(27) ? 27 : idleAnim); // EMPTY_SPRINT_OUT
        case 36: return 34;
        case 37: return 35;
        case 38: return 36;
        case 39: return 4;
        case 40: return 39; // PULLBACK
        case 41: return 40; // THROW
        case 42: return 41;
        case 43: return 37;
        case 44: return 38;
        case 45: return hasAnim(45) ? 45 : idleAnim;
        default: return idleAnim;
    }
}

static void ResetLocalViewmodel() {
    if (g_vmState.hasDObj) {
        DObjFree(&g_vmState.dobj);
        g_vmState.hasDObj = false;
    }
    if (g_vmState.tree) {
        XAnimFreeTree(g_vmState.tree, VmHeapFree, SCRIPTINSTANCE_SERVER);
        g_vmState.tree = nullptr;
    }
    if (g_vmState.anims) {
        XAnimFreeList(g_vmState.anims);
    }
    g_vmState.weaponIdx = 0;
    g_vmState.handModel = nullptr;
    g_vmState.gunModel  = nullptr;
    g_vmState.prevWeapAnim = -1;
    g_vmState.activeAnimIdx = 1;
    g_vmState.prevAnimTime = -0.001f;
    g_vmState.hasAdsUpAnim = false;
    g_vmState.hasAdsDownAnim = false;
    g_vmState.hasFlashTag = false;
    g_vmHasFlashTag = false;
}

static void AppendSkinnedViewmodelLocked(const float cameraPos[3],
                                         float dtSec,
                                         SkinnedFrameData& out,
                                         std::unordered_map<uint64_t, std::vector<uint32_t>>& vmBuckets) {
    if (g_vmHidden) return;
    if (!g_entities[0].r.inuse || !g_entities[0].client) return;
    const playerState_s& ps = g_entities[0].client->ps;
    // Authentic BO1 BG_GetViewmodelWeaponIndex: automatically switches to knife_zm on melee, offhand on grenade, perk bottle on drink!
    const unsigned int weaponIdx = BG_GetViewmodelWeaponIndex(&ps);
    if (weaponIdx == 0) return;

    const WeaponVariantDef* wv = BG_GetWeaponVariantDef(weaponIdx);
    const WeaponDef* wd = BG_GetWeaponDef(weaponIdx);
    if (!wv || !wd) return;

    const unsigned modelIndex = BG_GetPlayerWeaponModel(&ps, weaponIdx);
    const XModel* gun = wd->gunXModel ? wd->gunXModel[0] : nullptr;
    if (wd->gunXModel && modelIndex < 16 && wd->gunXModel[modelIndex])
        gun = wd->gunXModel[modelIndex];
    const auto* gunModel = gun ? static_cast<const XModel*>(bo1::ResolveRealXModel(gun)) : nullptr;
    const unsigned leftIndex = wd->dualWieldWeaponIndex;
    const auto* left = wd->bDualWield && leftIndex && leftIndex < BG_GetNumWeapons()
        ? BG_GetWeaponVariantDef(leftIndex) : nullptr;
    const WeaponVariantDef* hideVariant = wv;
    const unsigned altIndex = ps.lastWeaponAltModeSwitch;
    if (wd->inventoryType == WEAPINVENTORY_ALTMODE && !wd->bUseOnlyAltWeaoponHideTagsInAltMode &&
        altIndex && altIndex < BG_GetNumWeapons())
        hideVariant = BG_GetWeaponVariantDef(altIndex);

    // Resolve player character's authentic viewhands XModel from ps.viewmodelIndex (or fallback to wd->handXModel)
    const XModel* handModel = nullptr;
    if (ps.viewmodelIndex > 0 && ps.viewmodelIndex < 512) {
        const unsigned int nameConst = G_ModelName(static_cast<unsigned int>(ps.viewmodelIndex));
        const char* handName = nameConst ? SL_ConvertToString(nameConst, SCRIPTINSTANCE_SERVER) : nullptr;
        if (handName && handName[0]) {
            XAssetHeader h = DB_FindXAssetHeader(ASSET_TYPE_XMODEL, const_cast<char*>(handName), true, -1);
            if (h.model) handModel = static_cast<const XModel*>(bo1::ResolveRealXModel(h.model));
        }
    }
    if (!handModel && wd->handXModel) {
        handModel = static_cast<const XModel*>(bo1::ResolveRealXModel(wd->handXModel));
    }
    if (!handModel && !gunModel) return;

    // Rebuild viewmodel DObj + XAnimTree when weapon or character hands change
    if (!g_vmState.hasDObj || g_vmState.weaponIdx != weaponIdx ||
        g_vmState.leftVariant != left || g_vmState.hideVariant != hideVariant ||
        g_vmState.handModel != handModel || g_vmState.gunModel != gunModel) {
        ResetLocalViewmodel();

        if (!g_vmState.anims) {
            g_vmState.anims = XAnimCreateAnims("VIEWMODEL", 66, VmHeapAlloc);
        }
        XAnim_s* anims = g_vmState.anims;
        if (anims) {
            XAnimBlend(anims, 0, "root", 1u, 65u, 0);
            // CG_CreateWeaponViewModelXAnim uses the secondary variant for slots 58..63.
            for (unsigned int ai = 1; ai < 66u; ++ai) {
                const auto* variant = left && ai >= 58 && ai <= 63 ? left : wv;
                auto names = variant->szXAnims;
                const char* aname = names && names[ai] && names[ai][0] ? names[ai] :
                                    (names ? names[1] : nullptr);
                if (aname && aname[0]) {
                    BG_CreateXAnim(anims, ai, aname);
                }
            }
            g_vmState.tree = XAnimCreateTree(anims, VmHeapAlloc);
        }

        DObjModel_s dobjModels[3]{};
        unsigned int modelCnt = 0;
        if (handModel) {
            dobjModels[modelCnt].model = const_cast<XModel*>(handModel);
            dobjModels[modelCnt].boneName = 0;
            dobjModels[modelCnt].ignoreCollision = false;
            ++modelCnt;
        }
        if (gunModel) {
            dobjModels[modelCnt].model = const_cast<XModel*>(gunModel);
            dobjModels[modelCnt].boneName = handModel
                ? ((wd->weapType == WEAPTYPE_MELEE) ? scr_const.tag_knife_attach : scr_const.tag_weapon)
                : 0;
            dobjModels[modelCnt].ignoreCollision = false;
            ++modelCnt;
        }
        // Authentic BO1 ChangeViewmodelDobj dual-wield attachment (cg_weapons.cpp:902-910)
        if (left && handModel && gunModel) {
            const WeaponDef* wdDW = left->weapDef;
            const XModel* dwModel = (wdDW && wdDW->gunXModel && wdDW->gunXModel[0])
                                        ? static_cast<const XModel*>(bo1::ResolveRealXModel(wdDW->gunXModel[0]))
                                        : nullptr;
            if (dwModel && modelCnt < 3u) {
                dobjModels[modelCnt].model = const_cast<XModel*>(dwModel);
                dobjModels[modelCnt].boneName = scr_const.tag_weapon1;
                dobjModels[modelCnt].ignoreCollision = false;
                ++modelCnt;
            }
        }

        DObjCreate(dobjModels, modelCnt, g_vmState.tree,
                   reinterpret_cast<unsigned char*>(&g_vmState.dobj), 0);
        // CG_SetWeaponHidePartBits uses global DObj indices. XSurface masks
        // are model-local, so translate once when rebuilding the object.
        unsigned hideBits[5]{};
        auto hideTags = [&](const WeaponVariantDef* variant, int model) {
            if (!variant || !variant->hideTags) return;
            for (int i = 0; i < 32 && variant->hideTags[i]; ++i) {
                unsigned char bone = 0xfe;
                if (DObjGetBoneIndex(&g_vmState.dobj, variant->hideTags[i], &bone, model) && bone < 160)
                    hideBits[bone >> 5] |= 0x80000000u >> (bone & 31);
            }
        };
        hideTags(hideVariant, -1);
        if (modelCnt == 3) hideTags(left, 2);
        DObjSetHidePartBits(&g_vmState.dobj, hideBits);
        std::memset(g_vmState.hidden, 0, sizeof(g_vmState.hidden));
        unsigned hiddenBones = 0;
        int base = 0;
        for (unsigned m = 0; m < modelCnt; ++m) {
            const int bones = dobjModels[m].model->numBones;
            for (int b = 0; b < bones && b < 160; ++b)
                if (IsBoneHidden(hideBits, base + b)) {
                    ++hiddenBones;
                    g_vmState.hidden[m][b >> 5] |= 0x80000000u >> (b & 31);
                }
            base += bones;
        }
        g_vmState.leftVariant = left;
        g_vmState.hideVariant = hideVariant;
        g_vmState.prevLeftAnim = -1;
        g_vmState.activeLeft = 0;
        g_vmState.hasDObj       = true;
        g_vmState.weaponIdx     = weaponIdx;
        g_vmState.handModel     = handModel;
        g_vmState.gunModel      = gunModel;
        g_vmState.prevWeapAnim  = -1;
        g_vmState.activeAnimIdx = 1;
        auto hasAdsClip = [&](unsigned slot) {
            return anims && g_vmState.tree && wv->szXAnims && wv->szXAnims[slot] &&
                   wv->szXAnims[slot][0] && anims->entries[slot].parts && !XAnimIsLooped(anims, slot);
        };
        g_vmState.hasAdsUpAnim = hasAdsClip(64);
        g_vmState.hasAdsDownAnim = hasAdsClip(65);
        // ChangeViewmodelDobj seeds the lowered pose before the first frame.
        if (g_vmState.hasAdsDownAnim) {
            XAnimSetGoalWeight(&g_vmState.dobj, 65, 1, 0, 0, 0, 1, 0, -1);
            XAnimSetTime(g_vmState.tree, 65, 1.0f, 0xffffu);
        }
        __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
            "[VM] Rebuild DObj weap=%u ('%s') invType=%d gun='%s' hand='%s' weapAnim=0x%x model=%u hiddenBones=%u dual=%d left='%s' adsUp=%d adsDown=%d",
            weaponIdx,
            (wv->szInternalName ? wv->szInternalName : "?"),
            static_cast<int>(wd->inventoryType),
            (gunModel && gunModel->name) ? gunModel->name : "none",
            (handModel && handModel->name) ? handModel->name : "none",
            ps.weapAnim, modelIndex, hiddenBones, int(wd->bDualWield),
            modelCnt == 3 && dobjModels[2].model->name ? dobjModels[2].model->name : "none",
            int(g_vmState.hasAdsUpAnim), int(g_vmState.hasAdsDownAnim));
    }

    if (!g_vmState.hasDObj || !g_vmState.tree) return;

    auto startVmAnim = [&](unsigned int animIdx, float blendTime, int restart) {
        if (animIdx < 1u || animIdx >= 64u) animIdx = 1u;
        // Keep the independent left-hand track and ADS overlay intact.
        for (unsigned int a = 1u; a < (left ? 58u : 64u); ++a) {
            if (a != animIdx) {
                XAnimSetGoalWeight(&g_vmState.dobj, a, 0.0f, blendTime, 1.0f, 0u, 0u, 0, 0);
            }
        }
        XAnimSetCompleteGoalWeight(&g_vmState.dobj, animIdx, 1.0f, blendTime, 1.0f, 0u, 0u, restart, 0);
        g_vmState.activeAnimIdx = animIdx;
        if (restart) g_vmState.prevAnimTime = -0.001f;
    };

    auto isLoopingVmAnim = [](unsigned int idx) -> bool {
        return idx == 1u || idx == 2u || idx == 26u || idx == 29u; // IDLE, EMPTY_IDLE, SPRINT_LOOP, EMPTY_SPRINT_LOOP
    };
    const unsigned int desiredIdleAnim =
        (BG_GetAmmoInClip(&ps, weaponIdx) > 0)
            ? 1u
            : ((wv->szXAnims && wv->szXAnims[2] && wv->szXAnims[2][0]) ? 2u : 1u);

    // Trigger authentic BO1 weapon XAnim whenever ps.weapAnim changes (including toggle bit 0x400)
    if (ps.weapAnim != g_vmState.prevWeapAnim) {
        const int baseCode = ps.weapAnim & 0x3FF;
        int mapped = MapPsWeapAnimToXAnimIndex(ps, weaponIdx, wv);
        if (left && mapped >= 58 && mapped <= 63) mapped = desiredIdleAnim;
        const bool isIdleReq = (baseCode == 0 || baseCode == 1);
        const bool curFinished = XAnimHasFinished(g_vmState.tree, g_vmState.activeAnimIdx);
        if (!isIdleReq) {
            startVmAnim(static_cast<unsigned int>(mapped), 0.04f, 1);
            g_vmState.prevWeapAnim = ps.weapAnim;
        } else if (curFinished || isLoopingVmAnim(g_vmState.activeAnimIdx)) {
            startVmAnim(static_cast<unsigned int>(mapped), 0.12f, 0);
            g_vmState.prevWeapAnim = ps.weapAnim;
        }
    } else if (!isLoopingVmAnim(g_vmState.activeAnimIdx) &&
               XAnimHasFinished(g_vmState.tree, g_vmState.activeAnimIdx)) {
        // One-shot action anim (fire, lastshot, reload, melee, raise, sprint_out) completed -> return to idle/empty_idle
        startVmAnim(desiredIdleAnim, 0.12f, 0);
    } else if ((g_vmState.activeAnimIdx == 1u || g_vmState.activeAnimIdx == 2u) &&
               g_vmState.activeAnimIdx != desiredIdleAnim) {
        // Keep idle in sync with empty/non-empty clip state (e.g. pistol slide locked back when empty)
        startVmAnim(desiredIdleAnim, 0.08f, 0);
    }

    if (left && DObjGetNumModels(&g_vmState.dobj) == 3) {
        // WeaponRunXModelAnims / CheckForValidAnimIDDW. Raise, sprint and
        // other full poses drive both arms and must release the left track.
        const unsigned right = g_vmState.activeAnimIdx;
        const bool independent = right == 1 || right == 2 || right == 3 ||
                                 right == 5 || right == 9 || right == 11;
        const unsigned previous = g_vmState.activeLeft;
        unsigned next = 0;
        const bool changed = ps.weapAnimLeft != g_vmState.prevLeftAnim;
        if (independent) {
            next = 60;
            const bool playing = previous && previous != 60 && !XAnimHasFinished(g_vmState.tree, previous);
            if (!changed) {
                if (playing) next = previous;
            } else {
                switch (ps.weapAnimLeft & 0x3ff) {
                    case 0: if (playing) next = previous; break;
                    case 2: next = 58; break;
                    case 4: next = 59; break;
                    case 15: next = 63; break;
                    case 16: next = 62; break;
                }
            }
        }
        const bool restart = changed && next && next != 60 && (ps.weapAnimLeft & 0x3ff);
        if (previous != next || restart) {
            if (previous && previous != next)
                XAnimSetGoalWeight(&g_vmState.dobj, previous, 0, 0, 1, 0, 0, 0, -1);
            if (next)
                XAnimSetCompleteGoalWeight(&g_vmState.dobj, next, 1, 0, 1, 0, 0, restart, -1);
            g_vmState.activeLeft = next;
        }
        g_vmState.prevLeftAnim = independent ? ps.weapAnimLeft : -1;
    }

    // WeaponRunXModelAnims / PlayADSAnim: direction selects the clip,
    // while the fraction drives its time, including the resting hip pose.
    if (g_vmState.hasAdsUpAnim || g_vmState.hasAdsDownAnim) {
        const bool reload = ps.weaponstate == 10 && ps.weaponTime > wd->iPositionReloadTransTime;
        const float frac = wd->aimDownSight ? std::clamp(ps.fWeaponPosFrac, 0.0f, 1.0f) : 0.0f;
        const bool raising = wd->aimDownSight && !reload && (ps.pm_flags & 0x10) && !(ps.weapFlags & 2);
        const bool useUp = g_vmState.hasAdsUpAnim && (g_vmState.hasAdsDownAnim ? raising : frac > 0.0f);
        auto pose = [&](unsigned slot, bool active, float time) {
            XAnimSetGoalWeight(&g_vmState.dobj, slot, active ? 1.0f : 0.0f, 0.1f, 0, 0, active, 0, -1);
            XAnimSetTime(g_vmState.tree, slot, time, 0xffffu);
        };
        if (g_vmState.hasAdsUpAnim) pose(64, useUp, frac);
        if (g_vmState.hasAdsDownAnim) pose(65, !useUp, 1.0f - frac);
    }

    DObjUpdateClientInfo(&g_vmState.dobj, std::max(0.001f, std::min(dtSec, 0.05f)), 0);

    // Authentic BO1 viewmodel XAnim sound notetracks (reload mag_out/mag_in/slide/chamber/raise!)
    if (g_vmState.anims && g_vmState.activeAnimIdx >= 1u && g_vmState.activeAnimIdx < 64u) {
        const float curT = XAnimGetTime(g_vmState.tree, g_vmState.activeAnimIdx);
        const XAnimParts* parts = g_vmState.anims->entries[g_vmState.activeAnimIdx].parts;
        if (parts && parts->notify && parts->notifyCount > 0) {
            float prevT = g_vmState.prevAnimTime;
            if (curT < prevT) prevT = -0.001f; // looped or restarted
            for (unsigned int k = 0; k < parts->notifyCount; ++k) {
                const float nt = parts->notify[k].time;
                if (nt > prevT && nt <= curT) {
                    const char* rawName = SL_ConvertToString(parts->notify[k].name, SCRIPTINSTANCE_SERVER);
                    if (rawName && rawName[0]) {
                        if (std::strncmp(rawName, "sndnt#", 6) == 0) {
                            bo1::audio::PlayAlias2D(rawName + 6, 0.90f);
                        } else if (std::strncmp(rawName, "sound#", 6) == 0) {
                            bo1::audio::PlayAlias2D(rawName + 6, 0.90f);
                        } else if (bo1::audio::FindSoundAliasByName(rawName)) {
                            bo1::audio::PlayAlias2D(rawName, 0.90f);
                        }
                    }
                }
            }
        }
        g_vmState.prevAnimTime = curT;
    }

    // Compute full viewmodel skeleton into g_vmState.skelMats
    const int totalObjBones = DObjNumBones(&g_vmState.dobj);
    const int numModels     = DObjGetNumModels(&g_vmState.dobj);
    if (numModels <= 0 || numModels > 3 || totalObjBones <= 0 || totalObjBones > 160) return;

    std::memset(&g_vmState.dobj.skel.partBits, 0, sizeof(g_vmState.dobj.skel.partBits));
    g_vmState.dobj.skel.mat = g_vmState.skelMats;
    int partBits[5] = { -1, -1, -1, -1, -1 };
    DObjCalcSkel(&g_vmState.dobj, partBits);

    // Place viewmodel in world space at player eyePos oriented along ps.viewangles + authentic bgame bob
    float fwd[3], right[3], up[3];
    AngleVectors(ps.viewangles, fwd, right, up);
    const float bobCycle = static_cast<float>(BG_GetBobCycle(&ps));
    const float xySpd    = std::sqrt(ps.velocity[0]*ps.velocity[0] + ps.velocity[1]*ps.velocity[1]);
    const float bobR     = static_cast<float>(BG_CalculateViewMovement_HorizontalBobFactor(&ps, bobCycle, xySpd)) * 0.35f;
    const float bobU     = static_cast<float>(BG_CalculateViewMovement_VerticalBobFactor(&ps, bobCycle, xySpd)) * 0.35f;

    float entAxis[3][3];
    EntityAnglesToAxis(ps.viewangles, entAxis);
    DObjSkelMat vmWorld{};
    for (int r = 0; r < 3; ++r) {
        vmWorld.axis[r][0] = entAxis[r][0];
        vmWorld.axis[r][1] = entAxis[r][1];
        vmWorld.axis[r][2] = entAxis[r][2];
        vmWorld.axis[r][3] = 0.0f;
    }
    vmWorld.origin[0] = cameraPos[0] + right[0] * bobR + up[0] * bobU;
    vmWorld.origin[1] = cameraPos[1] + right[1] * bobR + up[1] * bobU;
    vmWorld.origin[2] = cameraPos[2] + right[2] * bobR + up[2] * bobU;
    vmWorld.origin[3] = 1.0f;

    DObjSkelMat boneWorldMats[160];
    int boneBase = 0;
    unsigned char flashBoneIdx = 0xFEu;
    const bool foundFlashBone = (DObjGetBoneIndex(&g_vmState.dobj, scr_const.tag_flash, &flashBoneIdx, -1) != 0);
    g_vmState.hasFlashTag = false;
    g_vmHasFlashTag = false;

    for (int m = 0; m < numModels; ++m) {
        const XModel* rawModel = DObjGetModel(&g_vmState.dobj, m);
        const XModel* model = static_cast<const XModel*>(bo1::ResolveRealXModel(rawModel));
        if (!model) continue;

        const int mBones = static_cast<int>(model->numBones);
        if (mBones <= 0 || boneBase + mBones > totalObjBones) {
            boneBase += std::max(0, mBones);
            continue;
        }
        if (!model->surfs || !model->materialHandles || !model->baseMat || model->numLods == 0) {
            boneBase += mBones;
            continue;
        }

        for (int b = 0; b < mBones; ++b) {
            DObjSkelMat invBase, animMat, localSkin;
            QuatToInverseSkelMat(&model->baseMat[b], &invBase);
            QuatToSkelMat(&g_vmState.skelMats[boneBase + b], &animMat);
            MulSkelMat(&invBase, &animMat, &localSkin);
            MulSkelMat(&localSkin, &vmWorld, &boneWorldMats[b]);
        }
        if (foundFlashBone && flashBoneIdx >= boneBase && flashBoneIdx < boneBase + mBones) {
            // Exact 3D world position of tag_flash on the equipped gun's barrel tip!
            const int localB = static_cast<int>(flashBoneIdx) - boneBase;
            DObjSkelMat flashAnimMat{}, flashWorldMat{};
            QuatToSkelMat(&g_vmState.skelMats[flashBoneIdx], &flashAnimMat);
            MulSkelMat(&flashAnimMat, &vmWorld, &flashWorldMat);
            g_vmState.flashWorldPos[0] = flashWorldMat.origin[0];
            g_vmState.flashWorldPos[1] = flashWorldMat.origin[1];
            g_vmState.flashWorldPos[2] = flashWorldMat.origin[2];
            g_vmState.hasFlashTag = true;
            g_vmFlashWorldPos[0] = flashWorldMat.origin[0];
            g_vmFlashWorldPos[1] = flashWorldMat.origin[1];
            g_vmFlashWorldPos[2] = flashWorldMat.origin[2];
            g_vmHasFlashTag = true;
            (void)localB;
        }

        const XModelLodInfo& lod = model->lodInfo[0];
        if (lod.numsurfs == 0 || lod.surfIndex + lod.numsurfs > model->numsurfs) {
            boneBase += mBones;
            continue;
        }

        for (uint32_t s = 0; s < lod.numsurfs; ++s) {
            const XSurface& surf = model->surfs[lod.surfIndex + s];
            bool hidden = false;
            for (int word = 0; word < 5; ++word)
                hidden |= (surf.partBits[word] & g_vmState.hidden[m][word]) != 0;
            if (hidden) continue;
            const Material* mat  = model->materialHandles[lod.surfIndex + s];
            const char* matName  = (mat && mat->info.name) ? mat->info.name : nullptr;
            if (bo1::ShouldSkipMaterialName(matName)) continue;
            if (!surf.verts0 || !surf.triIndices || surf.vertCount == 0 || surf.triCount == 0) continue;
            if (out.vertices.size() + surf.vertCount > kMaxSkinnedVertsPerFrame) break;

            const uint32_t texIdx = bo1::ResolveMaterialTextureIndex(mat);
            const bool cutout = bo1::ClassifyMaterialRenderMode(mat) == bo1::MaterialRenderMode::AlphaTest;
            auto& bucket = vmBuckets[texIdx | (uint64_t(cutout) << 32)];
            const uint32_t baseOutV = static_cast<uint32_t>(out.vertices.size());
            out.vertices.resize(baseOutV + surf.vertCount);

            const bool vmEmissive = bo1::IsMaterialEmissive(mat);
            const float vmEffect = bo1::MaterialEffectScale(mat);
            float vmLg[3] = { 0.14f, 0.14f, 0.16f };
            bo1::SampleWorldLightGrid(cameraPos, vmLg);
            const float vmTint[3] = {
                std::sqrt(std::max(0.001f, std::min(1.0f, vmLg[0] * 0.25f))),
                std::sqrt(std::max(0.001f, std::min(1.0f, vmLg[1] * 0.25f))),
                std::sqrt(std::max(0.001f, std::min(1.0f, vmLg[2] * 0.25f)))
            };

            auto writeMeta = [&](uint32_t vIdx, const GfxPackedVertex& pv, const DObjSkelMat& primaryBone) {
                auto& dst = out.vertices[baseOutV + vIdx];
                float localN[3];
                bo1::UnpackBo1NormalAndUv(pv.normal.packed, pv.texCoord.packed, localN, dst.uv);
                TransformDir(localN, primaryBone, dst.normal);
                float localT[4];
                bo1::UnpackBo1Tangent(pv.tangent.packed, pv.binormalSign, localT);
                TransformDir(localT, primaryBone, dst.tangent);
                dst.tangent[3] = localT[3] * vmEffect;
                dst.lmUv[0] = vmEmissive ? -2.0f : -1.0f;
                dst.lmUv[1] = vmEmissive ? -2.0f : -1.0f;
                const uint32_t c = pv.color.packed;
                const float cb = ((c >>  0) & 0xFF) / 255.0f;
                const float cg = ((c >>  8) & 0xFF) / 255.0f;
                const float cr = ((c >> 16) & 0xFF) / 255.0f;
                if (vmEmissive) {
                    dst.color[0] = 0.85f + 0.15f * cr;
                    dst.color[1] = 0.85f + 0.15f * cg;
                    dst.color[2] = 0.85f + 0.15f * cb;
                } else {
                    dst.color[0] = (0.78f + 0.22f * cr) * vmTint[0];
                    dst.color[1] = (0.78f + 0.22f * cg) * vmTint[1];
                    dst.color[2] = (0.78f + 0.22f * cb) * vmTint[2];
                }
            };

            const bool isSkinned = (surf.flags & 0x80) != 0 && surf.vertInfo.vertsBlend != nullptr;
            if (isSkinned) {
                const uint16_t* vb = surf.vertInfo.vertsBlend;
                uint32_t vi = 0;

                const uint32_t c0 = std::min<uint32_t>(surf.vertInfo.vertCount[0], surf.vertCount - vi);
                for (uint32_t k = 0; k < c0; ++k, ++vi, vb += 1) {
                    const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    TransformPos(pv.xyz, boneWorldMats[b0], out.vertices[baseOutV + vi].pos);
                    writeMeta(vi, pv, boneWorldMats[b0]);
                }
                const uint32_t c1 = std::min<uint32_t>(surf.vertInfo.vertCount[1], surf.vertCount - vi);
                for (uint32_t k = 0; k < c1; ++k, ++vi, vb += 3) {
                    const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                    const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                    const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                    const float w0 = 1.0f - w1;
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    float p0[3], p1[3];
                    TransformPos(pv.xyz, boneWorldMats[b0], p0);
                    TransformPos(pv.xyz, boneWorldMats[b1], p1);
                    auto& dst = out.vertices[baseOutV + vi];
                    dst.pos[0] = p0[0] * w0 + p1[0] * w1;
                    dst.pos[1] = p0[1] * w0 + p1[1] * w1;
                    dst.pos[2] = p0[2] * w0 + p1[2] * w1;
                    writeMeta(vi, pv, boneWorldMats[b0]);
                }
                const uint32_t c2 = std::min<uint32_t>(surf.vertInfo.vertCount[2], surf.vertCount - vi);
                for (uint32_t k = 0; k < c2; ++k, ++vi, vb += 5) {
                    const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                    const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                    const int b2 = std::min(mBones - 1, static_cast<int>(vb[3] >> 6));
                    const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                    const float w2 = static_cast<float>(vb[4]) * (1.0f / 65536.0f);
                    const float w0 = 1.0f - (w1 + w2);
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    float p0[3], p1[3], p2[3];
                    TransformPos(pv.xyz, boneWorldMats[b0], p0);
                    TransformPos(pv.xyz, boneWorldMats[b1], p1);
                    TransformPos(pv.xyz, boneWorldMats[b2], p2);
                    auto& dst = out.vertices[baseOutV + vi];
                    dst.pos[0] = p0[0] * w0 + p1[0] * w1 + p2[0] * w2;
                    dst.pos[1] = p0[1] * w0 + p1[1] * w1 + p2[1] * w2;
                    dst.pos[2] = p0[2] * w0 + p1[2] * w1 + p2[2] * w2;
                    writeMeta(vi, pv, boneWorldMats[b0]);
                }
                const uint32_t c3 = std::min<uint32_t>(surf.vertInfo.vertCount[3], surf.vertCount - vi);
                for (uint32_t k = 0; k < c3; ++k, ++vi, vb += 7) {
                    const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                    const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                    const int b2 = std::min(mBones - 1, static_cast<int>(vb[3] >> 6));
                    const int b3 = std::min(mBones - 1, static_cast<int>(vb[5] >> 6));
                    const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                    const float w2 = static_cast<float>(vb[4]) * (1.0f / 65536.0f);
                    const float w3 = static_cast<float>(vb[6]) * (1.0f / 65536.0f);
                    const float w0 = 1.0f - (w1 + w2 + w3);
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    float p0[3], p1[3], p2[3], p3[3];
                    TransformPos(pv.xyz, boneWorldMats[b0], p0);
                    TransformPos(pv.xyz, boneWorldMats[b1], p1);
                    TransformPos(pv.xyz, boneWorldMats[b2], p2);
                    TransformPos(pv.xyz, boneWorldMats[b3], p3);
                    auto& dst = out.vertices[baseOutV + vi];
                    dst.pos[0] = p0[0] * w0 + p1[0] * w1 + p2[0] * w2 + p3[0] * w3;
                    dst.pos[1] = p0[1] * w0 + p1[1] * w1 + p2[1] * w2 + p3[1] * w3;
                    dst.pos[2] = p0[2] * w0 + p1[2] * w1 + p2[2] * w2 + p3[2] * w3;
                    writeMeta(vi, pv, boneWorldMats[b0]);
                }
                for (; vi < surf.vertCount; ++vi) {
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                    writeMeta(vi, pv, boneWorldMats[0]);
                }
            } else if (surf.vertList && surf.vertListCount > 0) {
                uint32_t vi = 0;
                for (uint32_t rl = 0; rl < surf.vertListCount && vi < surf.vertCount; ++rl) {
                    const XRigidVertList& vl = surf.vertList[rl];
                    const int b0 = std::min(mBones - 1, static_cast<int>(vl.boneOffset >> 6));
                    const uint32_t cnt = std::min<uint32_t>(vl.vertCount, surf.vertCount - vi);
                    for (uint32_t k = 0; k < cnt; ++k, ++vi) {
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        TransformPos(pv.xyz, boneWorldMats[b0], out.vertices[baseOutV + vi].pos);
                        writeMeta(vi, pv, boneWorldMats[b0]);
                    }
                }
                for (; vi < surf.vertCount; ++vi) {
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                    writeMeta(vi, pv, boneWorldMats[0]);
                }
            } else {
                for (uint32_t vi = 0; vi < surf.vertCount; ++vi) {
                    const GfxPackedVertex& pv = surf.verts0[vi];
                    TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                    writeMeta(vi, pv, boneWorldMats[0]);
                }
            }

            for (uint32_t t = 0; t < surf.triCount; ++t) {
                const uint16_t i0 = surf.triIndices[t * 3 + 0];
                const uint16_t i1 = surf.triIndices[t * 3 + 1];
                const uint16_t i2 = surf.triIndices[t * 3 + 2];
                if (i0 >= surf.vertCount || i1 >= surf.vertCount || i2 >= surf.vertCount) continue;
                bucket.push_back(baseOutV + i0);
                bucket.push_back(baseOutV + i1);
                bucket.push_back(baseOutV + i2);
            }
        }
        boneBase += mBones;
    }
}

// Client-only port of _zombiemode_weapons.csc::weapon_box_callback.
// No server entities, inventory changes or calls to the gameplay RNG.
struct BoxDisplay {
    const XModel* model;
    const WeaponVariantDef* variant;
    int entity;
    float rise;
    bool second;
    bool changed;
};
struct BoxSpin {
    int start, useCount, cycle;
    unsigned seed;
    std::vector<const WeaponVariantDef*> variants;
};

static unsigned boxDisplayField = 0;
static std::unordered_map<int, BoxSpin> spins;

static std::vector<const WeaponVariantDef*> BoxVariants(unsigned field) {
    std::vector<const WeaponVariantDef*> variants;
    auto include = [&](const char* name) {
        const int index = BG_FindWeaponIndexForName(name);
        const auto* variant = index > 0 ? BG_GetWeaponVariantDef(index) : nullptr;
        const auto* def = variant ? variant->weapDef : nullptr;
        if (def && def->worldModel && def->worldModel[0]) variants.push_back(variant);
    };
    constexpr auto inst = SCRIPTINSTANCE_CLIENT;
    const unsigned root = gScrVarPub[inst].levelId;
    const unsigned id = root && field ? FindVariable(inst, root, field) : 0;
    if (id && GetValueType(inst, id) == VAR_POINTER) {
        const unsigned array = GetVariableValueAddress(inst, id)->u.pointerValue;
        if (GetObjectType(inst, array) == VAR_ARRAY) {
            const unsigned size = GetArraySize(inst, array);
            for (unsigned j = 0; j < size; ++j) {
                const unsigned item = FindArrayVariable(inst, array, j);
                if (item && GetValueType(inst, item) == VAR_STRING)
                    include(SL_ConvertToString(GetVariableValueAddress(inst, item)->u.stringValue, inst));
            }
        }
    }
    if (variants.empty()) {
        for (const auto& name : bo1::MapBoxDisplayNames()) include(name.c_str());
    }
    if (variants.empty()) {
        // Same fallback as treasure_chest_ChooseRandomWeapon.
        include("python_zm"); include("g11_lps_zm"); include("famas_zm");
    }
    return variants;
}

static std::vector<BoxDisplay> BoxDisplays() {
    if (level.time < g_lastFxLevelTime) spins.clear();
    if (g_lastFxLevelTime < 0 || level.time < g_lastFxLevelTime)
        __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] map=%zu resolved=%zu",
                            bo1::MapBoxDisplayNames().size(), BoxVariants(boxDisplayField).size());
    std::vector<BoxDisplay> displays;
    for (int i = 1; i < level.num_entities && i < 1024; ++i) {
        const auto& ent = g_entities[i];
        if (!ent.r.inuse || ent.s.eType != ET_SCRIPTMOVER || !(ent.s.lerp.eFlags2 & (1u << 15)) ||
            (ent.s.lerp.eFlags & 0x20u)) {
            if (!spins.empty() && spins.erase(i))
                __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] stop ent=%d", i);
            continue;
        }
        auto& state = spins[i];
        if (state.variants.empty() || state.useCount != ent.useCount) {
            state = {level.time, ent.useCount, -1, unsigned(level.time + i), BoxVariants(boxDisplayField)};
            __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] start ent=%d models=%zu", i, state.variants.size());
            if (state.variants.empty()) continue;
        }
        const int ms = level.time - state.start;
        if (ms >= 3900) continue;
        const int cycle = ms < 1000 ? ms/50 : ms < 2000 ? 20+(ms-1000)/100 :
                          ms < 3000 ? 30+(ms-2000)/200 : 35+(ms-3000)/300;
        const bool changed = state.cycle != cycle;
        while (state.cycle < cycle) {
            state.seed = state.seed * 1664525u + 1013904223u;
            ++state.cycle;
        }
        const auto* variant = state.variants[(uint64_t(state.seed) * state.variants.size()) >> 32];
        // MoveTo(+64, 3, 2, .9): integrate linear acceleration, coast, then deceleration.
        const float t = std::min(ms * 0.001f, 3.0f);
        const float speed = 64.0f / 1.55f;
        const float rise = t < 2 ? speed*t*t/4 : t < 2.1f ? speed*(t-1) :
                           64.0f - speed*(3-t)*(3-t)/1.8f;
        const auto* def = variant->weapDef;
        auto append = [&](const XModel* raw, bool second) {
            const auto* model = static_cast<const XModel*>(bo1::ResolveRealXModel(raw));
            if (model && model->surfs && model->numBones)
                displays.push_back({model, variant, i, rise, second, changed});
        };
        append(def->worldModel[0], false);
        if (def->bDualWield) {
            const auto* other = def->dualWieldWeaponIndex && def->dualWieldWeaponIndex < BG_GetNumWeapons()
                ? BG_GetWeaponDef(def->dualWieldWeaponIndex) : nullptr;
            append(other && other->worldModel && other->worldModel[0] ? other->worldModel[0] : def->worldModel[0], true);
        }
    }
    return displays;
}

} // namespace

void BuildSkinnedServerSceneLocked(const float cameraPos[3], float dtSec, bool thirdPerson, SkinnedFrameData& out) {
    out.vertices.clear();
    out.indices.clear();
    out.batches.clear();
    out.worldBatchCount = 0;
    out.fxBatchCount    = 0;
    out.skinnedEntities = 0;
    out.skinnedActors   = 0;
    out.skinnedVerts    = 0;
    out.skinnedTris     = 0;

    if (sv.state != SS_GAME || !SV_Loaded()) return;

    // Group dynamic indices by resolved Vulkan texture index
    std::unordered_map<uint32_t, std::vector<uint32_t>> buckets;
    buckets.reserve(32);

    int allPartBits[5];
    allPartBits[0] = -1; allPartBits[1] = -1; allPartBits[2] = -1; allPartBits[3] = -1; allPartBits[4] = -1;

    DObjSkelMat boneWorldMats[160];

    // Pass 0: zombies, corpses, power-ups, projectiles (highest priority)
    // Pass 1: live ET_SCRIPTMOVER props (barricade boards, buyable doors, mystery box, perk machines)
    const auto displays = BoxDisplays();
    const int entityCount = std::min(level.num_entities, 1024);
    for (int pass = 0; pass < 2; ++pass)
    for (int slot = 0; slot < entityCount + (pass == 0 ? int(displays.size()) : 0); ++slot) {
        const BoxDisplay* preview = slot >= entityCount ? &displays[slot - entityCount] : nullptr;
        const int i = preview ? preview->entity : slot;
        gentity_s* ent = &g_entities[i];
        if (!ent->r.inuse) continue;
        // Skip entities hidden via GSC hide() (EF_NODRAW = 0x20 in BO1 Zombies)
        if ((ent->s.lerp.eFlags & 0x20u) != 0) continue;

        const int eType = ent->s.eType;
        const bool isPlayer = (eType == ET_PLAYER);
        const bool isActor  = (eType == ET_ACTOR || eType == ET_ACTOR_CORPSE);
        const bool isItem   = (eType == ET_ITEM || eType == ET_MISSILE);
        const bool isMover  = (eType == ET_SCRIPTMOVER);
        if (pass == 0 && !preview && !isActor && !isItem && !(thirdPerson && isPlayer)) continue;
        if (pass == 1 && !isMover) continue;

        DObj* obj = preview ? nullptr : Com_GetServerDObj(i);
        if (!preview && !obj) continue;

        const int numModels = preview ? 1 : DObjGetNumModels(obj);
        const int totalObjBones = preview ? preview->model->numBones : DObjNumBones(obj);
        if (numModels <= 0 || totalObjBones <= 0 || totalObjBones > 160) continue;

        const float dx = ent->r.currentOrigin[0] - cameraPos[0];
        const float dy = ent->r.currentOrigin[1] - cameraPos[1];
        const float dz = ent->r.currentOrigin[2] - cameraPos[2];
        const float dist = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (dist > (isMover ? 2400.0f : 3200.0f)) continue;

        // All surfaces on this entity share the same light-grid sample.
        float entSamplePos[3] = {
            ent->r.currentOrigin[0],
            ent->r.currentOrigin[1],
            ent->r.currentOrigin[2] + 36.0f
        };
        float entLg[3] = { 0.14f, 0.14f, 0.16f };
        bo1::SampleWorldLightGrid(entSamplePos, entLg);
        const float entTint[3] = {
            std::sqrt(std::max(0.001f, std::min(1.0f, entLg[0] * 0.25f))),
            std::sqrt(std::max(0.001f, std::min(1.0f, entLg[1] * 0.25f))),
            std::sqrt(std::max(0.001f, std::min(1.0f, entLg[2] * 0.25f)))
        };


        // Animated entities (actors or script_models with an XAnimTree) use real G_DObjCalcPose;
        // rigid script_models without an animtree (boards, doors, debris) fast-path directly to entWorld.
        const bool useAnimPose = isActor || isPlayer || (obj && DObjGetTree(obj) != nullptr);
        const DObjAnimMat* poseMats = nullptr;
        if (useAnimPose) {
            int partBits[5] = { -1, -1, -1, -1, -1 };
            if (isPlayer) {
                if (!SV_DObjCreateSkelForBones(obj, partBits)) {
                    DObjCalcSkel(obj, partBits);
                }
            } else {
                G_DObjCalcPose(ent, partBits);
            }
            poseMats = DObjGetRotTransArray(obj);
            if (!poseMats) continue;
        }

        unsigned int hidePartBits[5]{};
        if (obj) DObjGetHidePartBits(obj, hidePartBits);
        if (preview && preview->model->localBoneNames && preview->variant->hideTags) {
            const auto* tags = preview->variant->hideTags;
            for (int h = 0; h < 32 && tags[h]; ++h) {
                unsigned char bone = 0xfe;
                if (XModelGetBoneIndex(preview->model, tags[h], 0, &bone) && bone < 160)
                    hidePartBits[bone >> 5] |= 0x80000000u >> (bone & 31);
            }
        }

        // World transform of entity
        float entAxis[3][3];
        float angles[3] = {ent->r.currentAngles[0], ent->r.currentAngles[1], ent->r.currentAngles[2]};
        if (preview) angles[1] += 180.0f;
        EntityAnglesToAxis(angles, entAxis);
        DObjSkelMat entWorld{};
        for (int r = 0; r < 3; ++r) {
            entWorld.axis[r][0] = entAxis[r][0];
            entWorld.axis[r][1] = entAxis[r][1];
            entWorld.axis[r][2] = entAxis[r][2];
            entWorld.axis[r][3] = 0.0f;
        }
        entWorld.origin[0] = ent->r.currentOrigin[0];
        entWorld.origin[1] = ent->r.currentOrigin[1];
        entWorld.origin[2] = ent->r.currentOrigin[2];
        entWorld.origin[3] = 1.0f;

        if (preview) {
            entWorld.origin[2] += preview->rise;
            if (preview->second) for (int k = 0; k < 3; ++k) entWorld.origin[k] -= 3;
        }
        bool drewEnt = false;
        int boneBase = 0;

        for (int m = 0; m < numModels; ++m) {
            const XModel* rawModel = preview ? preview->model : DObjGetModel(obj, m);
            const XModel* model = static_cast<const XModel*>(bo1::ResolveRealXModel(rawModel));
            if (!model) continue;

            const int mBones = static_cast<int>(model->numBones);
            if (mBones <= 0 || boneBase + mBones > totalObjBones) {
                boneBase += std::max(0, mBones);
                continue;
            }
            if (!model->surfs || !model->materialHandles || model->numLods == 0) {
                boneBase += mBones;
                continue;
            }
            if (useAnimPose && !model->baseMat) {
                boneBase += mBones;
                continue;
            }

            if (useAnimPose) {
                // Build world-space skinning matrices: (invBaseMat * animPoseMat) * entWorld
                for (int b = 0; b < mBones; ++b) {
                    DObjSkelMat invBase, animMat, localSkin;
                    QuatToInverseSkelMat(&model->baseMat[b], &invBase);
                    QuatToSkelMat(&poseMats[boneBase + b], &animMat);
                    MulSkelMat(&invBase, &animMat, &localSkin);
                    MulSkelMat(&localSkin, &entWorld, &boneWorldMats[b]);
                }
            } else {
                for (int b = 0; b < mBones; ++b) {
                    boneWorldMats[b] = entWorld;
                }
            }

            // Select LOD (LOD 1 at medium distance keeps Adreno 619 locked at 60 FPS)
            int lodIdx = 0;
            if (dist > 650.0f && model->numLods > 1 && model->lodInfo[1].numsurfs > 0) lodIdx = 1;
            if (dist > 1400.0f && model->numLods > 2 && model->lodInfo[2].numsurfs > 0) lodIdx = 2;

            const XModelLodInfo& lod = model->lodInfo[lodIdx];
            if (lod.numsurfs == 0 || lod.surfIndex + lod.numsurfs > model->numsurfs) {
                boneBase += mBones;
                continue;
            }

            for (uint32_t s = 0; s < lod.numsurfs; ++s) {
                const XSurface& surf = model->surfs[lod.surfIndex + s];
                const Material* mat  = model->materialHandles[lod.surfIndex + s];
                const char* matName  = (mat && mat->info.name) ? mat->info.name : nullptr;
                if (bo1::ShouldSkipMaterialName(matName)) continue;
                if (!surf.verts0 || !surf.triIndices || surf.vertCount == 0 || surf.triCount == 0) continue;

                if (out.vertices.size() + surf.vertCount > kMaxSkinnedVertsPerFrame) break;
                if (out.indices.size() + static_cast<size_t>(surf.triCount) * 3u > kMaxSkinnedIndicesPerFrame) break;

                const uint32_t texIdx = bo1::ResolveMaterialTextureIndex(mat);
                auto& bucket = buckets[texIdx];
                const size_t beforeSurface = bucket.size();

                const uint32_t baseOutV = static_cast<uint32_t>(out.vertices.size());
                out.vertices.resize(baseOutV + surf.vertCount);

                const bool isSkinned = (surf.flags & 0x80) != 0 && surf.vertInfo.vertsBlend != nullptr;
                std::vector<uint8_t> vertHidden(surf.vertCount, 0);

                const bool entEmissive = bo1::IsMaterialEmissive(mat);
                const float entEffect = bo1::MaterialEffectScale(mat);
                auto writeVertexMeta = [&](uint32_t vIdx, const GfxPackedVertex& pv, const DObjSkelMat& primaryBone) {
                    auto& dst = out.vertices[baseOutV + vIdx];
                    float localN[3];
                    bo1::UnpackBo1NormalAndUv(pv.normal.packed, pv.texCoord.packed, localN, dst.uv);
                    TransformDir(localN, primaryBone, dst.normal);
                    float localT[4];
                    bo1::UnpackBo1Tangent(pv.tangent.packed, pv.binormalSign, localT);
                    TransformDir(localT, primaryBone, dst.tangent);
                    dst.tangent[3] = localT[3] * entEffect;
                    dst.lmUv[0] = entEmissive ? -2.0f : -1.0f;
                    dst.lmUv[1] = entEmissive ? -2.0f : -1.0f;
                    const uint32_t c = pv.color.packed;
                    const float cb = ((c >>  0) & 0xFF) / 255.0f;
                    const float cg = ((c >>  8) & 0xFF) / 255.0f;
                    const float cr = ((c >> 16) & 0xFF) / 255.0f;
                    if (entEmissive) {
                        dst.color[0] = 0.90f + 0.10f * cr;
                        dst.color[1] = 0.90f + 0.10f * cg;
                        dst.color[2] = 0.90f + 0.10f * cb;
                    } else {
                        dst.color[0] = (0.76f + 0.24f * cr) * entTint[0];
                        dst.color[1] = (0.76f + 0.24f * cg) * entTint[1];
                        dst.color[2] = (0.76f + 0.24f * cb) * entTint[2];
                    }
                };

                if (isSkinned) {
                    const uint16_t* vb = surf.vertInfo.vertsBlend;
                    uint32_t vi = 0;

                    // 1-bone vertices
                    const uint32_t c0 = std::min<uint32_t>(surf.vertInfo.vertCount[0], surf.vertCount - vi);
                    for (uint32_t k = 0; k < c0; ++k, ++vi, vb += 1) {
                        const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                        if (IsBoneHidden(hidePartBits, boneBase + b0)) vertHidden[vi] = 1;
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        TransformPos(pv.xyz, boneWorldMats[b0], out.vertices[baseOutV + vi].pos);
                        writeVertexMeta(vi, pv, boneWorldMats[b0]);
                    }

                    // 2-bone vertices
                    const uint32_t c1 = std::min<uint32_t>(surf.vertInfo.vertCount[1], surf.vertCount - vi);
                    for (uint32_t k = 0; k < c1; ++k, ++vi, vb += 3) {
                        const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                        const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                        const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                        const float w0 = 1.0f - w1;
                        if (IsBoneHidden(hidePartBits, boneBase + b0) && IsBoneHidden(hidePartBits, boneBase + b1)) {
                            vertHidden[vi] = 1;
                        }
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        float p0[3], p1[3];
                        TransformPos(pv.xyz, boneWorldMats[b0], p0);
                        TransformPos(pv.xyz, boneWorldMats[b1], p1);
                        auto& dst = out.vertices[baseOutV + vi];
                        dst.pos[0] = p0[0] * w0 + p1[0] * w1;
                        dst.pos[1] = p0[1] * w0 + p1[1] * w1;
                        dst.pos[2] = p0[2] * w0 + p1[2] * w1;
                        writeVertexMeta(vi, pv, boneWorldMats[b0]);
                    }

                    // 3-bone vertices
                    const uint32_t c2 = std::min<uint32_t>(surf.vertInfo.vertCount[2], surf.vertCount - vi);
                    for (uint32_t k = 0; k < c2; ++k, ++vi, vb += 5) {
                        const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                        const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                        const int b2 = std::min(mBones - 1, static_cast<int>(vb[3] >> 6));
                        const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                        const float w2 = static_cast<float>(vb[4]) * (1.0f / 65536.0f);
                        const float w0 = 1.0f - (w1 + w2);
                        if (IsBoneHidden(hidePartBits, boneBase + b0)) vertHidden[vi] = 1;
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        float p0[3], p1[3], p2[3];
                        TransformPos(pv.xyz, boneWorldMats[b0], p0);
                        TransformPos(pv.xyz, boneWorldMats[b1], p1);
                        TransformPos(pv.xyz, boneWorldMats[b2], p2);
                        auto& dst = out.vertices[baseOutV + vi];
                        dst.pos[0] = p0[0] * w0 + p1[0] * w1 + p2[0] * w2;
                        dst.pos[1] = p0[1] * w0 + p1[1] * w1 + p2[1] * w2;
                        dst.pos[2] = p0[2] * w0 + p1[2] * w1 + p2[2] * w2;
                        writeVertexMeta(vi, pv, boneWorldMats[b0]);
                    }

                    // 4-bone vertices
                    const uint32_t c3 = std::min<uint32_t>(surf.vertInfo.vertCount[3], surf.vertCount - vi);
                    for (uint32_t k = 0; k < c3; ++k, ++vi, vb += 7) {
                        const int b0 = std::min(mBones - 1, static_cast<int>(vb[0] >> 6));
                        const int b1 = std::min(mBones - 1, static_cast<int>(vb[1] >> 6));
                        const int b2 = std::min(mBones - 1, static_cast<int>(vb[3] >> 6));
                        const int b3 = std::min(mBones - 1, static_cast<int>(vb[5] >> 6));
                        const float w1 = static_cast<float>(vb[2]) * (1.0f / 65536.0f);
                        const float w2 = static_cast<float>(vb[4]) * (1.0f / 65536.0f);
                        const float w3 = static_cast<float>(vb[6]) * (1.0f / 65536.0f);
                        const float w0 = 1.0f - (w1 + w2 + w3);
                        if (IsBoneHidden(hidePartBits, boneBase + b0)) vertHidden[vi] = 1;
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        float p0[3], p1[3], p2[3], p3[3];
                        TransformPos(pv.xyz, boneWorldMats[b0], p0);
                        TransformPos(pv.xyz, boneWorldMats[b1], p1);
                        TransformPos(pv.xyz, boneWorldMats[b2], p2);
                        TransformPos(pv.xyz, boneWorldMats[b3], p3);
                        auto& dst = out.vertices[baseOutV + vi];
                        dst.pos[0] = p0[0] * w0 + p1[0] * w1 + p2[0] * w2 + p3[0] * w3;
                        dst.pos[1] = p0[1] * w0 + p1[1] * w1 + p2[1] * w2 + p3[1] * w3;
                        dst.pos[2] = p0[2] * w0 + p1[2] * w1 + p2[2] * w2 + p3[2] * w3;
                        writeVertexMeta(vi, pv, boneWorldMats[b0]);
                    }

                    // Any leftover vertices default to root bone 0
                    for (; vi < surf.vertCount; ++vi) {
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                        writeVertexMeta(vi, pv, boneWorldMats[0]);
                    }
                } else if (surf.vertList && surf.vertListCount > 0) {
                    // Rigid surface (e.g., zombie head, helmet, power-up, grenade)
                    uint32_t vi = 0;
                    for (uint32_t rl = 0; rl < surf.vertListCount && vi < surf.vertCount; ++rl) {
                        const XRigidVertList& vl = surf.vertList[rl];
                        const int b0 = std::min(mBones - 1, static_cast<int>(vl.boneOffset >> 6));
                        const bool hidden = IsBoneHidden(hidePartBits, boneBase + b0);
                        const uint32_t cnt = std::min<uint32_t>(vl.vertCount, surf.vertCount - vi);
                        for (uint32_t k = 0; k < cnt; ++k, ++vi) {
                            if (hidden) vertHidden[vi] = 1;
                            const GfxPackedVertex& pv = surf.verts0[vi];
                            TransformPos(pv.xyz, boneWorldMats[b0], out.vertices[baseOutV + vi].pos);
                            writeVertexMeta(vi, pv, boneWorldMats[b0]);
                        }
                    }
                    for (; vi < surf.vertCount; ++vi) {
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                        writeVertexMeta(vi, pv, boneWorldMats[0]);
                    }
                } else {
                    for (uint32_t vi = 0; vi < surf.vertCount; ++vi) {
                        const GfxPackedVertex& pv = surf.verts0[vi];
                        TransformPos(pv.xyz, boneWorldMats[0], out.vertices[baseOutV + vi].pos);
                        writeVertexMeta(vi, pv, boneWorldMats[0]);
                    }
                }

                // Append visible triangles
                for (uint32_t t = 0; t < surf.triCount; ++t) {
                    const uint16_t i0 = surf.triIndices[t * 3 + 0];
                    const uint16_t i1 = surf.triIndices[t * 3 + 1];
                    const uint16_t i2 = surf.triIndices[t * 3 + 2];
                    if (i0 >= surf.vertCount || i1 >= surf.vertCount || i2 >= surf.vertCount) continue;
                    if (vertHidden[i0] && vertHidden[i1] && vertHidden[i2]) continue;
                    bucket.push_back(baseOutV + i0);
                    bucket.push_back(baseOutV + i1);
                    bucket.push_back(baseOutV + i2);
                }
                if (bucket.size() > beforeSurface) {
#ifndef NDEBUG
                    if (isActor && !drewEnt && out.skinnedActors == 0) {
                        static int lastActorLog = -2000;
                        if (level.time < lastActorLog || level.time - lastActorLog >= 2000) {
                            lastActorLog = level.time;
                            __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
                                "[ACTOR] id=%d model=%s lod=%d material=%s tex=%u surfaceTris=%zu",
                                i, model->name ? model->name : "?", lodIdx, matName ? matName : "?",
                                texIdx, (bucket.size() - beforeSurface) / 3);
                        }
                    }
#endif
                    drewEnt = true;
                }
            }

            boneBase += mBones;
        }

#ifndef NDEBUG
        if (preview && preview->changed)
            __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] draw=%d model=%s rise=%.1f",
                                int(drewEnt), preview->model->name, preview->rise);
#endif
        if (drewEnt) {
            ++out.skinnedEntities;
            if (isActor) ++out.skinnedActors;
        }
    }

    // Pass 2 (Fase 4c): submodelos GfxBrushModel vivos (puertas, escombros, movers script_brushmodel).
    // Equivalente a CG_ScriptMover -> R_AddBrushModelToSceneFromAngles(bmodel, pose.origin, pose.angles):
    // placement = origen/angulos actuales de la entidad; se omiten entidades liberadas, ocultas o NOCLIENT.
    std::unordered_map<uint64_t, std::vector<uint32_t>> bmodelBuckets;
    {
        const auto& bms = bo1::GetBrushModelGeometry();
        static std::unordered_map<int, int> s_loggedBmodelEnts;
        for (int i = 0; i < level.num_entities && i < 1024 && !bms.empty(); ++i) {
            gentity_s* ent = &g_entities[i];
            if (!ent->r.inuse || !ent->r.bmodel) continue;
            if ((ent->r.svFlags & 1u) != 0) continue;            // SVF_NOCLIENT (triggers / hide())
            if ((ent->s.lerp.eFlags & 0x20u) != 0) continue;     // EF_NODRAW
            const int bmIdx = static_cast<int>(ent->s.index.brushmodel);
            if (bmIdx <= 0 || bmIdx >= static_cast<int>(bms.size())) continue;
            const bo1::BrushModelGeom& geom = bms[bmIdx];
            if (geom.verts.empty()) continue;

            auto logIt = s_loggedBmodelEnts.find(i);
            if (logIt == s_loggedBmodelEnts.end() || logIt->second != bmIdx) {
                s_loggedBmodelEnts[i] = bmIdx;
                __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
                    "[BMODEL ENT] ent=%d bmodel=%d eType=%d origin=(%.1f %.1f %.1f) angles=(%.1f %.1f %.1f) verts=%zu",
                    i, bmIdx, static_cast<int>(ent->s.eType),
                    ent->r.currentOrigin[0], ent->r.currentOrigin[1], ent->r.currentOrigin[2],
                    ent->r.currentAngles[0], ent->r.currentAngles[1], ent->r.currentAngles[2],
                    geom.verts.size());
            }

            if (out.vertices.size() + geom.verts.size() > kMaxSkinnedVertsPerFrame) break;

            float entAxis[3][3];
            EntityAnglesToAxis(ent->r.currentAngles, entAxis);
            DObjSkelMat entWorld{};
            for (int r = 0; r < 3; ++r) {
                entWorld.axis[r][0] = entAxis[r][0];
                entWorld.axis[r][1] = entAxis[r][1];
                entWorld.axis[r][2] = entAxis[r][2];
                entWorld.axis[r][3] = 0.0f;
            }
            entWorld.origin[0] = ent->r.currentOrigin[0];
            entWorld.origin[1] = ent->r.currentOrigin[1];
            entWorld.origin[2] = ent->r.currentOrigin[2];
            entWorld.origin[3] = 1.0f;

            const uint32_t baseV = static_cast<uint32_t>(out.vertices.size());
            out.vertices.resize(baseV + geom.verts.size());
            for (size_t v = 0; v < geom.verts.size(); ++v) {
                const bo1::BspVertex& src = geom.verts[v];
                bo1::BspVertex& dst = out.vertices[baseV + v];
                dst = src;
                TransformPos(src.pos, entWorld, dst.pos);
                TransformDir(src.normal, entWorld, dst.normal);
                TransformDir(src.tangent, entWorld, dst.tangent);
                dst.tangent[3] = src.tangent[3];
            }
            for (const auto& grp : geom.groups) {
                const uint64_t key = (static_cast<uint64_t>(grp.textureIndex) << 32) |
                                     (static_cast<uint64_t>(grp.lightmapIndex & 0xFFFFu) << 16) |
                                     (static_cast<uint64_t>(static_cast<uint8_t>(grp.renderMode)) << 8) |
                                     static_cast<uint64_t>(grp.sortKey);
                auto& bucket = bmodelBuckets[key];
                bucket.reserve(bucket.size() + grp.indices.size());
                for (uint32_t li : grp.indices) bucket.push_back(baseV + li);
            }
            ++out.skinnedEntities;
        }
    }

    for (auto& kv : bmodelBuckets) {
        if (kv.second.empty()) continue;
        if (out.indices.size() + kv.second.size() > kMaxSkinnedIndicesPerFrame) break;
        bo1::DrawBatch batch{};
        batch.textureIndex  = static_cast<uint32_t>(kv.first >> 32);
        batch.lightmapIndex = static_cast<uint32_t>((kv.first >> 16) & 0xFFFFu);
        batch.renderMode    = static_cast<bo1::MaterialRenderMode>((kv.first >> 8) & 0xFFu);
        batch.sortKey       = static_cast<uint8_t>(kv.first & 0xFFu);
        batch.firstIndex    = static_cast<uint32_t>(out.indices.size());
        batch.indexCount    = static_cast<uint32_t>(kv.second.size());
        out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
        out.batches.push_back(batch);
    }

    const uint8_t camProbe = bo1::FindNearestReflectionProbe(cameraPos);
    for (auto& kv : buckets) {
        if (kv.second.empty()) continue;
        if (out.indices.size() + kv.second.size() > kMaxSkinnedIndicesPerFrame) break;
        bo1::DrawBatch batch{};
        batch.textureIndex         = kv.first;
        batch.reflectionProbeIndex = camProbe;
        batch.firstIndex           = static_cast<uint32_t>(out.indices.size());
        batch.indexCount           = static_cast<uint32_t>(kv.second.size());
        out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
        out.batches.push_back(batch);
    }
    out.worldBatchCount = static_cast<uint32_t>(out.batches.size());

    // Emit authentic bullet tracers, muzzle flashes, sparks, zombie blood & explosions on alpha-blended fxPipeline_
    {
        std::unordered_map<uint32_t, std::vector<uint32_t>> fxBuckets;
        fxBuckets.reserve(8);
        UpdateAndEmitBulletFxLocked(cameraPos, out.vertices, fxBuckets);
        // Android approximation of the tagged marker and short sun rays.
        // Orient the vertical plane toward the camera while keeping world Z up.
        for (int i = 1; i < entityCount; ++i) {
            if (chestFx[i] == ChestFx::None || !g_entities[i].r.inuse ||
                (g_entities[i].s.lerp.eFlags & 0x20u)) continue;
            const auto* pos = g_entities[i].r.currentOrigin;
            const float dx = cameraPos[0]-pos[0], dy = cameraPos[1]-pos[1];
            const float length = std::sqrt(dx*dx + dy*dy);
            if (length < 0.01f || out.vertices.size()+4 > kMaxSkinnedVertsPerFrame) continue;
            const bool open = chestFx[i] == ChestFx::Open;
            const float halfHeight = open ? 38.0f : 1100.0f;
            const float center[3] = {pos[0], pos[1], pos[2]+halfHeight+(open ? 14 : 32)};
            const float right[3] = {-dy/length, dx/length, 0}, up[3] = {0,0,1};
            const float warm[3] = {4.8f,3.3f,1.05f}, cool[3] = {0.65f,1.55f,3.2f};
            const size_t first = out.vertices.size();
            EmitBillboardQuad(out.vertices, fxBuckets[0], center, right, up,
                              open ? 40.0f : 20.0f, halfHeight, open ? warm : cool);
            for (size_t j = first; j < first+4; ++j) out.vertices[j].lmUv[0] = open ? -4.0f : -5.0f;
        }
        for (auto& kv : fxBuckets) {
            if (kv.second.empty()) continue;
            if (out.indices.size() + kv.second.size() > kMaxSkinnedIndicesPerFrame) break;
            bo1::DrawBatch batch{};
            batch.textureIndex = kv.first;
            batch.firstIndex   = static_cast<uint32_t>(out.indices.size());
            batch.indexCount   = static_cast<uint32_t>(kv.second.size());
            out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
            out.batches.push_back(batch);
        }
        out.fxBatchCount = static_cast<uint32_t>(out.batches.size()) - out.worldBatchCount;
    }

    // Authentic 1st-person viewmodel (hidden in 3rd-person mode so you see your full body!)
    if (!thirdPerson) {
        std::unordered_map<uint64_t, std::vector<uint32_t>> vmBuckets;
        vmBuckets.reserve(8);
        AppendSkinnedViewmodelLocked(cameraPos, dtSec, out, vmBuckets);
        for (auto& kv : vmBuckets) {
            if (kv.second.empty()) continue;
            if (out.indices.size() + kv.second.size() > kMaxSkinnedIndicesPerFrame) break;
            bo1::DrawBatch batch{};
            batch.textureIndex = static_cast<uint32_t>(kv.first);
            batch.renderMode = (kv.first >> 32) ? bo1::MaterialRenderMode::AlphaTest : bo1::MaterialRenderMode::Opaque;
            batch.reflectionProbeIndex = camProbe;
            batch.firstIndex           = static_cast<uint32_t>(out.indices.size());
            batch.indexCount           = static_cast<uint32_t>(kv.second.size());
            out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
            out.batches.push_back(batch);
        }
    }

    out.skinnedVerts = static_cast<int>(out.vertices.size());
    out.skinnedTris  = static_cast<int>(out.indices.size() / 3u);

    // Fase 3: Recolectar luces dinamicas (muzzle flash, maquinas de perks, Mystery Box) + ComPrimaryLight reales!
    out.lights = bo1::GpuLightBlock{};
    auto addOmniLight = [&](const float pos[3], float radius, float r, float g, float b, float intensity) {
        if (out.lights.lightCount >= bo1::kMaxGpuLights) return;
        const float dx = pos[0] - cameraPos[0];
        const float dy = pos[1] - cameraPos[1];
        const float dz = pos[2] - cameraPos[2];
        if (dx*dx + dy*dy + dz*dz > (radius + 950.0f) * (radius + 950.0f)) return;
        bo1::GpuLight& gl = out.lights.lights[out.lights.lightCount++];
        gl.posRadius[0]   = pos[0];
        gl.posRadius[1]   = pos[1];
        gl.posRadius[2]   = pos[2];
        gl.posRadius[3]   = radius;
        gl.colorInt[0]    = r;
        gl.colorInt[1]    = g;
        gl.colorInt[2]    = b;
        gl.colorInt[3]    = intensity;
        gl.dirCosOuter[0] = 0.0f; gl.dirCosOuter[1] = 0.0f; gl.dirCosOuter[2] = -1.0f;
        gl.dirCosOuter[3] = -2.0f; // OMNI
        gl.spotParams[0]  = -2.0f;
        gl.spotParams[1]  = 1.0f;
    };

    // 1. Live FX dynamic lights (muzzle flash / explosions)
    for (const auto& pt : g_activeParticles) {
        const int elapsed = level.time - pt.startTimeMs;
        if (elapsed < 0 || pt.durationMs <= 0 || elapsed >= pt.durationMs) continue;
        if (pt.color[0] > 1.8f && pt.size >= 4.0f) {
            const float fade = 1.0f - static_cast<float>(elapsed) / static_cast<float>(pt.durationMs);
            addOmniLight(pt.pos, 240.0f, 1.0f, 0.72f, 0.35f, 3.2f * fade);
            if (out.lights.lightCount >= 2u) break;
        }
    }

    // Reserve a nearby box light before the perk-machine budget fills up.
    for (int e = 1; e < entityCount; ++e) {
        const auto& ent = g_entities[e];
        if (!ent.r.inuse || !ent.model || ent.s.eType != ET_SCRIPTMOVER ||
            (ent.s.lerp.eFlags & 0x20u)) continue;
        const char* name = SL_ConvertToString(G_ModelName(ent.model), SCRIPTINSTANCE_SERVER);
        if (!name || std::strstr(name, "_lid") ||
            (!std::strstr(name, "treasure_box") && !std::strstr(name, "magic_box") &&
             !std::strstr(name, "treasure_chest"))) continue;
        const auto* pos = ent.r.currentOrigin;
        bool open = (ent.s.lerp.eFlags2 & (1u << 15)) != 0;
        for (int j = 1; !open && j < entityCount; ++j) {
            if (chestFx[j] != ChestFx::Open || !g_entities[j].r.inuse) continue;
            const auto* fx = g_entities[j].r.currentOrigin;
            open = std::fabs(pos[0]-fx[0]) < 32 && std::fabs(pos[1]-fx[1]) < 32 &&
                   std::fabs(pos[2]-fx[2]) < 48;
        }
        const float lp[3] = {pos[0],pos[1],pos[2]+34};
        addOmniLight(lp, open ? 220.0f : 125.0f, 1.0f, 0.78f, 0.32f, open ? 3.4f : 1.2f);
    }

    // 2. Live perk machine lights (Quick Revive cyan, Jugg red, Speed green, etc.)
    const int maxEntsLight = std::min(level.num_entities, 1024);
    for (int e = 1; e < maxEntsLight && out.lights.lightCount < 6u; ++e) {
        const gentity_s* ent = &level.gentities[e];
        if (!ent->r.inuse || !ent->r.linked || ent->model == 0) continue;
        const char* mname = SL_ConvertToString(G_ModelName(ent->model), SCRIPTINSTANCE_SERVER);
        if (!mname || !mname[0]) continue;
        float lp[3] = { ent->r.currentOrigin[0], ent->r.currentOrigin[1], ent->r.currentOrigin[2] + 74.0f };
        if (std::strstr(mname, "vending_revive_on") != nullptr) {
            addOmniLight(lp, 195.0f, 0.14f, 0.78f, 1.0f, 2.4f);
        } else if (std::strstr(mname, "vending_jugg_on") != nullptr) {
            addOmniLight(lp, 185.0f, 1.0f, 0.16f, 0.10f, 2.0f);
        } else if (std::strstr(mname, "vending_sleight_on") != nullptr) {
            addOmniLight(lp, 185.0f, 0.18f, 0.95f, 0.28f, 2.0f);
        } else if (std::strstr(mname, "vending_doubletap_on") != nullptr) {
            addOmniLight(lp, 185.0f, 1.0f, 0.65f, 0.15f, 2.0f);
        } else if (std::strstr(mname, "packapunch") != nullptr) {
            addOmniLight(lp, 220.0f, 0.35f, 0.68f, 1.0f, 2.2f);
        }
    }

    // 3. Nearest authentic BO1 ComPrimaryLight omni/spot lights from ::comWorld (wall sconces, stage lamps, etc.)
    bo1::GatherNearestPrimaryLights(cameraPos, out.lights);
}

int ReadServerRoundNumberLocked() {
    const unsigned int levelId = gScrVarPub[SCRIPTINSTANCE_SERVER].levelId;
    if (!levelId) return 0;
    const unsigned int fieldStr = SL_FindString("round_number", SCRIPTINSTANCE_SERVER);
    if (!fieldStr) return 0;
    const unsigned int varId = FindVariable(SCRIPTINSTANCE_SERVER, levelId, fieldStr);
    if (!varId) return 0;
    VariableValue val = Scr_EvalVariable(SCRIPTINSTANCE_SERVER, varId);
    int roundNum = 0;
    if (val.type == VAR_INTEGER) roundNum = val.u.intValue;
    else if (val.type == VAR_FLOAT) roundNum = static_cast<int>(val.u.floatValue);
    RemoveRefToValue(SCRIPTINSTANCE_SERVER, val.type, val.u);
    return roundNum;
}

static const gentity_s* ThrowbackHintEntity(const playerState_s& ps) {
    const unsigned index = ps.cursorHintEntIndex;
    if (!ps.cursorHint || ps.throwBackGrenadeTimeLeft <= 0 || index >= 1024) return nullptr;
    const auto& ent = g_entities[index];
    return ent.r.inuse && ent.s.eType == ET_MISSILE ? &ent : nullptr;
}

void ReadServerCursorHintLocked(char* outBuf, size_t outSize) {
    if (!outBuf || outSize == 0) return;
    outBuf[0] = '\0';
    if (!g_entities[0].client) return;
    const playerState_s& ps = g_entities[0].client->ps;
    if (ThrowbackHintEntity(ps)) {
        std::snprintf(outBuf, outSize, "[FRAG] Throw back grenade");
        return;
    }
    if (ps.cursorHint == 0 || ps.cursorHintString < 0) return;

    const unsigned int csConst = SV_GetConfigstringConst(static_cast<unsigned int>(ps.cursorHintString + 419));
    if (!csConst) return;
    const char* rawStr = SL_ConvertToString(csConst, SCRIPTINSTANCE_SERVER);
    if (!rawStr || !rawStr[0]) return;

    const char* localized = SEH_LocalizeTextMessage(rawStr, "Hint String", LOCMSG_SAFE);
    const char* src = (localized && localized[0]) ? localized : rawStr;

    // Replace &&1 placeholder with [USAR] and strip Quake color codes (^0..^9)
    size_t dstPos = 0;
    for (size_t i = 0; src[i] && dstPos + 1 < outSize; ) {
        if (src[i] == '^' && src[i + 1] >= '0' && src[i + 1] <= '9') {
            i += 2;
            continue;
        }
        if (src[i] == '&' && src[i + 1] == '&' && src[i + 2] == '1') {
            const char* tag = "[USE]";
            for (size_t k = 0; tag[k] && dstPos + 1 < outSize; ++k) outBuf[dstPos++] = tag[k];
            i += 3;
            continue;
        }
        outBuf[dstPos++] = src[i++];
    }
    outBuf[dstPos] = '\0';
}

int ReadServerHudElemsLocked(RealPlayerView::ServerHudElem* outElems, int maxElems) {
    if (!outElems || maxElems <= 0 || !g_entities[0].client) return 0;
    const playerState_s& ps = g_entities[0].client->ps;
    const int timeNow = level.time;
    const bool playerDead = (g_entities[0].health <= 0 || g_entities[0].client->sess.sessionState != SESS_STATE_PLAYING);

    auto stripColorCodes = [](const char* src, char* dst, size_t dstSize) {
        if (!dst || dstSize == 0) return;
        size_t p = 0;
        for (size_t i = 0; src && src[i] && p + 1 < dstSize; ) {
            if (src[i] == '^' && src[i + 1] >= '0' && src[i + 1] <= '9') {
                i += 2;
                continue;
            }
            dst[p++] = src[i++];
        }
        dst[p] = '\0';
    };

    auto evalFrac = [&](int startTime, int duration) -> float {
        if (duration <= 0) return 1.0f;
        const int dt = timeNow - startTime;
        if (dt <= 0) return 0.0f;
        if (dt < duration) return static_cast<float>(dt) / static_cast<float>(duration);
        return 1.0f;
    };

    int count = 0;
    static std::unordered_map<std::string, bool> s_loggedHudMats;

    auto processArray = [&](const hudelem_s* arr, size_t arrLen) {
        for (size_t i = 0; i < arrLen && count < maxElems; ++i) {
            const hudelem_s& e = arr[i];
            if (e.type == 0 || e.type == 15) continue; // HE_TYPE_FREE / HE_TYPE_WAYPOINT (3D)
            if (playerDead && (e.flags & 0x2u) != 0) continue; // hideWhenDead

            // Fade interpolation (exact BO1 fadeStartTime / fadeTime)
            const float fadeFrac = evalFrac(e.fadeStartTime, static_cast<int>(e.fadeTime));
            const auto lerpU8 = [fadeFrac](uint8_t a, uint8_t b) -> uint8_t {
                float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * fadeFrac;
                return static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
            };
            const uint8_t cr = lerpU8(e.fromColor.r, e.color.r);
            const uint8_t cg = lerpU8(e.fromColor.g, e.color.g);
            const uint8_t cb = lerpU8(e.fromColor.b, e.color.b);
            const uint8_t ca = lerpU8(e.fromColor.a, e.color.a);
            if (ca < 2) continue;

            // Movement interpolation
            const float moveFrac = evalFrac(e.moveStartTime, static_cast<int>(e.moveTime));
            const float curX = e.fromX + (e.x - e.fromX) * moveFrac;
            const float curY = e.fromY + (e.y - e.fromY) * moveFrac;

            // Scale interpolation
            const float scaleFrac = evalFrac(e.scaleStartTime, static_cast<int>(e.scaleTime));
            const float curW = static_cast<float>(e.fromWidth)  + (static_cast<float>(e.width)  - static_cast<float>(e.fromWidth))  * scaleFrac;
            const float curH = static_cast<float>(e.fromHeight) + (static_cast<float>(e.height) - static_cast<float>(e.fromHeight)) * scaleFrac;

            RealPlayerView::ServerHudElem dst{};
            dst.type        = e.type;
            dst.alignOrg    = e.alignOrg;
            dst.alignScreen = e.alignScreen;
            dst.r = cr; dst.g = cg; dst.b = cb; dst.a = ca;
            dst.x = curX; dst.y = curY;
            dst.width = curW; dst.height = curH;
            dst.fontScale = (e.fontScale > 0.01f) ? e.fontScale : 1.0f;
            dst.sort = e.sort;

            if (e.type == 8 /* HE_TYPE_MATERIAL */) {
                if (e.materialIndex == 0 || curW <= 0.5f || curH <= 0.5f) continue;
                const unsigned int cs = SV_GetConfigstringConst(2580u + static_cast<unsigned int>(e.materialIndex));
                if (!cs) continue;
                const char* matName = SL_ConvertToString(cs, SCRIPTINSTANCE_SERVER);
                if (!matName || !matName[0]) continue;
                std::snprintf(dst.material, sizeof(dst.material), "%s", matName);
                if (s_loggedHudMats.find(matName) == s_loggedHudMats.end()) {
                    s_loggedHudMats[matName] = true;
                    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
                        "[HUDELEM MAT] '%s' pos=(%.1f,%.1f) sz=(%.0fx%.0f) alignOrg=0x%02x alignScr=0x%02x rgba=(%u,%u,%u,%u) sort=%.1f",
                        matName, curX, curY, curW, curH,
                        unsigned(e.alignOrg), unsigned(e.alignScreen),
                        unsigned(cr), unsigned(cg), unsigned(cb), unsigned(ca), e.sort);
                }
                outElems[count++] = dst;
            } else if (e.type == 1 /* HE_TYPE_TEXT */ || e.type == 2 /* HE_TYPE_VALUE */) {
                char labelBuf[128] = "";
                char textBuf[128]  = "";
                if (e.label > 0) {
                    const unsigned int cs = SV_GetConfigstringConst(515u + static_cast<unsigned int>(e.label));
                    const char* raw = cs ? SL_ConvertToString(cs, SCRIPTINSTANCE_SERVER) : nullptr;
                    if (raw && raw[0]) {
                        const char* loc = SEH_LocalizeTextMessage(raw, "Hud Elem", LOCMSG_SAFE);
                        stripColorCodes((loc && loc[0]) ? loc : raw, labelBuf, sizeof(labelBuf));
                        // SCRIPT_PLUS / SCRIPT_MINUS viven en en_common.ff (no cargado); en BO1 equivalen a "+" y "-"
                        if (std::strcmp(labelBuf, "SCRIPT_PLUS") == 0 || std::strcmp(labelBuf, "&SCRIPT_PLUS") == 0) {
                            std::snprintf(labelBuf, sizeof(labelBuf), "+");
                        } else if (std::strcmp(labelBuf, "SCRIPT_MINUS") == 0 || std::strcmp(labelBuf, "&SCRIPT_MINUS") == 0) {
                            std::snprintf(labelBuf, sizeof(labelBuf), "-");
                        }
                    }
                }
                if (e.type == 1 && e.text > 0) {
                    const unsigned int cs = SV_GetConfigstringConst(515u + static_cast<unsigned int>(e.text));
                    const char* raw = cs ? SL_ConvertToString(cs, SCRIPTINSTANCE_SERVER) : nullptr;
                    if (raw && raw[0]) {
                        const char* loc = SEH_LocalizeTextMessage(raw, "Hud Elem", LOCMSG_SAFE);
                        stripColorCodes((loc && loc[0]) ? loc : raw, textBuf, sizeof(textBuf));
                    }
                } else if (e.type == 2) {
                    if (std::fabs(e.value - std::round(e.value)) < 0.001f) {
                        std::snprintf(textBuf, sizeof(textBuf), "%d", static_cast<int>(std::round(e.value)));
                    } else {
                        std::snprintf(textBuf, sizeof(textBuf), "%.1f", e.value);
                    }
                }
                // Consolidate label (with optional &&1) + text
                if (labelBuf[0]) {
                    const char* ph = std::strstr(labelBuf, "&&1");
                    if (ph) {
                        const size_t pre = static_cast<size_t>(ph - labelBuf);
                        std::snprintf(dst.text, sizeof(dst.text), "%.*s%s%s",
                                      static_cast<int>(pre), labelBuf, textBuf, ph + 3);
                    } else {
                        std::snprintf(dst.text, sizeof(dst.text), "%s%s", labelBuf, textBuf);
                    }
                } else {
                    std::snprintf(dst.text, sizeof(dst.text), "%s", textBuf);
                }
                if (!dst.text[0]) continue;
                outElems[count++] = dst;
            }
        }
    };

    processArray(ps.hud.archival, sizeof(ps.hud.archival) / sizeof(ps.hud.archival[0]));
    processArray(ps.hud.current,  sizeof(ps.hud.current)  / sizeof(ps.hud.current[0]));

    // Authentic BO1 Zombies Points HUD: CG_SP_OwnerDraw_MiniScoreboard -> CG_DrawCompetitiveModeScores
    // -> CG_DrawPlayerScoreBar (engine/cgame/cg_sp_hud.cpp:81-352)
    if (count + 2 <= maxElems && !playerDead) {
        rectDef_s rect{};
        ResolveOwnerDraw288RectLocked(rect);

        const dvar_s* dItemH    = Dvar_FindVar("cg_scoreboardItemHeight");
        const dvar_s* dZomColor = Dvar_FindVar("cg_ScoresColor_Zombie");
        const dvar_s* dZomAlpha = Dvar_FindVar("cg_ScoresColor_TransparencyZombie");
        const int itemH         = dItemH ? dItemH->current.integer : 18;
        const float zomAlpha    = dZomAlpha ? dZomAlpha->current.value : 0.8f;

        // Exact CG_DrawCompetitiveModeScores / CG_DrawPlayerScoreBar math for local player (client 0)
        const bool isLocal    = true;
        const float rowHeight = static_cast<float>(itemH) - (isLocal ? 0.0f : 3.0f) + 9.0f;
        const float barY      = rect.y - (9.0f + (isLocal ? 3.0f : 0.0f));
        const uint8_t alignScr = static_cast<uint8_t>(((rect.horzAlign & 0xFu) << 4) | (rect.vertAlign & 0xFu));

        float barCol[4] = { 0.21f, 0.0f, 0.0f, 1.0f };
        if (dZomColor) Dvar_GetUnpackedColor(dZomColor, barCol);
        barCol[0] = std::min(1.0f, std::max(0.0f, barCol[0] + (isLocal ? 0.05f : 0.0f)));
        barCol[3] = std::min(1.0f, std::max(0.0f, zomAlpha * (isLocal ? 2.0f : 0.8f)));

        float txtCol[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        Dvar_GetUnpackedColorByName("cg_ScoresColor_Gamertag_0", txtCol);
        // Before GSC sets cg_ScoresColor_Gamertag_0 (or if left at 0,0,0 default), keep score legible in white
        if (txtCol[0] <= 0.01f && txtCol[1] <= 0.01f && txtCol[2] <= 0.01f) {
            txtCol[0] = 0.95f; txtCol[1] = 0.95f; txtCol[2] = 0.95f;
        }
        txtCol[3] = 1.0f;

        auto toU8 = [](float v) -> uint8_t {
            return static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v * 255.0f + 0.5f)));
        };

        // 1. Background bar: Material "scorebar_zom_1"
        RealPlayerView::ServerHudElem barElem{};
        barElem.type        = 8; // HE_TYPE_MATERIAL
        barElem.alignOrg    = 0; // top-left
        barElem.alignScreen = alignScr;
        barElem.r           = toU8(barCol[0]);
        barElem.g           = toU8(barCol[1]);
        barElem.b           = toU8(barCol[2]);
        barElem.a           = toU8(barCol[3]);
        barElem.x           = rect.x;
        barElem.y           = barY;
        barElem.width       = (rect.w > 1.0f) ? rect.w : 100.0f;
        barElem.height      = rowHeight;
        barElem.sort        = -10.0f;
        std::snprintf(barElem.material, sizeof(barElem.material), "%s", "scorebar_zom_1");
        outElems[count++] = barElem;

        // 2. Rolling score value (CG_ScoreBarColumnValue)
        const int realScore  = g_entities[0].client->sess.cs.score.score;
        const int shownScore = CG_ScoreBarColumnValue_Port(0, realScore);
        RealPlayerView::ServerHudElem txtElem{};
        txtElem.type        = 1; // HE_TYPE_TEXT
        txtElem.alignOrg    = 1; // alignX=0 (left), alignY=1 (middle)
        txtElem.alignScreen = alignScr;
        txtElem.r           = toU8(txtCol[0]);
        txtElem.g           = toU8(txtCol[1]);
        txtElem.b           = toU8(txtCol[2]);
        txtElem.a           = toU8(txtCol[3]);
        txtElem.x           = rect.x + 5.0f;
        txtElem.y           = barY + rowHeight * 0.5f;
        txtElem.fontScale   = 1.25f;
        txtElem.sort        = -9.0f;
        std::snprintf(txtElem.text, sizeof(txtElem.text), "%i", shownScore);
        outElems[count++] = txtElem;
    }

    // Authentic BO1 Dynamic Crosshair Reticle: CG_DrawCrosshair -> CG_DrawReticleCenter + CG_DrawReticleSides
    // + CG_CalcReticleSpread (engine/cgame/cg_draw_reticles.cpp:1257-1460)
    if (!playerDead && ps.weapon != 0 && ps.fWeaponPosFrac < 0.98f && count + 5 <= maxElems) {
        const unsigned int wIdx = BG_GetViewmodelWeaponIndex(&ps);
        const WeaponDef* wd = wIdx ? BG_GetWeaponDef(wIdx) : nullptr;
        const bool isSprinting = (ps.weaponstate == WEAPON_SPRINT_RAISE ||
                                  ps.weaponstate == WEAPON_SPRINT_LOOP ||
                                  ps.weaponstate == WEAPON_SPRINT_DROP);
        if (wd && !isSprinting && wd->inventoryType != WEAPINVENTORY_ITEM) {
            const float reticleAlpha = std::max(0.0f, std::min(1.0f, (1.0f - ps.fWeaponPosFrac) * 0.85f));
            const uint8_t alphaU8 = static_cast<uint8_t>(reticleAlpha * 255.0f + 0.5f);
            constexpr uint8_t kCenterAlignScr = (2u << 4) | 2u; // HORZ_CENTER | VERT_MIDDLE
            constexpr uint8_t kCenterAlignOrg = (1u << 2) | 1u; // alignX=CENTER, alignY=MIDDLE

            if (alphaU8 >= 3) {
                if (wd->reticleCenter && wd->reticleCenter->info.name && wd->reticleCenter->info.name[0] &&
                    wd->iReticleCenterSize > 0 && count < maxElems) {
                    const float sz = static_cast<float>(wd->iReticleCenterSize);
                    RealPlayerView::ServerHudElem ce{};
                    ce.type        = 8;
                    ce.alignOrg    = kCenterAlignOrg;
                    ce.alignScreen = kCenterAlignScr;
                    ce.r = 255; ce.g = 255; ce.b = 255; ce.a = alphaU8;
                    ce.x = 0.0f; ce.y = 0.0f;
                    ce.width = sz; ce.height = sz;
                    ce.sort = -8.0f;
                    std::snprintf(ce.material, sizeof(ce.material), "%s", wd->reticleCenter->info.name);
                    outElems[count++] = ce;
                }
                if (wd->reticleSide && wd->reticleSide->info.name && wd->reticleSide->info.name[0] &&
                    wd->iReticleSideSize > 0 && count + 4 <= maxElems) {
                    float minSpread = 0.0f, maxSpread = 0.0f;
                    BG_GetSpreadForWeapon(&ps, wd, &minSpread, &maxSpread);
                    const float spreadDeg = (maxSpread - minSpread) * (ps.aimSpreadScale / 255.0f) + minSpread;
                    const float fovYDeg   = 65.0f - 16.0f * std::max(0.0f, std::min(1.0f, ps.fWeaponPosFrac));
                    const float tanHalf   = std::tan(fovYDeg * 0.5f * 0.017453292f);
                    float scale = (tanHalf > 0.001f)
                                      ? ((240.0f * std::tan(spreadDeg * 0.017453292f)) / tanHalf)
                                      : static_cast<float>(wd->iReticleMinOfs);
                    if (static_cast<float>(wd->iReticleMinOfs) > scale) {
                        scale = static_cast<float>(wd->iReticleMinOfs);
                    }
                    const float sz  = static_cast<float>(wd->iReticleSideSize);
                    const float ofs = std::max(2.0f, scale - wd->fHipReticleSidePos * sz) + sz * 0.5f;
                    const float dx[4]  = {  0.0f,  ofs, 0.0f, -ofs };
                    const float dy[4]  = { -ofs,  0.0f,  ofs,  0.0f };
                    const float rot[4] = {  0.0f, 90.0f, 180.0f, 270.0f };
                    for (int side = 0; side < 4; ++side) {
                        RealPlayerView::ServerHudElem se{};
                        se.type        = 8;
                        se.alignOrg    = kCenterAlignOrg;
                        se.alignScreen = kCenterAlignScr;
                        se.r = 255; se.g = 255; se.b = 255; se.a = alphaU8;
                        se.x = dx[side]; se.y = dy[side];
                        se.width = sz; se.height = sz;
                        se.rotation = rot[side];
                        se.sort = -8.0f;
                        std::snprintf(se.material, sizeof(se.material), "%s", wd->reticleSide->info.name);
                        outElems[count++] = se;
                    }
                }
            }
        }
    }

    // Authentic BO1 Weapon Name, Ammo Clip/Stock & Offhand Grenade HUD
    // (engine/cgame_mp/cg_newDraw_mp.cpp: CG_DrawPlayerWeaponName, CG_DrawPlayerWeaponAmmoClip,
    //  CG_DrawPlayerWeaponAmmoStock, CG_DrawOffHandIcon, CG_DrawOffHandAmmo)
    const dvar_s* dAmmoHide = Dvar_FindVar("ammoCounterHide");
    const bool ammoHidden   = dAmmoHide && dAmmoHide->current.integer != 0;
    if (!playerDead && !ammoHidden && ps.weapon != 0 && count + 5 <= maxElems) {
        const WeaponVariantDef* wvd = BG_GetWeaponVariantDef(ps.weapon);
        const WeaponDef* wd         = BG_GetWeaponDef(ps.weapon);
        if (wvd && wd && wd->inventoryType != WEAPINVENTORY_ITEM) {
            constexpr uint8_t kWeapAlignScr = (10u << 4) | 10u; // HORZ_RIGHT_SAFEAREA | VERT_BOTTOM_SAFEAREA
            constexpr uint8_t kRightTopOrg  = (2u << 2) | 0u;   // alignX=RIGHT, alignY=TOP

            // 1. Weapon display name (localized via SEH_LocalizeTextMessage)
            const char* dispRaw = (wvd->szDisplayName && wvd->szDisplayName[0])
                                      ? wvd->szDisplayName
                                      : (wvd->szInternalName ? wvd->szInternalName : "");
            const char* dispLoc = dispRaw[0] ? SEH_LocalizeTextMessage(dispRaw, "Weapon Name", LOCMSG_SAFE) : "";
            const char* nameOut = (dispLoc && dispLoc[0]) ? dispLoc : dispRaw;
            if (nameOut && nameOut[0] && count < maxElems) {
                RealPlayerView::ServerHudElem wn{};
                wn.type        = 1;
                wn.alignOrg    = kRightTopOrg;
                wn.alignScreen = kWeapAlignScr;
                wn.r = 224; wn.g = 228; wn.b = 235; wn.a = 235;
                wn.x = -8.0f; wn.y = -178.0f;
                wn.fontScale = 1.0f;
                wn.sort = -7.0f;
                stripColorCodes(nameOut, wn.text, sizeof(wn.text));
                outElems[count++] = wn;
            }

            // 2. Clip + Stock ammo with authentic BO1 low-ammo warning color
            const int clip    = BG_GetAmmoInClip(&ps, ps.weapon);
            const int stock   = BG_GetTotalAmmoReserve(&ps, ps.weapon);
            const int clipMax = BG_GetClipSize(ps.weapon);
            const bool lowClip = (clip == 0) || (clipMax > 0 && clip <= std::max(1, clipMax / 4));
            if (count < maxElems) {
                RealPlayerView::ServerHudElem ac{};
                ac.type        = 1;
                ac.alignOrg    = kRightTopOrg;
                ac.alignScreen = kWeapAlignScr;
                ac.r = 255; ac.g = lowClip ? 68 : 255; ac.b = lowClip ? 68 : 255; ac.a = 255;
                ac.x = -50.0f; ac.y = -160.0f;
                ac.fontScale = 1.65f;
                ac.sort = -7.0f;
                std::snprintf(ac.text, sizeof(ac.text), "%d", clip);
                outElems[count++] = ac;
            }
            if (count < maxElems) {
                RealPlayerView::ServerHudElem as{};
                as.type        = 1;
                as.alignOrg    = kRightTopOrg;
                as.alignScreen = kWeapAlignScr;
                as.r = 255; as.g = (stock == 0) ? 68 : 210; as.b = (stock == 0) ? 68 : 210; as.a = 235;
                as.x = -8.0f; as.y = -156.0f;
                as.fontScale = 1.15f;
                as.sort = -7.0f;
                std::snprintf(as.text, sizeof(as.text), "/ %d", stock);
                outElems[count++] = as;
            }

            // 3. Offhand lethal grenade authentic Material icon + count (CG_DrawOffHandIcon / CG_DrawOffHandAmmo)
            if (ps.offHandIndex > 0) {
                const int fragCount = BG_GetAmmoInClip(&ps, ps.offHandIndex) + BG_GetTotalAmmoReserve(&ps, ps.offHandIndex);
                const WeaponDef* offWd = BG_GetWeaponDef(ps.offHandIndex);
                if (offWd && offWd->hudIcon && offWd->hudIcon->info.name && offWd->hudIcon->info.name[0] && count < maxElems) {
                    RealPlayerView::ServerHudElem gi{};
                    gi.type        = 8;
                    gi.alignOrg    = kRightTopOrg;
                    gi.alignScreen = kWeapAlignScr;
                    gi.r = 255; gi.g = 255; gi.b = 255; gi.a = (fragCount > 0) ? 235 : 90;
                    gi.x = -112.0f; gi.y = -160.0f;
                    gi.width = 18.0f; gi.height = 18.0f;
                    gi.sort = -7.0f;
                    std::snprintf(gi.material, sizeof(gi.material), "%s", offWd->hudIcon->info.name);
                    outElems[count++] = gi;
                }
                if (count < maxElems) {
                    RealPlayerView::ServerHudElem gc{};
                    gc.type        = 1;
                    gc.alignOrg    = kRightTopOrg;
                    gc.alignScreen = kWeapAlignScr;
                    gc.r = 255; gc.g = (fragCount > 0) ? 235 : 100; gc.b = (fragCount > 0) ? 200 : 100; gc.a = 240;
                    gc.x = -96.0f; gc.y = -157.0f;
                    gc.fontScale = 1.05f;
                    gc.sort = -7.0f;
                    std::snprintf(gc.text, sizeof(gc.text), "%d", fragCount);
                    outElems[count++] = gc;
                }
            }
        }
    }

    // Authentic BO1 Cursor Hint (engine/cgame_mp/cg_newDraw_mp.cpp: CG_DrawCursorhint)
    if (!playerDead && ps.cursorHint != 0 && count + 2 <= maxElems) {
        char hintBuf[128]{};
        ReadServerCursorHintLocked(hintBuf, sizeof(hintBuf));
        if (hintBuf[0]) {
            constexpr uint8_t kHintAlignScr = (2u << 4) | 3u; // HORZ_CENTER | VERT_BOTTOM
            constexpr uint8_t kCenterTopOrg = (1u << 2) | 0u; // alignX=CENTER, alignY=TOP
            RealPlayerView::ServerHudElem ht{};
            ht.type        = 1;
            ht.alignOrg    = kCenterTopOrg;
            ht.alignScreen = kHintAlignScr;
            ht.r = 255; ht.g = 245; ht.b = 210; ht.a = 245;
            ht.x = 0.0f; ht.y = -108.0f;
            ht.fontScale = 1.15f;
            ht.sort = -6.0f;
            std::snprintf(ht.text, sizeof(ht.text), "%s", hintBuf);
            outElems[count++] = ht;

            // Player_UpdateCursorHints encodes weapon indices starting at 7.
            const auto* grenade = ThrowbackHintEntity(ps);
            const unsigned hintIndex = grenade ? grenade->s.weapon
                : static_cast<unsigned>(ps.cursorHint - 7);
            if (hintIndex && hintIndex < BG_GetNumWeapons()) {
                const WeaponDef* hwd = BG_GetWeaponDef(hintIndex);
                if (hwd && hwd->hudIcon && hwd->hudIcon->info.name && hwd->hudIcon->info.name[0] && count < maxElems) {
                    RealPlayerView::ServerHudElem hi{};
                    hi.type        = 8;
                    hi.alignOrg    = kCenterTopOrg;
                    hi.alignScreen = kHintAlignScr;
                    hi.r = 255; hi.g = 255; hi.b = 255; hi.a = 230;
                    hi.x = 0.0f; hi.y = -88.0f;
                    hi.width = 48.0f; hi.height = 24.0f;
                    hi.sort = -6.0f;
                    std::snprintf(hi.material, sizeof(hi.material), "%s", hwd->hudIcon->info.name);
                    outElems[count++] = hi;
                }
            }
        }
    }

    // Authentic BO1 Zombies Scoreboard (engine/cgame/cg_sp_hud.cpp: CG_SP_DrawScoreboard + CG_SP_DrawClientScore)
    // Exact solo column table s_sbColumnsZombieSolo: Name (0.625), CGAME_SB_POINTS (0.125), CGAME_SB_KILLS (0.125), CGAME_SB_HEADSHOTS (0.125)
    if (g_showScoreboard && count + 12 <= maxElems) {
        constexpr uint8_t kSbAlignScr  = (2u << 4) | 2u; // HORZ_CENTER | VERT_MIDDLE
        constexpr uint8_t kCenterMid   = (1u << 2) | 1u;
        constexpr uint8_t kLeftMid     = (0u << 2) | 1u;
        constexpr float kSbW = 480.0f;
        constexpr float kSbH = 170.0f;
        constexpr float kListW = kSbW - 24.0f;
        constexpr float kLeftX = -kListW * 0.5f;

        // 1. Dark backdrop
        RealPlayerView::ServerHudElem bg{};
        bg.type = 8; bg.alignOrg = kCenterMid; bg.alignScreen = kSbAlignScr;
        bg.r = 10; bg.g = 10; bg.b = 12; bg.a = 198;
        bg.x = 0.0f; bg.y = 0.0f; bg.width = kSbW; bg.height = kSbH;
        bg.sort = 80.0f;
        std::snprintf(bg.material, sizeof(bg.material), "black");
        outElems[count++] = bg;

        // 2. Title banner ("ROUND X")
        const int rnd = std::max(1, ReadServerRoundNumberLocked());
        RealPlayerView::ServerHudElem title{};
        title.type = 1; title.alignOrg = kLeftMid; title.alignScreen = kSbAlignScr;
        title.r = 220; title.g = 45; title.b = 45; title.a = 250;
        title.x = kLeftX; title.y = -58.0f; title.fontScale = 1.45f; title.sort = 81.0f;
        std::snprintf(title.text, sizeof(title.text), "ZOMBIES  -  ROUND %d", rnd);
        outElems[count++] = title;

        // 3. Column headers (authentic localized keys from cg_sp_hud.cpp:363)
        const char* colKeys[3] = { "CGAME_SB_POINTS", "CGAME_SB_KILLS", "CGAME_SB_HEADSHOTS" };
        const char* colFb[3]   = { "POINTS", "KILLS", "HEADSHOTS" };
        const float colFrac[3] = { 0.625f + 0.0625f, 0.750f + 0.0625f, 0.875f + 0.0625f };
        for (int c = 0; c < 3 && count < maxElems; ++c) {
            const char* loc = SEH_LocalizeTextMessage(colKeys[c], "Scoreboard", LOCMSG_SAFE);
            const char* hdr = (loc && loc[0] && std::strcmp(loc, colKeys[c]) != 0) ? loc : colFb[c];
            RealPlayerView::ServerHudElem ch{};
            ch.type = 1; ch.alignOrg = kCenterMid; ch.alignScreen = kSbAlignScr;
            ch.r = 215; ch.g = 215; ch.b = 220; ch.a = 235;
            ch.x = kLeftX + kListW * colFrac[c]; ch.y = -24.0f;
            ch.fontScale = 0.95f; ch.sort = 81.0f;
            stripColorCodes(hdr, ch.text, sizeof(ch.text));
            outElems[count++] = ch;
        }

        // 4. Local player row bar (authentic scorebar_zom_long_1 + cg_ScoresColor_Zombie tint)
        const dvar_s* dZomColor = Dvar_FindVar("cg_ScoresColor_Zombie");
        float rowCol[4] = { 0.21f, 0.0f, 0.0f, 1.0f };
        if (dZomColor) Dvar_GetUnpackedColor(dZomColor, rowCol);
        RealPlayerView::ServerHudElem rowBar{};
        rowBar.type = 8; rowBar.alignOrg = kCenterMid; rowBar.alignScreen = kSbAlignScr;
        rowBar.r = static_cast<uint8_t>(std::min(255.0f, (rowCol[0] + 0.08f) * 255.0f));
        rowBar.g = static_cast<uint8_t>(std::min(255.0f, rowCol[1] * 255.0f));
        rowBar.b = static_cast<uint8_t>(std::min(255.0f, rowCol[2] * 255.0f));
        rowBar.a = 235;
        rowBar.x = 0.0f; rowBar.y = 4.0f; rowBar.width = kListW; rowBar.height = 24.0f;
        rowBar.sort = 81.0f;
        std::snprintf(rowBar.material, sizeof(rowBar.material), "scorebar_zom_long_1");
        outElems[count++] = rowBar;

        // 5. Player name + Score + Kills + Headshots
        const gclient_s* cl0 = g_entities[0].client;
        const char* playerName = (svs.clients && svs.clients[0].name[0]) ? svs.clients[0].name : "Player";
        RealPlayerView::ServerHudElem nm{};
        nm.type = 1; nm.alignOrg = kLeftMid; nm.alignScreen = kSbAlignScr;
        nm.r = 255; nm.g = 245; nm.b = 200; nm.a = 255;
        nm.x = kLeftX + 8.0f; nm.y = 4.0f; nm.fontScale = 1.1f; nm.sort = 82.0f;
        std::snprintf(nm.text, sizeof(nm.text), "%s", playerName);
        outElems[count++] = nm;

        const int vals[3] = {
            cl0->sess.cs.score.score,
            cl0->sess.cs.score.kills,
            cl0->sess.cs.score.assists // headshots/assists column
        };
        for (int c = 0; c < 3 && count < maxElems; ++c) {
            RealPlayerView::ServerHudElem cv{};
            cv.type = 1; cv.alignOrg = kCenterMid; cv.alignScreen = kSbAlignScr;
            cv.r = 255; cv.g = 255; cv.b = 255; cv.a = 255;
            cv.x = kLeftX + kListW * colFrac[c]; cv.y = 4.0f;
            cv.fontScale = 1.1f; cv.sort = 82.0f;
            std::snprintf(cv.text, sizeof(cv.text), "%d", vals[c]);
            outElems[count++] = cv;
        }
    }

    if (count > 1) {
        std::stable_sort(outElems, outElems + count,
            [](const RealPlayerView::ServerHudElem& a, const RealPlayerView::ServerHudElem& b) {
                return a.sort < b.sort;
            });
    }
    return count;
}

void SetLocalViewmodelHidden(bool hidden) {
    g_vmHidden = hidden;
}

void SetLocalScoreboardVisible(bool visible) {
    g_showScoreboard = visible;
}

void ResetScoreBarState() {
    std::memset(s_scoreBarShown, 0, sizeof(s_scoreBarShown));
    s_scoreBarRectResolved = false;
    s_scoreBarRectFound = false;
}

int SpawnClientFxLocked(const void* fxEffectDef, const float pos[3], const float dir[3], float repeatDelaySec) {
    const auto* fx = static_cast<const FxEffectDef*>(fxEffectDef);
    if (!fx || !pos) return 0;
    FxSpriteInfo sp = ResolveFxEffectSprite(fx);
    if (!sp.tex) sp = g_fxSprites.spark;
    if (!sp.tex) return 0;

    int durMs = 650;
    float sz = 10.0f;
    if (fx->elemDefs && (fx->elemDefCountOneShot + fx->elemDefCountLooping) > 0) {
        const FxElemDef& el = fx->elemDefs[0];
        if (el.lifeSpanMsec.base > 50 && el.lifeSpanMsec.base < 8000) {
            durMs = el.lifeSpanMsec.base;
        }
    }
    float col[3] = { 1.35f, 1.25f, 1.10f };
    if (fx->name) {
        if (std::strstr(fx->name, "fire") || std::strstr(fx->name, "flame") || std::strstr(fx->name, "ember")) {
            col[0] = 2.2f; col[1] = 1.15f; col[2] = 0.30f; sz = 14.0f;
        } else if (std::strstr(fx->name, "elec") || std::strstr(fx->name, "spark") || std::strstr(fx->name, "tele") || std::strstr(fx->name, "power")) {
            col[0] = 0.65f; col[1] = 1.45f; col[2] = 2.4f; sz = 12.0f;
        } else if (std::strstr(fx->name, "light") || std::strstr(fx->name, "glow") || std::strstr(fx->name, "perk")) {
            col[0] = 1.6f; col[1] = 1.5f; col[2] = 1.1f; sz = 11.0f;
        } else if (std::strstr(fx->name, "smoke") || std::strstr(fx->name, "mist") || std::strstr(fx->name, "fog")) {
            col[0] = 0.75f; col[1] = 0.78f; col[2] = 0.82f; sz = 22.0f;
        }
    }

    const int handle = g_nextClientFxHandle++;
    const int now = level.time;
    const float fxDir[3] = {
        dir ? dir[0] : 0.0f,
        dir ? dir[1] : 0.0f,
        dir ? dir[2] : 1.0f
    };

    if (repeatDelaySec > 0.0f) {
        if (g_loopedClientFx.size() < 64) {
            LoopedClientFx lfx{};
            lfx.handle = handle;
            lfx.fx = fx;
            lfx.tex = sp.tex;
            lfx.cols = sp.cols;
            lfx.rows = sp.rows;
            lfx.pos[0] = pos[0]; lfx.pos[1] = pos[1]; lfx.pos[2] = pos[2];
            lfx.dir[0] = fxDir[0]; lfx.dir[1] = fxDir[1]; lfx.dir[2] = fxDir[2];
            lfx.size = sz;
            lfx.color[0] = col[0]; lfx.color[1] = col[1]; lfx.color[2] = col[2];
            lfx.repeatMs = std::max(150, static_cast<int>(repeatDelaySec * 1000.0f));
            lfx.durationMs = std::max(durMs, lfx.repeatMs + 120);
            lfx.nextEmitMs = now;
            g_loopedClientFx.push_back(lfx);
        }
        return handle;
    }

    if (g_activeParticles.size() < 384) {
        ImpactParticleFx pt{};
        pt.pos[0] = pos[0]; pt.pos[1] = pos[1]; pt.pos[2] = pos[2];
        pt.vel[0] = fxDir[0] * 18.0f;
        pt.vel[1] = fxDir[1] * 18.0f;
        pt.vel[2] = fxDir[2] * 18.0f + 10.0f;
        pt.size = sz;
        pt.textureIndex = sp.tex;
        pt.atlasCols = sp.cols;
        pt.atlasRows = sp.rows;
        pt.color[0] = col[0]; pt.color[1] = col[1]; pt.color[2] = col[2];
        pt.startTimeMs = now;
        pt.durationMs  = durMs;
        pt.gravity     = false;
        g_activeParticles.push_back(pt);
    }
    return handle;
}

void StopClientFxLocked(int handle) {
    if (handle <= 0) return;
    for (size_t i = 0; i < g_loopedClientFx.size(); ++i) {
        if (g_loopedClientFx[i].handle == handle) {
            g_loopedClientFx[i] = g_loopedClientFx.back();
            g_loopedClientFx.pop_back();
            return;
        }
    }
}

void SetBoxDisplayFieldLocked(unsigned field) {
    boxDisplayField = field;
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "[BOX] client field=%u models=%zu",
                        field, BoxVariants(field).size());
}

void ResetClientFxLocked() {
    boxDisplayField = 0;
    spins.clear();
    std::fill_n(chestFx, 1024, ChestFx::None);
    g_loopedClientFx.clear();
    g_nextClientFxHandle = 1;
}

} // namespace bo1::engine
