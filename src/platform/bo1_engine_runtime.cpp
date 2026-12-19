// Puente de Fase 1 hacia el motor REAL de Call of Duty: Black Ops 1
// Conecta universal/ + xanim/ + qcommon/cm_trace.cpp + bgame/bg_pmove.cpp nativamente en Android

#include "platform/bo1_engine_runtime.h"

#include <universal/dvar.h>
#include <universal/com_math.h>
#include <qcommon/cm_load.h>
#include <qcommon/cm_load_obj.h>
#include <qcommon/cm_trace.h>
#include <qcommon/threads.h>
#include <qcommon/common.h>
#include <bgame/bg_local.h>
#include <bgame/bg_public.h>
#include <bgame/bg_misc.h>
#include <bgame/bg_pmove.h>
#include <bgame/bg_weapons.h>
#include <bgame/bg_weapons_def.h>
#include <cgame_mp/cg_predict_mp.h>
#include <xanim/xanim.h>
#include <xanim/dobj.h>

#include <android/log.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define ENG_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-ENG", __VA_ARGS__)
#define ENG_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-ENG", __VA_ARGS__)
#define ENG_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-ENG", __VA_ARGS__)

// g_traceThreadInfo viene directamente de engine/universal/q_shared.cpp!
extern TraceThreadInfo g_traceThreadInfo[15];
extern bgs_t level_bgs;
extern thread_local bgs_t* bgs;

namespace {

constexpr int kPmNormal = 0;
constexpr int kPmNoclip = 2;
constexpr int kMaskPlayerSolid = 0x02810011;

inline int AngleToShort(float deg) {
    return static_cast<int>(deg * (65536.0f / 360.0f)) & 0xFFFF;
}

bool g_phase1Initialized = false;
playerState_s g_ps{};
usercmd_s g_oldCmd{};
int g_serverTimeMs = 1000;
float g_spawnPos[3] = { 0.0f, 0.0f, 16.0f };
float g_spawnYawDeg = 0.0f;
bool g_cmReady = false;

void DoRealCapsuleTrace(trace_t* results, const float* start, const float* mins,
                        const float* maxs, const float* end, int contentMask,
                        col_context_t* context) {
    std::memset(results, 0, sizeof(trace_t));
    results->fraction = 1.0f;
    if (!g_cmReady || !cm.isInUse) return;
    col_context_t localCtx(contentMask);
    col_context_t* ctx = context ? context : &localCtx;
    CM_BoxTrace(results, start, end, mins, maxs, contentMask, ctx);
}

} // namespace

// =============================================================================
// Handlers reales llamados por pmoveHandlers[0/1] en bgame/bg_pmove.cpp
// =============================================================================
void __cdecl CG_TraceCapsule(trace_t* results, const float* start, const float* mins,
                             const float* maxs, const float* end, int /*passEntityNum*/,
                             int contentmask, col_context_t* context) {
    DoRealCapsuleTrace(results, start, mins, maxs, end, contentmask, context);
}

static void Unused_Phase1_G_TraceCapsule(trace_t* results, const float* start, const float* mins,
                            const float* maxs, const float* end, int /*passEntityNum*/,
                            int contentmask, col_context_t* context) {
    DoRealCapsuleTrace(results, start, mins, maxs, end, contentmask, context);
}

// G_PlayerEvent comes from libbo1_local_game.a
// G_GetEntityOriginAngles comes from libbo1_local_game.a
bool __cdecl CG_GetEntityOriginAngles(int /*localClientNum*/, int /*entityNum*/, float* /*origin*/, float* /*angles*/) { return false; }
// G_GetVehicleTypeString comes from libbo1_local_game.a
unsigned __int16 __cdecl CG_GetVehicleTypeString(int /*localClientNum*/, int /*entityNum*/) { return 0; }
// G_EntityLinkFromPMove comes from libbo1_local_game.a
// G_GetPlayerWeapon comes from libbo1_local_game.a
int __cdecl CG_GetPlayerWeapon(const playerState_s* ps, int /*localClientNum*/) { return ps ? ps->weapon : 0; }
void __cdecl G_SetVehDriverInputs(int /*localClientNum*/, int /*vehEntNum*/, usercmd_s* /*cmd*/) {}
void __cdecl CG_SetVehDriverInputs(int /*localClientNum*/, int /*vehEntNum*/, usercmd_s* /*cmd*/) {}
// G_IsEntWalkable comes from libbo1_local_game.a
bool __cdecl CG_IsEntWalkable(int /*localClientNum*/, int /*entityNum*/) { return false; }

extern void Bo1_RegisterPhase1ExternalDvars();
extern void __cdecl Pmove_1(pmove_t* pm);

static WeaponDef s_defaultWeapDef{};
static WeaponVariantDef s_defaultWeapVarDef{};

namespace bo1::engine {
void InitServerVm();

void InitPhase1Core() {
    if (g_phase1Initialized) return;
    Dvar_Init();
    Bo1_RegisterPhase1ExternalDvars();
    BG_RegisterDvars();
    InitServerVm();
    // Usar colision clasica CM_BoxTrace (modo 0) hasta portar GJK en Fase 2
    if (phys_player_collision_mode) {
        Dvar_SetInt(const_cast<dvar_s*>(phys_player_collision_mode), 0);
    }

    // Inicializar slot 0 ("none") para que BG_GetWeaponDef(0) dentro de bg_pmove.cpp nunca sea nullptr!
    std::memset(&s_defaultWeapDef, 0, sizeof(s_defaultWeapDef));
    std::memset(&s_defaultWeapVarDef, 0, sizeof(s_defaultWeapVarDef));
    s_defaultWeapDef.moveSpeedScale = 1.0f;
    s_defaultWeapDef.adsMoveSpeedScale = 1.0f;
    s_defaultWeapDef.sprintDurationScale = 1.0f;
    s_defaultWeapDef.fHipSpreadStandMin = 2.0f;
    s_defaultWeapVarDef.szInternalName = "none";
    s_defaultWeapVarDef.szDisplayName = "none";
    s_defaultWeapVarDef.weapDef = &s_defaultWeapDef;
    bg_weaponVariantDefs[0] = &s_defaultWeapVarDef;
    bg_lastParsedWeaponIndex = 0;

    g_phase1Initialized = true;
    ENG_LOGI("Fase 1 del motor BO1 inicializada (Dvar + BG_RegisterDvars + WeaponDef[0] + CM_BoxTrace + Pmove_1 real)");
}

void OnClipMapLoaded(const float spawnPos[3], float spawnYawRad) {
    InitPhase1Core();
    g_spawnPos[0] = spawnPos[0];
    g_spawnPos[1] = spawnPos[1];
    g_spawnPos[2] = spawnPos[2];
    g_spawnYawDeg = spawnYawRad * (180.0f / 3.14159265f);

    if (cm.name && cm.brushes && cm.numBrushes > 0) {
        if (!cm.box_brush) {
            CM_InitBoxHull();
        }
        CM_InitThreadData(THREAD_CONTEXT_MAIN);
        cm.isInUse = 1;
        g_cmReady = true;
        ENG_LOGI("clipMap_t real activo en ::cm: '%s' | brushes=%u | leafs=%u | nodes=%u | partitions=%d",
                 cm.name, static_cast<unsigned>(cm.numBrushes),
                 cm.numLeafs, cm.numNodes, cm.partitionCount);
    } else {
        g_cmReady = false;
        ENG_LOGW("OnClipMapLoaded: ::cm sin brushes validos");
    }

    ResetPlayerToSpawn();
}

void OnClipMapUnloaded() {
    g_cmReady = false;
    cm.isInUse = 0;
    std::memset(&cm, 0, sizeof(cm));
}

void ResetPlayerToSpawn() {
    std::memset(&g_ps, 0, sizeof(g_ps));
    std::memset(&g_oldCmd, 0, sizeof(g_oldCmd));
    g_serverTimeMs = 1000;

    g_ps.commandTime = g_serverTimeMs;
    g_ps.pm_type = kPmNormal;
    g_ps.origin[0] = g_spawnPos[0];
    g_ps.origin[1] = g_spawnPos[1];
    g_ps.origin[2] = g_spawnPos[2] + 8.0f;
    g_ps.viewangles[0] = 0.0f;
    g_ps.viewangles[1] = g_spawnYawDeg;
    g_ps.viewangles[2] = 0.0f;
    g_ps.gravity = 800;
    g_ps.speed = 190;
    g_ps.moveSpeedScaleMultiplier = 1.0f;
    g_ps.viewHeightTarget = 60;
    g_ps.viewHeightCurrent = 60.0f;
    g_ps.groundEntityNum = 1023;
    g_ps.clientNum = 0;

    if (g_cmReady && cm.isInUse) {
        const float mins[3] = { -15.0f, -15.0f, 0.0f };
        const float maxs[3] = {  15.0f,  15.0f, 70.0f };
        float start[3] = { g_ps.origin[0], g_ps.origin[1], g_ps.origin[2] + 16.0f };
        float end[3]   = { g_ps.origin[0], g_ps.origin[1], g_ps.origin[2] - 128.0f };
        trace_t tr{};
        col_context_t ctx(kMaskPlayerSolid);
        CM_BoxTrace(&tr, start, end, mins, maxs, kMaskPlayerSolid, &ctx);
        if (!tr.startsolid && tr.fraction < 1.0f) {
            g_ps.origin[2] = start[2] + (end[2] - start[2]) * tr.fraction + 0.5f;
        }
    }
}

void StepRealPmove(const PlayerControlInput& in, float dtSec, RealPlayerView& outView) {
    if (!g_phase1Initialized) InitPhase1Core();

    int dtMs = static_cast<int>(std::round(dtSec * 1000.0f));
    if (dtMs < 1) dtMs = 1;
    if (dtMs > 50) dtMs = 50;
    g_serverTimeMs += dtMs;

    g_ps.pm_type = (in.noclip || !g_cmReady) ? kPmNoclip : kPmNormal;
    g_ps.gravity = 800;
    g_ps.speed = in.noclip ? 320 : 190;
    g_ps.moveSpeedScaleMultiplier = 1.0f;

    usercmd_s cmd{};
    cmd.serverTime = g_serverTimeMs;
    cmd.angles[0] = AngleToShort(in.pitchDeg);
    cmd.angles[1] = AngleToShort(in.yawDeg);
    cmd.angles[2] = 0;
    cmd.forwardmove = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.forward * 127.0f)));
    cmd.rightmove   = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.right   * 127.0f)));
    cmd.upmove      = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.up      * 127.0f)));
    if (in.jump)   cmd.button_bits.setBit(10); // JUMP
    if (in.sprint) cmd.button_bits.setBit(1);  // SPRINT
    if (in.crouch) cmd.button_bits.setBit(9);  // CROUCH
    if (in.prone)  cmd.button_bits.setBit(8);  // PRONE

    if (g_ps.pm_type == kPmNoclip && std::fabs(in.up) > 0.01f) {
        g_ps.origin[2] += in.up * 300.0f * (dtMs * 0.001f);
    }

    pmove_t pm{};
    pm.ps = &g_ps;
    pm.cmd = cmd;
    pm.oldcmd = g_oldCmd;
    pm.tracemask = kMaskPlayerSolid;
    pm.handler = 0; // CG_TraceCapsule for local Vulkan preview

    // EJECUCION REAL DE engine/bgame/bg_pmove.cpp (Pmove_1 usa CM_BoxTrace cuando phys_player_collision_mode==0)!
    bgs_t* prevBgs = bgs;
    bgs = &level_bgs;
    Pmove_1(&pm);
    bgs = prevBgs;
    g_oldCmd = cmd;

    const float bobSin = std::sin(static_cast<float>(g_ps.bobCycle) * (3.14159265f / 128.0f));
    const float xySpeed = std::sqrt(g_ps.velocity[0]*g_ps.velocity[0] + g_ps.velocity[1]*g_ps.velocity[1]);
    const float bobAmp = (g_ps.groundEntityNum != 1023 && !in.noclip) ? std::min(1.8f, xySpeed * 0.007f) : 0.0f;

    outView.origin[0] = g_ps.origin[0];
    outView.origin[1] = g_ps.origin[1];
    outView.origin[2] = g_ps.origin[2];

    outView.eyePos[0] = g_ps.origin[0];
    outView.eyePos[1] = g_ps.origin[1];
    outView.eyePos[2] = g_ps.origin[2] + g_ps.viewHeightCurrent + std::fabs(bobSin) * bobAmp;

    outView.vel[0] = g_ps.velocity[0];
    outView.vel[1] = g_ps.velocity[1];
    outView.vel[2] = g_ps.velocity[2];

    outView.viewAngles[0] = g_ps.viewangles[0];
    outView.viewAngles[1] = g_ps.viewangles[1];
    outView.viewAngles[2] = g_ps.viewangles[2];

    outView.viewHeight = g_ps.viewHeightCurrent;
    outView.bobCycle   = static_cast<float>(g_ps.bobCycle);
    outView.onGround   = (g_ps.groundEntityNum != 1023);
    outView.sprinting  = (g_ps.pm_flags & 0x8000) != 0;
    outView.crouching  = (g_ps.pm_flags & 0x2) != 0;
    outView.prone      = (g_ps.pm_flags & 0x1) != 0;
    outView.noclip     = (g_ps.pm_type == kPmNoclip);
    outView.cmActive   = g_cmReady;
}

} // namespace bo1::engine
