// Phase 2 Android Server Runtime Bridge for Call of Duty: Black Ops 1 (Zombies)
// Provides:
//  1. Authentic Treyarch qcommon/common.cpp, math, DynEnt, XAnim, and sound hash helpers
//  2. Android POSIX Sys_* timing/threading/network primitives
//  3. Server dvar registration (bo1_zombies, phys_ai_collision_mode=0, etc.)
//  4. Cleanly isolated non-server / PC-only / Phase-3/4 platform boundaries
//     (Steam/Live/Contracts/Demo/Radiant/Client-UI/Renderer/Audio/Client-CSC)
// ZERO mock gameplay: all game logic runs via real engine/game*/, engine/server*/, engine/clientscript/.

#include "platform/bo1_audio_android.h"
#include "platform/bo1_skinned_scene.h"
#include "platform/bo1_visionset.h"

#include <universal/dvar.h>
#include <universal/q_shared.h>
#include <universal/com_math.h>
#include <universal/com_math_anglevectors.h>
#include <universal/com_memory.h>
#include <universal/com_files.h>
#include <universal/physicalmemory.h>
#include <universal/profile.h>
#include <universal/com_expressions_eval.h>
#include <qcommon/common.h>
#include <qcommon/com_bsp.h>
#include <qcommon/cm_load.h>
#include <qcommon/cm_trace.h>
#include <qcommon/dobj_management.h>
#include <qcommon/net_chan_mp.h>
#include <qcommon/msg.h>
#include <qcommon/msg_mp.h>
#include <qcommon/graph.h>
#include <database/db_registry.h>
#include <xanim/dobj.h>
#include <xanim/xanim.h>
#include <xanim/xmodel.h>
#include <xanim/xmodel_load_phys_collmap.h>
#include <bgame/bg_public.h>
#include <bgame/bg_local.h>
#include <bgame/bg_pmove.h>
#include <bgame/bg_weapons.h>
#include <bgame/bg_emblems.h>
#include <clientscript/cscr_main.h>
#include <clientscript/cscr_vm.h>
#include <clientscript/cscr_stringlist.h>
#include <clientscript/cscr_memorytree.h>
#include <clientscript/scr_const.h>
#include <game_mp/g_main_mp.h>
#include <server_mp/sv_main_mp.h>
#include <server_mp/sv_init_mp.h>
#include <server/sv_game.h>
#include <DynEntity/DynEntity_load_obj.h>
#include <DynEntity/DynEntity_client.h>
#include <physics/phys_main.h>
#include <physics/physics_system.h>
#include <physics/phys_local.h>
#include <physics/phys_colgeom.h>
#include <physics/phys_gjk.h>
#include <physics/physconstraints_load_obj.h>
#include <physics/destructibledef_load_obj.h>
#include <vehicle/nitrous_vehicle.h>
#include <flame/flame_system.h>
#include <flame/flame_class_chunk.h>
#include <flame/flame_damage.h>
#include <turret/turret_placement.h>
#include <ik/ik.h>
#include <ik/ik_import.h>
#include <aim_assist/aim_assist.h>
#include <EffectsCore/fx_system.h>
#include <gfx_d3d/r_bsp.h>
#include <gfx_d3d/r_dpvs.h>
#include <gfx_d3d/r_fog.h>
#include <gfx_d3d/r_cinematic.h>
#include <gfx_d3d/r_dobj_skin.h>
#include <gfx_d3d/r_xsurface.h>
#include <gfx_d3d/r_stream_util.h>
#include <sound/snd_utils.h>
#include <sound/snd_bank.h>
#include <sound/snd_public_async.h>
#include <stringed/stringed_hooks.h>
#include <client/client.h>
#include <client/cl_keys.h>
#include <client/con_channels.h>
#include <client/splitscreen.h>
#include <client_mp/cl_main_mp.h>
#include <client_mp/cl_parse_mp.h>
#include <client_mp/cl_ui_pc_mp.h>
#include <win32/win_common.h>
#include <win32/win_shared.h>
#include <cgame/cg_weapon_options.h>
#include <cgame_mp/cg_local_mp.h>
#include <cgame_mp/cg_main_mp.h>
#include <cgame_mp/cg_predict_mp.h>
#include <cgame_mp/cg_view_mp.h>
#include <ui/ui_main.h>
#include <ui/ui_main_pc.h>
#include <ui_mp/ui_gametype_custom_mp.h>
#include <demo/demo_common.h>
#include <demo/demo_version.h>
#include <demo/demo_profile.h>
#include <live/live_contracts.h>
#include <live/live_stats.h>
#include <live/live_pcache.h>
#include <live/live_pcache_profile.h>
#include <live/live_sessions_win.h>
#include <live/live_storage_win.h>
#include <live/live_steam_server.h>
#include <live/live_steam_client.h>

#include <android/log.h>
#include <cmath>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#define SVPLAT_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "BO1-SVP", __VA_ARGS__)
#define SVPLAT_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "BO1-SVP", __VA_ARGS__)

namespace bo1 {
const std::string& GetActiveDataRoot();
} // namespace bo1

extern void Bo1_RegisterFsDvars();
extern int g_maxActors;

// =============================================================================
// 1. Authentic Server Dvars & Globals (registered during Phase 2 init)
// =============================================================================
const dvar_s* bo1_zombies = nullptr;
const dvar_s* cl_paused = nullptr;
const dvar_s* cl_shownet = nullptr;
const dvar_s* r_reflectionProbeGenerate = nullptr;
const dvar_s* r_zombieNameAllowDevList = nullptr;
const dvar_s* ui_readingSaveDevice = nullptr;
const dvar_s* ui_items_no_cost = nullptr;
const dvar_s* phys_ai_collision_mode = nullptr;
const dvar_s* enable_moving_paths = nullptr;
const dvar_s* render_actor_collision = nullptr;
const dvar_s* g_compassShowEnemies = nullptr;
const dvar_s* custom_class_mode = nullptr;
const dvar_s* clanName = nullptr;
const dvar_s* cg_vehicle_piece_damagesfx_threshold = nullptr;
const dvar_s* dynEnt_explodeForce = nullptr;
const dvar_s* dynEnt_bulletForce = nullptr;
const dvar_s* dynEnt_explodeMaxEnts = nullptr;
const dvar_s* xblive_privatematch = nullptr;
const dvar_s* xblive_basictraining = nullptr;
const dvar_s* xblive_theater = nullptr;
const dvar_s* xblive_wagermatch = nullptr;
const dvar_s* com_logfile = nullptr;
const dvar_s* debugStats = nullptr;

int com_frameTime = 0;
int com_expectedHunkUsage = 0;
int com_fixedConsolePosition = 0;
unsigned int com_errorPrintsCount = 0;
gentity_s* g_radiant_selected_ent = nullptr;
int fx_serverVisClient = -1;
static int s_weaponInfoSource = 0;
static float s_comCodeTimeScale = 1.0f;

unsigned long long g_svProfBuiltinTicks[SVPROF_MAX_BUILTINS]{};
unsigned int g_svProfBuiltinCalls[SVPROF_MAX_BUILTINS]{};

// Authentic Treyarch gameplay tables
float actorLocationalMinsBig[3] = { -54.0f, -54.0f, -32.0f };
float actorLocationalMaxsBig[3] = {  54.0f,  54.0f,  72.0f };
float actorLocationalMins[3]    = { -36.0f, -36.0f, -10.0f };
float actorLocationalMaxs[3]    = {  36.0f,  36.0f,  72.0f };
unsigned __int8 riflePriorityMap[19] = {
    1u, 9u, 9u, 9u, 8u, 7u, 6u, 6u, 6u, 6u, 5u, 5u, 4u, 4u, 4u, 4u, 3u, 3u, 0u
};
const unsigned short* controller_names[6] = {
    &scr_const.back_low,
    &scr_const.back_mid,
    &scr_const.back_up,
    &scr_const.neck,
    &scr_const.head,
    &scr_const.pelvis,
};
bool gVehicleRelativeGunnerAngles = true;

r_SkinConditions g_skinErrorFlags{};
PhysicalMemory g_mem{};
SessionData_s g_serverSession{};
PhysGlob::PhysGlob() { std::memset(this, 0, sizeof(*this)); }
PhysGlob physGlob{};
phys_simple_allocator<generic_avl_map_node_t> g_generic_avl_map_node_allocator{};
AimAssistGlobals aaGlobArray[1]{};
clientActive_t* clients = nullptr;
clientUIActive_t clientUIActives[1]{};
static cg_s g_localCgInstance{};
cg_s* cgArray = &g_localCgInstance;

void Bo1_RegisterPhase2ServerDvars() {
    Bo1_RegisterFsDvars();
    if (!bo1_zombies)               bo1_zombies               = _Dvar_RegisterBool("bo1_zombies", true, 0, "SP Zombies mode active");
    if (!cl_paused)                 cl_paused                 = _Dvar_RegisterInt("cl_paused", 0, 0, 2, 0, "Pause client");
    if (!cl_shownet)                cl_shownet                = _Dvar_RegisterInt("cl_shownet", 0, -2, 4, 0, "Show network traffic");
    if (!r_reflectionProbeGenerate) r_reflectionProbeGenerate = _Dvar_RegisterBool("r_reflectionProbeGenerate", false, 0, "");
    if (!r_zombieNameAllowDevList)  r_zombieNameAllowDevList  = _Dvar_RegisterBool("r_zombieNameAllowDevList", false, 0, "");
    if (!ui_readingSaveDevice)      ui_readingSaveDevice      = _Dvar_RegisterBool("ui_readingSaveDevice", false, 0, "");
    if (!ui_items_no_cost)          ui_items_no_cost          = _Dvar_RegisterBool("ui_items_no_cost", false, 0, "");
    if (!phys_ai_collision_mode)    phys_ai_collision_mode    = _Dvar_RegisterInt("phys_ai_collision_mode", 0, 0, 2, 0, "0=CM_BoxTrace");
    if (!enable_moving_paths)       enable_moving_paths       = _Dvar_RegisterBool("enable_moving_paths", false, 0, "");
    if (!render_actor_collision)    render_actor_collision    = _Dvar_RegisterInt("render_actor_collision", 0, 0, 2, 0, "");
    if (!g_compassShowEnemies)      g_compassShowEnemies      = _Dvar_RegisterBool("g_compassShowEnemies", false, 0, "");
    if (!custom_class_mode)         custom_class_mode         = _Dvar_RegisterInt("custom_class_mode", 0, 0, 2, 0, "");
    if (!clanName)                  clanName                  = _Dvar_RegisterString("clanName", "", 0, "");
    if (!cg_vehicle_piece_damagesfx_threshold)
        cg_vehicle_piece_damagesfx_threshold = _Dvar_RegisterFloat("cg_vehicle_piece_damagesfx_threshold", 0.0f, 0.0f, 10000.0f, 0, "");
    if (!dynEnt_explodeForce)       dynEnt_explodeForce       = _Dvar_RegisterFloat("dynEnt_explodeForce", 12500.0f, 0.0f, 1000000.0f, 0, "");
    if (!dynEnt_bulletForce)        dynEnt_bulletForce        = _Dvar_RegisterFloat("dynEnt_bulletForce", 1000.0f, 0.0f, 1000000.0f, 0, "");
    if (!dynEnt_explodeMaxEnts)     dynEnt_explodeMaxEnts     = _Dvar_RegisterInt("dynEnt_explodeMaxEnts", 20, 0, 128, 0, "");
    if (!xblive_privatematch)       xblive_privatematch       = _Dvar_RegisterBool("xblive_privatematch", true, 0, "");
    if (!xblive_basictraining)      xblive_basictraining      = _Dvar_RegisterBool("xblive_basictraining", false, 0, "");
    if (!xblive_theater)            xblive_theater            = _Dvar_RegisterBool("xblive_theater", false, 0, "");
    if (!xblive_wagermatch)         xblive_wagermatch         = _Dvar_RegisterBool("xblive_wagermatch", false, 0, "");
    if (!com_logfile)               com_logfile               = _Dvar_RegisterInt("logfile", 0, 0, 2, 0, "");
    if (!debugStats)                debugStats                = _Dvar_RegisterBool("debugStats", false, 0, "");

    // Authentic BO1 Zombies scorebar dvars (engine/cgame/cg_sp_hud.cpp CG_SP_RegisterScoreBarDvars + cg_scoreboard_mp.cpp)
    if (!Dvar_FindVar("cg_scoreboardItemHeight"))
        _Dvar_RegisterInt("cg_scoreboardItemHeight", 18, 1, 1000, 0, "Item height of each item");
    if (!Dvar_FindVar("cg_scoreboardTextOffset"))
        _Dvar_RegisterFloat("cg_scoreboardTextOffset", 0.62f, 0.0f, 10.0f, 0, "Scoreboard text offset");
    if (!Dvar_FindVar("cg_ScoresColor_Player"))
        _Dvar_RegisterColor("cg_ScoresColor_Player", 0.76f, 0.78f, 0.1f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Player_0"))
        _Dvar_RegisterColor("cg_ScoresColor_Player_0", 0.49f, 0.49f, 0.1f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Player_1"))
        _Dvar_RegisterColor("cg_ScoresColor_Player_1", 0.44f, 0.2f, 0.22f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Player_2"))
        _Dvar_RegisterColor("cg_ScoresColor_Player_2", 0.16f, 0.72f, 0.28f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Player_3"))
        _Dvar_RegisterColor("cg_ScoresColor_Player_3", 0.16f, 0.25f, 0.18f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Transparency"))
        _Dvar_RegisterFloat("cg_ScoresColor_Transparency", 0.8f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Zombie"))
        _Dvar_RegisterColor("cg_ScoresColor_Zombie", 0.21f, 0.0f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_TransparencyZombie"))
        _Dvar_RegisterFloat("cg_ScoresColor_TransparencyZombie", 0.8f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Gamertag_0"))
        _Dvar_RegisterColor("cg_ScoresColor_Gamertag_0", 0.0f, 0.0f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Gamertag_1"))
        _Dvar_RegisterColor("cg_ScoresColor_Gamertag_1", 0.0f, 0.0f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Gamertag_2"))
        _Dvar_RegisterColor("cg_ScoresColor_Gamertag_2", 0.0f, 0.0f, 0.0f, 1.0f, 0, "");
    if (!Dvar_FindVar("cg_ScoresColor_Gamertag_3"))
        _Dvar_RegisterColor("cg_ScoresColor_Gamertag_3", 0.0f, 0.0f, 0.0f, 1.0f, 0, "");
}

// =============================================================================
// 2. Authentic qcommon/common.cpp & XAnim/DynEnt/Sound Hash Helpers
// =============================================================================
bool __cdecl Com_IsSPFrontEndLevel(const char* mapName) {
    return bo1_zombies && bo1_zombies->current.enabled && mapName &&
           (!I_strnicmp(mapName, "menu_", 5) || !I_stricmp(mapName, "frontend"));
}

bool __cdecl Com_IsSPFrontEndRunning() {
    return sv_mapname && Com_IsSPFrontEndLevel(sv_mapname->current.string);
}

bool __cdecl Com_IsSPLevel() {
    if (zombiemode && zombiemode->current.enabled) return true;
    return Com_IsSPFrontEndRunning();
}

int __cdecl Com_GetMaxActorCorpses() {
    return Com_IsSPLevel() ? MAX_ACTOR_CORPSES_SP : MAX_ACTOR_CORPSES_MP;
}

int __cdecl Com_GetFirstFreeEntityNum() {
    if (zombiemode && zombiemode->current.enabled && g_maxActors >= 900) return 36;
    return 36 + Com_GetMaxActorCorpses();
}

bool __cdecl Com_IsZombieMap(const char* mapName) {
    return mapName && !I_strncmp(mapName, "zombie", 6);
}

void __cdecl Com_GetBspFilename(char* filename, unsigned int size, const char* mapname) {
    if (Com_IsZombieMap(mapname) || Com_IsSPFrontEndLevel(mapname))
        Com_sprintf(filename, size, "maps/%s.d3dbsp", mapname);
    else
        Com_sprintf(filename, size, "maps/mp/%s.d3dbsp", mapname);
}

bool __cdecl Com_IsRagdollTrajectory(const trajectory_t* trajectory) {
    if (!trajectory) return false;
    return trajectory->trType >= 0xCu && trajectory->trType <= 0xEu;
}

char* __cdecl CG_AllocAnimTree(int size) {
    return MT_Alloc(size, 5, SCRIPTINSTANCE_SERVER);
}

XAnimTree_s* __cdecl Com_XAnimCreateSmallTree(XAnim_s* anims) {
    return XAnimCreateTree(anims, reinterpret_cast<void* (__cdecl *)(unsigned int)>(CG_AllocAnimTree));
}

void __cdecl Com_XAnimFreeSmallTree(XAnimTree_s* animtree) {
    XAnimFreeTree(animtree, reinterpret_cast<void (__cdecl *)(void*, int, scriptInstance_t)>(MT_Free), SCRIPTINSTANCE_SERVER);
}

void __cdecl Com_SetWeaponInfoMemory(int source) {
    s_weaponInfoSource = source;
}

void __cdecl Com_FreeWeaponInfoMemory(int source) {
    if (source == s_weaponInfoSource) {
        s_weaponInfoSource = 0;
        BG_ShutdownWeaponDefFiles();
    }
}

int __cdecl Com_GetPrivateClients() {
    return 0;
}

const char* __cdecl Com_DisplayName(const char* name, const char* clanAbbrev, int type) {
    if (!name) name = "";
    if (!clanAbbrev || !*clanAbbrev) type &= ~2;
    switch (type) {
        case 3: return va("[%s]%s", clanAbbrev, name);
        case 1: return name;
        case 2: return va("[%s]", clanAbbrev);
        default: return "";
    }
}

const char* __cdecl CS_DisplayName(const clientState_s* cs, int type) {
    if (!cs) return "";
    return Com_DisplayName(cs->name, cs->clanAbbrev, type);
}

void __cdecl Info_Print(const char* s) {
    if (s && s[0]) SVPLAT_LOGI("Info: %s", s);
}

void __cdecl Com_SetTimeScale(float timescale) {
    s_comCodeTimeScale = timescale;
}

const ComPrimaryLight* __cdecl Com_GetPrimaryLight(unsigned int primaryLightIndex) {
    if (!comWorld.isInUse || primaryLightIndex >= comWorld.primaryLightCount || !comWorld.primaryLights) {
        static ComPrimaryLight s_dummyLight{};
        return &s_dummyLight;
    }
    return &comWorld.primaryLights[primaryLightIndex];
}

void __cdecl Com_SyncThreads() {}
void __cdecl Com_CheckSyncFrame() {}
void __cdecl Com_LoadMapLoadingScreenFastFile(const char* /*mapName*/) {}
void __cdecl Com_LoadLevelFastFiles(char* /*mapName*/) {}
const char* __cdecl Com_PlayerConfigName() { return (bo1_zombies && bo1_zombies->current.enabled) ? "config.cfg" : "config_mp.cfg"; }
void __cdecl Com_PlayerConfigPath(char* path, int size) { if (path && size > 0) std::snprintf(path, static_cast<size_t>(size), "%s", Com_PlayerConfigName()); }
void __cdecl Con_Restricted_ExecuteBuf(int, int, char*) {}
void __cdecl CL_Netchan_PrintProfileStats(int, int) {}
void __cdecl Com_Shutdown(const char* finalmsg) {
    SVPLAT_LOGW("Com_Shutdown: %s", finalmsg ? finalmsg : "");
}

void __cdecl Com_Restart() {
    s_comCodeTimeScale = 1.0f;
    SV_ShutdownGameProgs();
    Com_ShutdownDObj();
    DObjShutdown();
    XAnimShutdown();
    Hunk_Clear();
    com_fixedConsolePosition = 0;
    XAnimInit();
    DObjInit();
    Com_InitDObj();
}

const DynEntityDef* __cdecl DynEnt_GetEntityDef(unsigned __int16 dynEntId, DynEntityDrawType drawType) {
    if (static_cast<unsigned int>(drawType) >= 2u || !cm.dynEntDefList[drawType] || dynEntId >= cm.dynEntCount[drawType]) {
        return nullptr;
    }
    return &cm.dynEntDefList[drawType][dynEntId];
}

DynEntityColl* __cdecl DynEnt_GetEntityColl(DynEntityCollType collType, unsigned __int16 dynEntId) {
    if (static_cast<unsigned int>(collType) >= DYNENT_COLL_COUNT || !cm.dynEntCollList[collType] || dynEntId >= cm.dynEntCount[collType]) {
        return nullptr;
    }
    return &cm.dynEntCollList[collType][dynEntId];
}

void __cdecl MapHitLocationToRagdollBoneName(hitLocation_t hitLoc, unsigned int* boneName) {
    if (!boneName) return;
    *boneName = 0;
    const char* tag = nullptr;
    switch (hitLoc) {
        case HITLOC_HELMET:
        case HITLOC_HEAD:       tag = "j_head"; break;
        case HITLOC_NECK:       tag = "j_neck"; break;
        case HITLOC_TORSO_UPR:  tag = "j_spineupper"; break;
        case HITLOC_TORSO_LWR:  tag = "j_spinelower"; break;
        case HITLOC_R_ARM_UPR:  tag = "j_shoulder_ri"; break;
        case HITLOC_L_ARM_UPR:  tag = "j_shoulder_le"; break;
        case HITLOC_R_ARM_LWR:  tag = "j_elbow_ri"; break;
        case HITLOC_L_ARM_LWR:  tag = "j_elbow_le"; break;
        case HITLOC_R_HAND:     tag = "j_wrist_ri"; break;
        case HITLOC_L_HAND:     tag = "j_wrist_le"; break;
        case HITLOC_R_LEG_UPR:  tag = "j_hip_ri"; break;
        case HITLOC_L_LEG_UPR:  tag = "j_hip_le"; break;
        case HITLOC_R_LEG_LWR:  tag = "j_knee_ri"; break;
        case HITLOC_L_LEG_LWR:  tag = "j_knee_le"; break;
        case HITLOC_R_FOOT:     tag = "j_ankle_ri"; break;
        case HITLOC_L_FOOT:     tag = "j_ankle_le"; break;
        default: break;
    }
    if (tag) *boneName = SL_FindLowercaseString(tag, SCRIPTINSTANCE_SERVER);
}

int __cdecl SND_HashName(const char* name) {
    if (!name || !*name) return 0;
    const size_t len = std::strlen(name);
    int hash = 5381;
    for (size_t i = 0; i < len; ++i) {
        hash = (hash << 16) + (hash << 6) + std::tolower(static_cast<unsigned char>(name[i])) - hash;
    }
    return hash ? hash : 1;
}

unsigned int __cdecl SND_HashAlias(const snd_alias_list_t* alias) {
    return alias ? alias->id : 0u;
}

// =============================================================================
// 3. Authentic Treyarch Math, Memory & Utility Helpers
// =============================================================================
void __cdecl ConvertQuatToMat(const DObjAnimMat* mat, float (*axis)[3]) {
    if (!mat || !axis) return;
    const float x = mat->quat[0], y = mat->quat[1], z = mat->quat[2], w = mat->quat[3];
    const float wScale = mat->transWeight;
    const float sx = x * wScale, sy = y * wScale, sz = z * wScale;
    const float xx = sx * x, xy = sx * y, xz = sx * z, xw = sx * w;
    const float yy = sy * y, yz = sy * z, yw = sy * w;
    const float zz = sz * z, zw = sz * w;

    axis[0][0] = 1.0f - (yy + zz);
    axis[0][1] = xy + zw;
    axis[0][2] = xz - yw;
    axis[1][0] = xy - zw;
    axis[1][1] = 1.0f - (xx + zz);
    axis[1][2] = yz + xw;
    axis[2][0] = xz + yw;
    axis[2][1] = yz - xw;
    axis[2][2] = 1.0f - (xx + yy);
}

// Exact Treyarch math from engine/cgame_mp/cg_pose_mp.cpp:804 (inout = in * inout)
void __cdecl QuatMultiplyEquals(const float* in, float* inout) {
    float r[4];
    r[0] = inout[0] * in[3] + inout[3] * in[0] + inout[2] * in[1] - inout[1] * in[2];
    r[1] = inout[1] * in[3] - inout[2] * in[0] + inout[3] * in[1] + inout[0] * in[2];
    r[2] = inout[2] * in[3] + inout[1] * in[0] - inout[0] * in[1] + inout[3] * in[2];
    r[3] = inout[3] * in[3] - inout[0] * in[0] - inout[1] * in[1] - inout[2] * in[2];
    std::memcpy(inout, r, sizeof(r));
}

void __cdecl MatrixTransformVectorQuatTrans(const float* in, const DObjAnimMat* mat, float* out) {
    float axis[3][3];
    ConvertQuatToMat(mat, axis);
    out[0] = in[0] * axis[0][0] + in[1] * axis[1][0] + in[2] * axis[2][0] + mat->trans[0];
    out[1] = in[0] * axis[0][1] + in[1] * axis[1][1] + in[2] * axis[2][1] + mat->trans[1];
    out[2] = in[0] * axis[0][2] + in[1] * axis[1][2] + in[2] * axis[2][2] + mat->trans[2];
}

double __cdecl Vec2NormalizeTo(const float* v, float* out) {
    const float length = std::sqrt(v[0] * v[0] + v[1] * v[1]);
    const float denom = (length > 0.0f) ? length : 1.0f;
    out[0] = v[0] / denom;
    out[1] = v[1] / denom;
    return length;
}

void __cdecl RotatePoint(const float* v, const float* q, float* out) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float vx = v[0], vy = v[1], vz = v[2];
    const float tx = 2.0f * (y * vz - z * vy);
    const float ty = 2.0f * (z * vx - x * vz);
    const float tz = 2.0f * (x * vy - y * vx);
    out[0] = vx + w * tx + (y * tz - z * ty);
    out[1] = vy + w * ty + (z * tx - x * tz);
    out[2] = vz + w * tz + (x * ty - y * tx);
}

void __cdecl Byte4PackRgba(const float* from, unsigned __int8* to) {
    for (int i = 0; i < 4; ++i) {
        int v = static_cast<int>(from[i] * 255.0f);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        to[i] = static_cast<unsigned __int8>(v);
    }
}

__int16 __cdecl BigShort(__int16 l) {
    const unsigned __int16 u = static_cast<unsigned __int16>(l);
    return static_cast<__int16>((u >> 8) | (u << 8));
}

int __cdecl GetField(const int* i, int size) {
    switch (size) {
        case 1: return *reinterpret_cast<const char*>(i);
        case 2: return *reinterpret_cast<const __int16*>(i);
        case 4: return *i;
        default: return 0;
    }
}

pmove_t::pmove_t(const pmove_t* other) : pmove_t() {
    if (!other) return;
    ps = other->ps;
    cmd = other->cmd;
    oldcmd = other->oldcmd;
    tracemask = other->tracemask;
    numtouch = other->numtouch;
    std::memcpy(touchents, other->touchents, sizeof(touchents));
    numGlassTouch = other->numGlassTouch;
    std::memcpy(touchGlasses, other->touchGlasses, sizeof(touchGlasses));
    std::memcpy(mins, other->mins, sizeof(mins));
    std::memcpy(maxs, other->maxs, sizeof(maxs));
    xyspeed = other->xyspeed;
    currentPitch = other->currentPitch;
    averagePitch = other->averagePitch;
    nextPitch = other->nextPitch;
    std::memcpy(pitchHistory, other->pitchHistory, sizeof(pitchHistory));
    proneChange = other->proneChange;
    viewChange = other->viewChange;
    viewChangeTime = other->viewChangeTime;
    handler = other->handler;
    m_gjkcc_input = other->m_gjkcc_input;
    spDisabledStances = other->spDisabledStances;
}

char* __cdecl Z_MallocGarbage(int size, const char* /*name*/, int /*type*/) {
    return static_cast<char*>(std::calloc(1, size > 0 ? static_cast<size_t>(size) : 16));
}

const char* __cdecl String_Alloc(const char* p) {
    return p ? strdup(p) : "";
}

void __cdecl ReplaceString(const char** slot, char* input, const char* name, int type, scriptInstance_t inst) {
    if (!slot) return;
    char* copy = CopyString(input, name, type, inst);
    if (*slot) FreeString(*slot, type, inst);
    *slot = copy;
}

int __cdecl ConDrawInput_CompareStrings(const char** a, const char** b) {
    return strcasecmp(*a, *b);
}

const char* __cdecl GetString(const char* /*ref*/) {
    // Remote StringEd override tool (stringed_remote.cpp); returning nullptr lets SE_GetString_FastFile use FastFile LocalizeEntry.
    return nullptr;
}

void __cdecl BG_Player_DoControllers(const CEntPlayerInfo* /*player*/, const DObj* /*obj*/, int* /*partBits*/) {}

// =============================================================================
// 4. Android POSIX Sys_* Primitives (Timing, Network, Server Events)
// =============================================================================
unsigned int __cdecl Sys_MillisecondsRaw() {
    return static_cast<unsigned int>(Sys_Milliseconds());
}

char* __cdecl Sys_DefaultInstallPath() {
    static char pathBuf[512]{};
    std::snprintf(pathBuf, sizeof(pathBuf), "%s", bo1::GetActiveDataRoot().c_str());
    return pathBuf;
}

int __cdecl Sys_IsLANAddress(netadr_t adr) {
    if (adr.type == NA_LOOPBACK || adr.type == NA_BOT) return 1;
    if (adr.type == NA_IP) {
        if (adr.ip[0] == 127 || adr.ip[0] == 10) return 1;
        if (adr.ip[0] == 192 && adr.ip[1] == 168) return 1;
        if (adr.ip[0] == 172 && adr.ip[1] >= 16 && adr.ip[1] <= 31) return 1;
    }
    return 0;
}

bool __cdecl Sys_SendPacket(unsigned int /*length*/, unsigned __int8* /*data*/, netadr_t /*to*/) { return true; }
void __cdecl Sys_InitServerEvents() {}
bool __cdecl Sys_WaitServer(unsigned int /*timeout*/) { return true; }
void __cdecl Sys_WaitServerNetworkCompleted() {}
void __cdecl Sys_ResetServerAllowNetworkEvent() {}
void __cdecl Sys_SetServerAllowNetworkEvent() {}
bool __cdecl Sys_AssistNeeded() { return false; }
void __cdecl Sys_AssistSingle() {}
void __cdecl Sys_LoadingKeepAlive() {}
void __cdecl Sys_NormalExit() {}

// Disabled PC remote script debugger & headless test automation
bool __cdecl Sys_IsHeadless() { return false; }
bool __cdecl Sys_IsHeadlessClient() { return false; }
void __cdecl Sys_HeadlessTimeline(const char* /*tag*/) {}
void __cdecl Sys_HeadlessLevelNotify(const char* /*notify*/) {}
int __cdecl Sys_IsRemoteDebugServer() { return 0; }
int __cdecl Sys_UpdateDebugSocket() { return 0; }
int __cdecl Sys_ReadDebugSocketInt() { return 0; }
char* __cdecl Sys_ReadDebugSocketString() { return nullptr; }
void __cdecl Sys_WriteDebugSocketInt(int) {}
void __cdecl Sys_WriteDebugSocketString(char*) {}
void __cdecl Sys_WriteDebugSocketMessageType(unsigned __int8) {}
void __cdecl Sys_WriteDebugSocketData(unsigned __int8*, int) {}
void __cdecl Sys_EndWriteDebugSocket() {}
void __cdecl Sys_FlushDebugSocketData() {}
void __cdecl Sys_AckDebugSocket() {}

// Debug build hook (from cscr_vm.cpp in Debug builds; harmless no-op once bo1_alias_test is replaced)
__attribute__((weak)) void AndroidObserveThreadResult(scriptInstance_t) {}
namespace bo1::engine {
__attribute__((weak)) void RunAliasScript() {}
}

// =============================================================================
// 5. Phase-5b Client CSC VM Builtins (SCRIPTINSTANCE_CLIENT) + Deferred Boundaries
// =============================================================================
namespace {
static std::vector<const FxEffectDef*> g_cscFxTable;
static uint32_t g_cscRngState = 0x13579BDFu;
static uint32_t CscNextRand() {
    g_cscRngState = g_cscRngState * 1664525u + 1013904223u;
    return g_cscRngState;
}

void __cdecl CScr_NoOp() {}
void __cdecl CScr_MethodNoOp(scr_entref_t) {}
void __cdecl CScr_GetLocalClientNumber() {
    Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetTime() {
    Scr_AddInt(level.time, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetRealTime() {
    Scr_AddInt(Sys_Milliseconds(), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetLocalClientHealth() {
    Scr_AddInt(g_entities[0].health, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetLocalClientMaxHealth() {
    Scr_AddInt(g_entities[0].maxHealth > 0 ? g_entities[0].maxHealth : 100, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetDvar() {
    const char* name = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) ? Scr_GetString(0, SCRIPTINSTANCE_CLIENT) : "";
    const char* val  = (name && name[0]) ? Dvar_GetString(name) : "";
    Scr_AddString(val ? val : "", SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetDvarInt() {
    const char* name = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) ? Scr_GetString(0, SCRIPTINSTANCE_CLIENT) : "";
    Scr_AddInt((name && name[0]) ? Dvar_GetInt(name) : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetDvarFloat() {
    const char* name = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) ? Scr_GetString(0, SCRIPTINSTANCE_CLIENT) : "";
    Scr_AddFloat((name && name[0]) ? static_cast<float>(Dvar_GetFloat(name)) : 0.0f, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_SetDvar() {
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) >= 2) {
        const char* name = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
        const char* val  = Scr_GetString(1, SCRIPTINSTANCE_CLIENT);
        if (name && name[0] && std::strncmp(name, "phys_", 5) != 0) {
            Dvar_SetFromStringByName(name, const_cast<char*>(val ? val : ""));
        }
    }
}
void __cdecl CScr_PlaySound() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n >= 2) {
        const char* alias = Scr_GetString(1, SCRIPTINSTANCE_CLIENT);
        if (alias && alias[0]) {
            if (n >= 3 && Scr_GetType(2, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
                float pos[3]{};
                Scr_GetVector(2, pos, SCRIPTINSTANCE_CLIENT);
                bo1::audio::PlayAlias3D(alias, pos, 0.80f);
            } else {
                bo1::audio::PlayAlias2D(alias, 0.80f);
            }
        }
    }
}
void __cdecl CScr_SoundLoopEmitter() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n >= 2) {
        const char* alias = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
        if (alias && alias[0] && Scr_GetType(1, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
            float pos[3]{};
            Scr_GetVector(1, pos, SCRIPTINSTANCE_CLIENT);
            if (snd_alias_list_t* al = bo1::audio::FindSoundAliasByName(alias)) {
                const int synthEnt = 900 + static_cast<int>(al->id % 100u);
                bo1::audio::PlayLoopAliasId3D(synthEnt, al->id, pos, 0.45f);
            }
        }
    }
}
void __cdecl CScr_SoundStopLoopEmitter() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n >= 1) {
        const char* alias = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
        if (alias && alias[0]) {
            if (snd_alias_list_t* al = bo1::audio::FindSoundAliasByName(alias)) {
                const int synthEnt = 900 + static_cast<int>(al->id % 100u);
                bo1::audio::StopLoopByEntity(synthEnt);
            }
        }
    }
}

// Authentic BO1 CSC FX builtins (cg_scr_main.cpp: CScr_LoadedFX, CScr_PlayFX, CScr_PlayLoopedFX, CScr_StopFX)
void __cdecl CScr_LoadFX() {
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) < 1) {
        Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
        return;
    }
    const char* name = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
    if (!name || !name[0]) {
        Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
        return;
    }
    XAssetHeader hdr = DB_FindXAssetHeader(ASSET_TYPE_FX, const_cast<char*>(name), false, -1);
    if (!hdr.fx) {
        Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
        return;
    }
    for (size_t i = 0; i < g_cscFxTable.size(); ++i) {
        if (g_cscFxTable[i] == hdr.fx) {
            Scr_AddInt(static_cast<int>(i + 1), SCRIPTINSTANCE_CLIENT);
            return;
        }
    }
    g_cscFxTable.push_back(hdr.fx);
    const int fxId = static_cast<int>(g_cscFxTable.size());
    SVPLAT_LOGI("[CSC-FX] loadfx('%s') -> id=%d", name, fxId);
    Scr_AddInt(fxId, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_PlayFX() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < 3) { Scr_AddInt(0, SCRIPTINSTANCE_CLIENT); return; }
    const int fxId = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT);
    if (fxId <= 0 || static_cast<size_t>(fxId) > g_cscFxTable.size()) {
        Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
        return;
    }
    float pos[3]{}, dir[3] = { 0.0f, 0.0f, 1.0f };
    if (Scr_GetType(2, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
        Scr_GetVector(2, pos, SCRIPTINSTANCE_CLIENT);
    }
    if (n >= 4 && Scr_GetType(3, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
        Scr_GetVector(3, dir, SCRIPTINSTANCE_CLIENT);
    }
    const int handle = bo1::engine::SpawnClientFxLocked(g_cscFxTable[fxId - 1], pos, dir, 0.0f);
    Scr_AddInt(handle, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_PlayLoopedFX() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < 4) { Scr_AddInt(0, SCRIPTINSTANCE_CLIENT); return; }
    const int fxId = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT);
    if (fxId <= 0 || static_cast<size_t>(fxId) > g_cscFxTable.size()) {
        Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
        return;
    }
    const float repeatSec = std::max(0.15f, static_cast<float>(Scr_GetFloat(2, SCRIPTINSTANCE_CLIENT)));
    float pos[3]{}, dir[3] = { 0.0f, 0.0f, 1.0f };
    if (Scr_GetType(3, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
        Scr_GetVector(3, pos, SCRIPTINSTANCE_CLIENT);
    }
    if (n >= 5 && Scr_GetType(4, SCRIPTINSTANCE_CLIENT) == VAR_VECTOR) {
        Scr_GetVector(4, dir, SCRIPTINSTANCE_CLIENT);
    }
    const int handle = bo1::engine::SpawnClientFxLocked(g_cscFxTable[fxId - 1], pos, dir, repeatSec);
    Scr_AddInt(handle, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_StopFX() {
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) >= 2) {
        const int handle = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT);
        bo1::engine::StopClientFxLocked(handle);
    }
}

// Authentic BO1 CSC VisionSet & Lighting builtins (cg_scr_sp_client.cpp)
void __cdecl CScr_VisionSetNaked() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < 2) return;
    const char* name = Scr_GetString(1, SCRIPTINSTANCE_CLIENT);
    int durMs = 1000;
    if (n >= 3) durMs = std::max(0, static_cast<int>(Scr_GetFloat(2, SCRIPTINSTANCE_CLIENT) * 1000.0f));
    if (name && name[0]) {
        bo1::engine::StartVisionSetNakedLerp(name, durMs, level.time);
    }
}
void __cdecl CScr_GetVisionSetNaked() {
    Scr_AddString(bo1::engine::GetCurrentVisionSetNakedName(), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_VisionSetDamage() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < 3) return;
    const bool on = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT) != 0;
    const char* name = Scr_GetString(2, SCRIPTINSTANCE_CLIENT);
    int durMs = 1000;
    if (n >= 4) durMs = std::max(0, static_cast<int>(Scr_GetFloat(3, SCRIPTINSTANCE_CLIENT) * 1000.0f));
    bo1::engine::StartVisionSetDamageLerp(on, name, durMs, level.time);
}
void __cdecl CScr_SetSunLight() {
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) >= 3) {
        const float r = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
        const float g = static_cast<float>(Scr_GetFloat(1, SCRIPTINSTANCE_CLIENT));
        const float b = static_cast<float>(Scr_GetFloat(2, SCRIPTINSTANCE_CLIENT));
        bo1::engine::SetSunLightOverride(r, g, b);
    }
}
void __cdecl CScr_ResetSunLight() {
    bo1::engine::ResetSunLightOverride();
}
// Authentic BO1 CSC Fog builtins (cg_scr_sp_client.cpp: setVolFog / setVolFogForClient / setExpFog)
static void ApplyCscFogParams(unsigned int baseArg) {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < baseArg + 6) return;
    const float startDist = std::max(0.0f, static_cast<float>(Scr_GetFloat(baseArg + 0, SCRIPTINSTANCE_CLIENT)));
    const float halfDist  = static_cast<float>(Scr_GetFloat(baseArg + 1, SCRIPTINSTANCE_CLIENT));
    if (halfDist <= 0.0f) return;
    const float density = 1.0f / halfDist;
    // setVolFog: start, halfDist, halfHeight, baseHeight, r, g, b, [sun...], time
    // setExpFog: start, halfDist, r, g, b, time
    float r = 0.0f, g = 0.0f, b = 0.0f, timeSec = 0.0f, maxOp = 1.0f;
    if (n >= baseArg + 8) {
        r = static_cast<float>(Scr_GetFloat(baseArg + 4, SCRIPTINSTANCE_CLIENT));
        g = static_cast<float>(Scr_GetFloat(baseArg + 5, SCRIPTINSTANCE_CLIENT));
        b = static_cast<float>(Scr_GetFloat(baseArg + 6, SCRIPTINSTANCE_CLIENT));
        timeSec = static_cast<float>(Scr_GetFloat(baseArg + 7, SCRIPTINSTANCE_CLIENT));
        if (n >= baseArg + 17) {
            maxOp = static_cast<float>(Scr_GetFloat(baseArg + 16, SCRIPTINSTANCE_CLIENT));
        }
    } else {
        r = static_cast<float>(Scr_GetFloat(baseArg + 2, SCRIPTINSTANCE_CLIENT));
        g = static_cast<float>(Scr_GetFloat(baseArg + 3, SCRIPTINSTANCE_CLIENT));
        b = static_cast<float>(Scr_GetFloat(baseArg + 4, SCRIPTINSTANCE_CLIENT));
        timeSec = static_cast<float>(Scr_GetFloat(baseArg + 5, SCRIPTINSTANCE_CLIENT));
    }
    const int durMs = std::max(0, static_cast<int>(timeSec * 1000.0f));
    bo1::engine::StartFogLerp(startDist, density, r, g, b, maxOp, durMs, level.time);
}
void __cdecl CScr_SetVolFog()          { ApplyCscFogParams(0); }
void __cdecl CScr_SetVolFogForClient() { ApplyCscFogParams(1); }
void __cdecl CScr_SetExpFog()          { ApplyCscFogParams(0); }

// Core CSC type / math / vector / string builtins (cg_scr_main.cpp)
void __cdecl CScr_IsDefined() {
    const bool def = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) &&
                     (Scr_GetType(0, SCRIPTINSTANCE_CLIENT) != VAR_UNDEFINED);
    Scr_AddInt(def ? 1 : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_IsString() {
    const bool ok = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) &&
                    (Scr_GetType(0, SCRIPTINSTANCE_CLIENT) == VAR_STRING);
    Scr_AddInt(ok ? 1 : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_IsArray() {
    const bool ok = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) &&
                    (Scr_GetType(0, SCRIPTINSTANCE_CLIENT) == VAR_POINTER);
    Scr_AddInt(ok ? 1 : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_CastInt() {
    int v = 0;
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) {
        const int t = Scr_GetType(0, SCRIPTINSTANCE_CLIENT);
        if (t == VAR_INTEGER) v = Scr_GetInt(0, SCRIPTINSTANCE_CLIENT);
        else if (t == VAR_FLOAT) v = static_cast<int>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
        else if (t == VAR_STRING) v = std::atoi(Scr_GetString(0, SCRIPTINSTANCE_CLIENT));
    }
    Scr_AddInt(v, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_CastFloat() {
    float v = 0.0f;
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) {
        const int t = Scr_GetType(0, SCRIPTINSTANCE_CLIENT);
        if (t == VAR_FLOAT) v = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
        else if (t == VAR_INTEGER) v = static_cast<float>(Scr_GetInt(0, SCRIPTINSTANCE_CLIENT));
        else if (t == VAR_STRING) v = static_cast<float>(std::atof(Scr_GetString(0, SCRIPTINSTANCE_CLIENT)));
    }
    Scr_AddFloat(v, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Abs()   { Scr_AddFloat(std::fabs(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT))), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Floor() { Scr_AddFloat(std::floor(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT))), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Ceil()  { Scr_AddFloat(std::ceil(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT))), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Sqrt()  { Scr_AddFloat(std::sqrt(std::max(0.0f, static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT)))), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Min() {
    const float a = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
    const float b = static_cast<float>(Scr_GetFloat(1, SCRIPTINSTANCE_CLIENT));
    Scr_AddFloat(a < b ? a : b, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Max() {
    const float a = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
    const float b = static_cast<float>(Scr_GetFloat(1, SCRIPTINSTANCE_CLIENT));
    Scr_AddFloat(a > b ? a : b, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Sin() { Scr_AddFloat(std::sin(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT)) * 0.0174532925f), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Cos() { Scr_AddFloat(std::cos(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT)) * 0.0174532925f), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_Tan() { Scr_AddFloat(std::tan(static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT)) * 0.0174532925f), SCRIPTINSTANCE_CLIENT); }
void __cdecl CScr_RandomInt() {
    const int mx = Scr_GetInt(0, SCRIPTINSTANCE_CLIENT);
    Scr_AddInt(mx > 0 ? static_cast<int>(CscNextRand() % static_cast<uint32_t>(mx)) : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_RandomFloat() {
    const float mx = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
    const float r = static_cast<float>(CscNextRand() & 0xFFFFu) / 65536.0f;
    Scr_AddFloat(r * mx, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_RandomIntRange() {
    const int lo = Scr_GetInt(0, SCRIPTINSTANCE_CLIENT);
    const int hi = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT);
    Scr_AddInt(hi > lo ? lo + static_cast<int>(CscNextRand() % static_cast<uint32_t>(hi - lo)) : lo, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_RandomFloatRange() {
    const float lo = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
    const float hi = static_cast<float>(Scr_GetFloat(1, SCRIPTINSTANCE_CLIENT));
    const float r = static_cast<float>(CscNextRand() & 0xFFFFu) / 65536.0f;
    Scr_AddFloat(lo + r * (hi - lo), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_LerpFloat() {
    const float a = static_cast<float>(Scr_GetFloat(0, SCRIPTINSTANCE_CLIENT));
    const float b = static_cast<float>(Scr_GetFloat(1, SCRIPTINSTANCE_CLIENT));
    const float t = static_cast<float>(Scr_GetFloat(2, SCRIPTINSTANCE_CLIENT));
    Scr_AddFloat(a + (b - a) * t, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Distance() {
    float a[3]{}, b[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_GetVector(1, b, SCRIPTINSTANCE_CLIENT);
    const float dx = a[0]-b[0], dy = a[1]-b[1], dz = a[2]-b[2];
    Scr_AddFloat(std::sqrt(dx*dx + dy*dy + dz*dz), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Distance2D() {
    float a[3]{}, b[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_GetVector(1, b, SCRIPTINSTANCE_CLIENT);
    const float dx = a[0]-b[0], dy = a[1]-b[1];
    Scr_AddFloat(std::sqrt(dx*dx + dy*dy), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_DistanceSquared() {
    float a[3]{}, b[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_GetVector(1, b, SCRIPTINSTANCE_CLIENT);
    const float dx = a[0]-b[0], dy = a[1]-b[1], dz = a[2]-b[2];
    Scr_AddFloat(dx*dx + dy*dy + dz*dz, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_Length() {
    float a[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_AddFloat(std::sqrt(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]), SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_LengthSquared() {
    float a[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_AddFloat(a[0]*a[0] + a[1]*a[1] + a[2]*a[2], SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_VectorNormalize() {
    float a[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    const float len = std::sqrt(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]);
    if (len > 1e-6f) { a[0] /= len; a[1] /= len; a[2] /= len; }
    Scr_AddVector(a, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_VectorDot() {
    float a[3]{}, b[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_GetVector(1, b, SCRIPTINSTANCE_CLIENT);
    Scr_AddFloat(a[0]*b[0] + a[1]*b[1] + a[2]*b[2], SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_VectorCross() {
    float a[3]{}, b[3]{}, c[3]{};
    Scr_GetVector(0, a, SCRIPTINSTANCE_CLIENT);
    Scr_GetVector(1, b, SCRIPTINSTANCE_CLIENT);
    c[0] = a[1]*b[2] - a[2]*b[1];
    c[1] = a[2]*b[0] - a[0]*b[2];
    c[2] = a[0]*b[1] - a[1]*b[0];
    Scr_AddVector(c, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_AnglesToForward() {
    float ang[3]{}, fwd[3]{};
    Scr_GetVector(0, ang, SCRIPTINSTANCE_CLIENT);
    AngleVectors(ang, fwd, nullptr, nullptr);
    Scr_AddVector(fwd, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_AnglesToRight() {
    float ang[3]{}, right[3]{};
    Scr_GetVector(0, ang, SCRIPTINSTANCE_CLIENT);
    AngleVectors(ang, nullptr, right, nullptr);
    Scr_AddVector(right, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_AnglesToUp() {
    float ang[3]{}, up[3]{};
    Scr_GetVector(0, ang, SCRIPTINSTANCE_CLIENT);
    AngleVectors(ang, nullptr, nullptr, up);
    Scr_AddVector(up, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_VectorToAngles() {
    float v[3]{}, ang[3]{};
    Scr_GetVector(0, v, SCRIPTINSTANCE_CLIENT);
    vectoangles(v, ang);
    Scr_AddVector(ang, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_ToLower() {
    const char* s = (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) > 0) ? Scr_GetString(0, SCRIPTINSTANCE_CLIENT) : "";
    char buf[256];
    size_t i = 0;
    for (; s && s[i] && i + 1 < sizeof(buf); ++i) {
        buf[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    buf[i] = '\0';
    Scr_AddString(buf, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_IsSubStr() {
    if (Scr_GetNumParam(SCRIPTINSTANCE_CLIENT) < 2) { Scr_AddInt(0, SCRIPTINSTANCE_CLIENT); return; }
    const char* s = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
    const char* sub = Scr_GetString(1, SCRIPTINSTANCE_CLIENT);
    Scr_AddInt((s && sub && std::strstr(s, sub) != nullptr) ? 1 : 0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_GetSubStr() {
    const unsigned int n = Scr_GetNumParam(SCRIPTINSTANCE_CLIENT);
    if (n < 2) { Scr_AddString("", SCRIPTINSTANCE_CLIENT); return; }
    const char* s = Scr_GetString(0, SCRIPTINSTANCE_CLIENT);
    const int start = Scr_GetInt(1, SCRIPTINSTANCE_CLIENT);
    const int len = s ? static_cast<int>(std::strlen(s)) : 0;
    const int end = (n >= 3) ? Scr_GetInt(2, SCRIPTINSTANCE_CLIENT) : len;
    char buf[256]{};
    if (s && start >= 0 && start < len && end > start) {
        const int copyLen = std::min(static_cast<int>(sizeof(buf) - 1), std::min(len, end) - start);
        std::memcpy(buf, s + start, copyLen);
        buf[copyLen] = '\0';
    }
    Scr_AddString(buf, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_ReturnEmptyArray() {
    Scr_MakeArray(SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_ReturnZero() {
    Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
}
void __cdecl CScr_ReturnOne() {
    Scr_AddInt(1, SCRIPTINSTANCE_CLIENT);
}
} // namespace

namespace bo1::engine {
void ResetClientFxTable() {
    g_cscFxTable.clear();
}
} // namespace bo1::engine

void (__cdecl *CScr_GetFunction(const char** pName, int* type))() {
    if (type) *type = 0;
    const char* name = (pName && *pName) ? *pName : "";
    if (!name[0]) return nullptr;
    // Client identity, time, health, dvars
    if (strcasecmp(name, "getlocalclientnumber") == 0)    return CScr_GetLocalClientNumber;
    if (strcasecmp(name, "gettime") == 0)                 return CScr_GetTime;
    if (strcasecmp(name, "getrealtime") == 0)             return CScr_GetRealTime;
    if (strcasecmp(name, "getlocalclienthealth") == 0)    return CScr_GetLocalClientHealth;
    if (strcasecmp(name, "getlocalclientmaxhealth") == 0) return CScr_GetLocalClientMaxHealth;
    if (strcasecmp(name, "getdvar") == 0)                 return CScr_GetDvar;
    if (strcasecmp(name, "getdvarint") == 0)              return CScr_GetDvarInt;
    if (strcasecmp(name, "getdvarfloat") == 0)            return CScr_GetDvarFloat;
    if (strcasecmp(name, "setdvar") == 0 ||
        strcasecmp(name, "setclientdvar") == 0)           return CScr_SetDvar;
    // Audio
    if (strcasecmp(name, "playsound") == 0)               return CScr_PlaySound;
    if (strcasecmp(name, "soundloopemitter") == 0)        return CScr_SoundLoopEmitter;
    if (strcasecmp(name, "soundstoploopemitter") == 0)    return CScr_SoundStopLoopEmitter;
    // FX
    if (strcasecmp(name, "loadfx") == 0)                  return CScr_LoadFX;
    if (strcasecmp(name, "playfx") == 0)                  return CScr_PlayFX;
    if (strcasecmp(name, "playloopedfx") == 0)            return CScr_PlayLoopedFX;
    if (strcasecmp(name, "stopfx") == 0 ||
        strcasecmp(name, "deletefx") == 0)                return CScr_StopFX;
    // VisionSets & lighting
    if (strcasecmp(name, "visionsetnaked") == 0)          return CScr_VisionSetNaked;
    if (strcasecmp(name, "getvisionsetnaked") == 0)       return CScr_GetVisionSetNaked;
    if (strcasecmp(name, "visionsetdamage") == 0)         return CScr_VisionSetDamage;
    if (strcasecmp(name, "setsunlight") == 0)             return CScr_SetSunLight;
    if (strcasecmp(name, "resetsunlight") == 0)           return CScr_ResetSunLight;
    if (strcasecmp(name, "setvolfog") == 0)               return CScr_SetVolFog;
    if (strcasecmp(name, "setvolfogforclient") == 0)      return CScr_SetVolFogForClient;
    if (strcasecmp(name, "setexpfog") == 0)               return CScr_SetExpFog;
    // Type / math / vector / string
    if (strcasecmp(name, "isdefined") == 0)               return CScr_IsDefined;
    if (strcasecmp(name, "isstring") == 0)                return CScr_IsString;
    if (strcasecmp(name, "isarray") == 0)                 return CScr_IsArray;
    if (strcasecmp(name, "int") == 0)                     return CScr_CastInt;
    if (strcasecmp(name, "float") == 0)                   return CScr_CastFloat;
    if (strcasecmp(name, "abs") == 0)                     return CScr_Abs;
    if (strcasecmp(name, "floor") == 0)                   return CScr_Floor;
    if (strcasecmp(name, "ceil") == 0)                    return CScr_Ceil;
    if (strcasecmp(name, "sqrt") == 0)                    return CScr_Sqrt;
    if (strcasecmp(name, "min") == 0)                     return CScr_Min;
    if (strcasecmp(name, "max") == 0)                     return CScr_Max;
    if (strcasecmp(name, "sin") == 0)                     return CScr_Sin;
    if (strcasecmp(name, "cos") == 0)                     return CScr_Cos;
    if (strcasecmp(name, "tan") == 0)                     return CScr_Tan;
    if (strcasecmp(name, "randomint") == 0)               return CScr_RandomInt;
    if (strcasecmp(name, "randomfloat") == 0)             return CScr_RandomFloat;
    if (strcasecmp(name, "randomintrange") == 0)          return CScr_RandomIntRange;
    if (strcasecmp(name, "randomfloatrange") == 0)        return CScr_RandomFloatRange;
    if (strcasecmp(name, "lerpfloat") == 0)               return CScr_LerpFloat;
    if (strcasecmp(name, "distance") == 0)                return CScr_Distance;
    if (strcasecmp(name, "distance2d") == 0)              return CScr_Distance2D;
    if (strcasecmp(name, "distancesquared") == 0)         return CScr_DistanceSquared;
    if (strcasecmp(name, "length") == 0)                  return CScr_Length;
    if (strcasecmp(name, "lengthsquared") == 0)           return CScr_LengthSquared;
    if (strcasecmp(name, "vectornormalize") == 0)         return CScr_VectorNormalize;
    if (strcasecmp(name, "vectordot") == 0)               return CScr_VectorDot;
    if (strcasecmp(name, "vectorcross") == 0)             return CScr_VectorCross;
    if (strcasecmp(name, "anglestoforward") == 0)         return CScr_AnglesToForward;
    if (strcasecmp(name, "anglestoright") == 0)           return CScr_AnglesToRight;
    if (strcasecmp(name, "anglestoup") == 0)              return CScr_AnglesToUp;
    if (strcasecmp(name, "vectortoangles") == 0)          return CScr_VectorToAngles;
    if (strcasecmp(name, "tolower") == 0)                 return CScr_ToLower;
    if (strcasecmp(name, "issubstr") == 0)                return CScr_IsSubStr;
    if (strcasecmp(name, "getsubstr") == 0)               return CScr_GetSubStr;
    // Arrays / client flags
    if (strcasecmp(name, "getlocalplayers") == 0 ||
        strcasecmp(name, "getplayers") == 0 ||
        strcasecmp(name, "getentarray") == 0 ||
        strcasecmp(name, "getstructarray") == 0)          return CScr_ReturnEmptyArray;
    if (strcasecmp(name, "getmaxlocalclients") == 0 ||
        strcasecmp(name, "islocalclient") == 0)           return CScr_ReturnOne;
    if (strcasecmp(name, "issplitscreen") == 0 ||
        strcasecmp(name, "isplaying") == 0)               return CScr_ReturnZero;
    // Safe no-op fallback for remaining PC-only client builtins so all .csc scripts compile cleanly
    return CScr_NoOp;
}
void (__cdecl *CScr_GetMethod(const char** pName, int* type))(scr_entref_t) {
    if (type) *type = 0;
    if (!pName || !*pName || !(*pName)[0]) return nullptr;
    return CScr_MethodNoOp;
}
void __cdecl CScr_GetObjectField(unsigned int, unsigned int, int, unsigned int) {}
int __cdecl CScr_SetObjectField(unsigned int, unsigned int, int, unsigned int) { return 0; }

void __cdecl CL_AddDebugLine(const float*, const float*, const float*, int, int) {}
void __cdecl CL_GetDebugViewPos(float* pos) { if (pos) { pos[0] = pos[1] = pos[2] = 0.0f; } }
void __cdecl CL_GetDebugViewForward(float* fwd) { if (fwd) { fwd[0] = 1.0f; fwd[1] = fwd[2] = 0.0f; } }
void __cdecl CL_AddDebugStar(const float*, const float*, int) {}
void __cdecl CL_AddDebugString(const float*, const float*, float, char*, int) {}
void __cdecl CL_AddDebugStarWithText(const float*, const float*, const float*, char*, float, int) {}
void __cdecl CL_ForwardCommandToServer(int, const char*) {}
float (*__cdecl CL_GetMapCenter())[3] { static float center[3] = {0.0f, 0.0f, 0.0f}; return &center; }
clientConnection_t* __cdecl CL_GetLocalClientConnection(int) { return nullptr; }
const char* __cdecl CL_ControllerIndex_GetUsername() { return "Player"; }
char __cdecl CL_AnyLocalClientsRunning() { return 0; }
void __cdecl CL_Netchan_AddOOBProfilePacket(int, int) {}
char __cdecl CL_GetPredictedOriginForServerTime(clientActive_t*, int, float*, float*, float*, int*, int*) { return 0; }
int __cdecl CL_IsKeyPressed(int, const char*) { return 0; }
void __cdecl CL_ConsolePrint(int, int, const char* txt, int, int, int) {
    if (txt && txt[0]) SVPLAT_LOGI("%s", txt);
}
void __cdecl CL_SetupClientsForIngame() {}
void __cdecl CL_AllocatePerLocalClientMemory() {}
void __cdecl CL_InitLoad(char*, const char*) {}
void __cdecl CL_MapLoading(const char*) {}
void __cdecl CL_ShutdownAll() {}
void __cdecl CL_StartLoading() {}

void __cdecl CG_DebugSphere(const float*, float, const float*, int, int, int) {}
void CG_QuickPrint(const char*, ...) {}
void __cdecl CG_QuickPrintFlush() {}
float __cdecl CG_GetViewZoomScale() { return 1.0f; }
bool __cdecl CG_IsValidRenderOption(renderOptions_s) { return true; }
void __cdecl CG_SetupWeaponDef() {}
void CG_SP_NetTraceServerCmd(const client_t*, const usercmd_s*) {}

void __cdecl R_ReflectionProbeRegisterDvars() {}
bool __cdecl R_ReflectionProbeGenerateExitWhenDone() { return false; }
char __cdecl R_StreamGetMaterialTextureSize(const Material*, int, float* size, unsigned int* count) {
    if (size) *size = 0.0f;
    if (count) *count = 0u;
    return 0;
}
double __cdecl R_CalculateTriangleArea2D(const float (*)[2]) { return 0.0; }
double __cdecl R_CalculateTriangleArea3D(const float (*)[3]) { return 0.0; }
char __cdecl R_CalculateTriangleTopMipAabb(const float (*)[3], const float (*)[2], const float*, char, float*, float*, float*) { return 0; }
unsigned int __cdecl R_GetDebugReflectionProbeLocs(float (*)[3], unsigned int) { return 0u; }
unsigned int __cdecl R_CalcReflectionProbeIndex(const float*) { return 0u; }
void __cdecl R_GetReflectionProbePosition(unsigned int, float* pos) { if (pos) { pos[0] = pos[1] = pos[2] = 0.0f; } }
void __cdecl R_GetFogSettings(float* fogSettings) { if (fogSettings) std::memset(fogSettings, 0, sizeof(float) * 8); }
void __cdecl R_EnableOccluder(const char*, bool) {}
float __cdecl R_Cinematic_GetTimeRemaining() { return 0.0f; }
void __cdecl R_BeginRemoteScreenUpdate() {}
void __cdecl R_EndRemoteScreenUpdate(void (__cdecl *)()) {}
void __cdecl Material_SetAlwaysUseDefaultMaterial(bool) {}

// Audio (Phase 4 AAudio + SndBank + WMAv2/xWMA)
void __cdecl SND_BO1TraceInit() {}
void __cdecl SND_BO1TraceBanks(const char*) {}
void __cdecl SND_BO1TraceSetTime(bool, int) {}
bool __cdecl SND_BO1TraceEnabled() { return false; }
void __cdecl SND_BO1Trace(const char* /*side*/, const char* action, unsigned int aliasId, int entNum, const float* origin, const char* /*extra*/) {
    if (!action) return;
    if (std::strcmp(action, "playlocalsound") == 0) {
        if (aliasId != 0 && entNum <= 0) {
            bo1::audio::PlayAliasId2D(aliasId, 0.95f);
        }
    } else if (std::strcmp(action, "playloopsound") == 0) {
        if (aliasId != 0) {
            const bool isGlobal = !origin || (origin[0] == 0.0f && origin[1] == 0.0f && origin[2] == 0.0f);
            bo1::audio::PlayLoopAliasId3D(entNum, aliasId, isGlobal ? nullptr : origin, 0.65f);
        }
    } else if (std::strcmp(action, "stoploopsound") == 0) {
        bo1::audio::StopLoopByEntity(entNum);
    }
}
void SND_BO1TraceText(const char* fmt, ...) {
    if (!fmt) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    // Catch BO1 Zombies clientSys music state changes: "sv clientsyssetstate sys=<sys> state=<state>"
    if (std::strstr(buf, "clientsyssetstate") != nullptr) {
        __android_log_print(ANDROID_LOG_INFO, "BO1-AUD", "[CLSYS] %s", buf);
        const char* pSys = std::strstr(buf, "sys=");
        const char* pState = std::strstr(buf, "state=");
        if (pSys && pState && (std::strstr(pSys, "music") != nullptr || std::strstr(pSys, "zmb_music") != nullptr)) {
            char state[96]{};
            std::sscanf(pState + 6, "%95s", state);
            if (state[0] == '\0' || std::strcmp(state, "SILENCE") == 0 || std::strcmp(state, "none") == 0) {
                bo1::audio::StopMusic();
            } else if (std::strcmp(state, "WAVE") == 0 || std::strcmp(state, "UNDERSCORE") == 0) {
                // Kino der Toten / Zombies round ambient underscore
                const char* cands[] = { "mus_theatre_underscore", "mus_zombie_underscore", "mus_pentagon_underscore" };
                for (const char* c : cands) {
                    if (bo1::audio::FindSoundAliasByName(c)) {
                        bo1::audio::PlayMusicAlias(c, 0.45f);
                        break;
                    }
                }
            } else {
                // Try direct alias name, "mus_<state>", "mus_zombie_<state>", "zmb_music_<state>"
                const char* prefixes[] = { "", "mus_", "mus_zombie_", "zmb_music_" };
                for (const char* pre : prefixes) {
                    char cand[128];
                    std::snprintf(cand, sizeof(cand), "%s%s", pre, state);
                    if (bo1::audio::FindSoundAliasByName(cand)) {
                        bo1::audio::PlayMusicAlias(cand, 0.55f);
                        break;
                    }
                }
            }
        }
    }
}
snd_alias_list_t* __cdecl SND_FindAlias(const char* name) {
    return bo1::audio::FindSoundAliasByName(name);
}
int __cdecl SND_FindAliasId(char* name) {
    if (snd_alias_list_t* al = bo1::audio::FindSoundAliasByName(name)) return static_cast<int>(al->id);
    return SND_HashName(name);
}
bool __cdecl SND_BO1NoDeviceAliasExists(const char* name) {
    return bo1::audio::FindSoundAliasByName(name) != nullptr;
}

// UI / Menus / Key / Console / FX / Rope / IK (Phase 3 Client)
void __cdecl UI_Gametype_CustomGameModeDataToDvars() {}
uiInfo_s* __cdecl UI_GetInfo(int) { return nullptr; }
void __cdecl UI_Gametype_Custom_WriteClientData(msg_t*) {}
bool __cdecl UI_Gametype_IsUsingCustom() { return false; }
parseInfo_t* __cdecl UI_GetMapRotationToken() { return nullptr; }
Font_s* __cdecl UI_GetFontHandleDefault(float) { return nullptr; }
int __cdecl UI_TextWidth(const char* text, int, Font_s*, float) { return text ? static_cast<int>(std::strlen(text)) * 8 : 0; }
int __cdecl Menus_OpenByName(int, UiContext*, const char*) { return 0; }
void __cdecl Menus_CloseByName(int, UiContext*, const char*) {}
void __cdecl Key_SetCatcher(int, int) {}
int __cdecl Key_StringToKeynum(const char*) { return -1; }
bool __cdecl Key_IsValidGamePadChar(char) { return false; }
char __cdecl Con_OpenChannel(const char*, bool) { return 0; }
bool __cdecl Con_GetChannel(const char*, int* out) { if (out) *out = 0; return false; }
bool __cdecl Con_IsChannelOpen(unsigned int) { return false; }
bool __cdecl Con_ScriptHasPermission(unsigned int) { return false; }
FxSystemContainer* __cdecl FX_GetSystemRemote(int) { return nullptr; }
double __cdecl FX_GetClientVisibility(int, const float*, const float*) { return 1.0; }
void __cdecl Rope_WriteGameState(msg_t*) {}
void __cdecl IK_AllocateLocalClientMemory(void*, int) {}
void __cdecl IK_UpdateTimeAll(int, int, bool) {}
void __cdecl IK_UpdateEntity(unsigned int, unsigned __int8*, bool, int*) {}
bool __cdecl IKImport_GetVar_IK_Enable() { return false; }
bool __cdecl IKImport_IsIKEntity(unsigned __int8*) { return false; }
void __cdecl IKImport_SetIKPartBits(DObj*, int*) {}

// Flame particle sub-classes (visual particles; flame_system.cpp holds flameTableFields + core state)
void __cdecl Flame_Class_Chunk_Age(bool, int) {}
void __cdecl Flame_Class_Fire_Age(bool, int) {}
void __cdecl Flame_Class_Smoke_Age(bool, int) {}
void __cdecl Flame_Class_Stream_Age(bool) {}
void __cdecl Flame_Class_Drips_Age(bool, int) {}
void __cdecl Flame_Class_Stream_Fire_Chunks(flameSource_t*, flameWeaponConfig_t*, int, flameRender_s*) {}
void __cdecl SV_Flame_Apply_Damage(gentity_s*) {}

// Turret placement (MP placeable turrets; unused in Kino Zombies)
void __cdecl Turret_PlaceTurret_RegisterDvars() {}
int __cdecl Turret_PlaceTurret_Server(playerState_s*, float*, float*) { return 0; }

// XModel load_obj fallback helpers (FastFile load path does not use raw obj surfaces)
int __cdecl XSurfaceGetNumVerts(const XSurface* surf) { return surf ? surf->vertCount : 0; }
void __cdecl XSurfaceGetVerts(const XSurface*, float*, float*, float*) {}
void __cdecl XModelReadSurface(XModel*, unsigned __int8**, void* (__cdecl *)(int), XSurface*) {}
void __cdecl XModel_LoadCollMap(const char*, void* (__cdecl *)(int), XModel*, const char*) {}

// =============================================================================
// 6. PC-Only / Online / Theater / Editor / Rigid-Body / Vehicle Boundaries
// =============================================================================
void __cdecl RadiantRemoteInit() {}
void __cdecl RunSavedRadiantCmds() {}
char __cdecl G_ProcessRadiantCmds() { return 0; }
void __cdecl DevGui_AddGraph(const char*, DevGraph*) {}
bool __cdecl DevGui_IsActive() { return false; }
void __cdecl ProfLoad_Activate() {}
void __cdecl ProfLoad_Deactivate() {}
bool __cdecl Monkey_IsRunning() { return false; }
void __cdecl track_hunk_ClearToStart() {}

// Theater / Demo recording (disabled on Android local server)
bool __cdecl Demo_IsPlaying() { return false; }
bool __cdecl Demo_IsRecording() { return false; }
void __cdecl Demo_End(bool) {}
bool __cdecl Demo_IsEnabled() { return false; }
void __cdecl Demo_AddBookmark(int, int, int, int) {}
const NetFieldList* __cdecl Demo_GetStateFieldListForEntityType(int) { return nullptr; }
const NetFieldList* __cdecl Demo_GetNetFieldListForType(netFieldTypes_t) { return nullptr; }
void __cdecl Demo_ClientConnected(int) {}
bool __cdecl Demo_IsPaused() { return false; }
void __cdecl Demo_Printf(int, const char*) {}
bool __cdecl Demo_GetAnalyzePrintDataType(int) { return false; }
int __cdecl Demo_GetDemoClientIndex() { return -1; }
void __cdecl Demo_WriteGamestateToBuffer(int, int, msg_t*, int) {}
void __cdecl Demo_RegisterCommands() {}
void __cdecl Demo_SetIntermissionPoint(float*, float*) {}
void __cdecl Demo_RecordPlayerSessionState(int, int) {}
bool __cdecl Demo_IsIdle() { return true; }
void __cdecl Demo_SetDemoClientState(int) {}
void __cdecl Demo_RegisterDvars() {}

// Steam / Demonware / Live / Contracts / PCache / Friends / Playlists / Custom Classes
void __cdecl LiveSteam_Server_Init() {}
void __cdecl LiveSteam_Server_RunCallbacks() {}
unsigned __int64 __cdecl LiveSteam_GetUid() { return 1ULL; }
void __cdecl LiveSteam_Server_ClientSteamDisconnect(unsigned __int64) {}
void __cdecl Steam_OnClientDropped(unsigned __int64) {}
bool __cdecl Live_IsSignedInToLive() { return false; }
unsigned __int64 __cdecl Live_GetXuid(int) { return 1ULL; }
int __cdecl Live_CountGuestsInUse() { return 0; }
int __cdecl Live_GetClientNumForXuid(const SessionData_s*, unsigned __int64) { return -1; }
bool __cdecl GamerProfile_IsProfileLoggedIn(int) { return true; }

unsigned int __cdecl LiveContracts_SV_GetIndexForActiveContract(unsigned int, unsigned int) { return 0u; }
char* __cdecl LiveContracts_GetContractStatType(int) { static char e[] = ""; return e; }
char* __cdecl LiveContracts_GetContractStatName(int) { static char e[] = ""; return e; }
int __cdecl LiveContracts_GetContractRewardXP(int) { return 0; }
int __cdecl LiveContracts_GetContractRewardCP(int) { return 0; }
char* __cdecl LiveContracts_GetRequirementType(int, unsigned int) { static char e[] = ""; return e; }
char* __cdecl LiveContracts_GetRequirementData(int, unsigned int) { static char e[] = ""; return e; }
char* __cdecl LiveContracts_GetContractName(int) { static char e[] = ""; return e; }
int __cdecl LiveContracts_GetContractRequiredCount(int) { return 0; }
char* __cdecl LiveContracts_GetResetConditions(int) { static char e[] = ""; return e; }
int __cdecl LiveContracts_SV_GetActiveContractProgress(unsigned int, unsigned int) { return 0; }
void __cdecl LiveContracts_SV_IncrementActiveContractProgress(unsigned int, unsigned int, int) {}
void __cdecl LiveContracts_SV_ResetActiveContractProgress(unsigned int, unsigned int) {}
void __cdecl LiveContracts_SV_IncrementActiveContractTime(unsigned int, unsigned int, int) {}
int __cdecl LiveContracts_SV_GetActiveContractStatus(unsigned int, unsigned int) { return 0; }
int __cdecl LiveContracts_SV_GetCombatTimePassed(unsigned int, unsigned int) { return 0; }

int __cdecl LiveCounter_CounterStringToID(const char*) { return -1; }
void __cdecl LiveCounter_IncrementCounterValue(int, __int64) {}
__int64 __cdecl LiveCounter_GetCounterTotalValue(int) { return 0; }

ddlDef_t* __cdecl LiveStats_GetStatsDDL() { return nullptr; }
ddlState_t* __cdecl LiveStats_GetRootDDLState() { return nullptr; }
bool __cdecl LiveStorage_FetchingOnlineWAD() { return false; }
bool __cdecl LiveStorage_DoWeHavePlaylists() { return false; }

void __cdecl PCache_Lock() {}
void __cdecl PCache_Unlock() {}
PCacheComponent* __cdecl PCache_GetComponent(int, unsigned __int64, unsigned int) { return nullptr; }
bool __cdecl PCache_TouchComponent(PCacheComponent*) { return false; }
void __cdecl PCache_GetProfileEmblem(PCachePublicProfile*, CompositeEmblemLayer*, int, short*) {}
char* __cdecl BG_EmblemsWriteString(short, CompositeEmblemLayer*, int) { static char e[] = ""; return e; }

int __cdecl Friends_GetCount(int, int) { return 0; }
bool __cdecl Friends_GetByIndex(int, int, int, FriendInfo*) { return false; }
void __cdecl Playlist_SetSVMapRotation() {}
void __cdecl Playlist_SVMapRotate() {}

void __cdecl Session_Init() { g_serverSession.sessionHandle = 1; }
void __cdecl Session_StartHost(SessionData_s* session, int, int, int) {
    if (session) session->sessionHandle = 1;
}
bool __cdecl Session_IsHost(SessionData_s*, int clientNum) { return clientNum == 0; }

void __cdecl SV_DWWriteClientStats(client_t*) {}
void __cdecl SV_CommitClientLeaderboards() {}
char __cdecl SV_CACValidate_SetIntStat(unsigned __int8*, const char*, unsigned int) { return 0; }
void __cdecl SV_SetShouldMapRotate(bool) {}
void __cdecl SV_FetchWADDeferred() {}

unsigned __int8 __cdecl GetCustomClassLoadoutItemForSlot(int, unsigned int, const char*) { return 0; }
int __cdecl GetCustomClassModifierForClass(int, unsigned int, const char*) { return 0; }
unsigned __int8 __cdecl GetCustomClassLoadoutItemForClassName(int, const char*, const char*) { return 0; }
char* __cdecl GetExpressionResultStringCompile(int, itemDef_s*, const char**, void*, int) { static char e[] = ""; return e; }
void __cdecl Scr_GameVariants_GetRule() { Scr_AddInt(0, SCRIPTINSTANCE_SERVER); }

// Rigid-body physics & NitrousVehicle boundaries (inactive with phys_ai_collision_mode==0 and Kino Zombies)
void __cdecl Phys_ObjGetVelocities(int, float* tvel, float* avel) {
    if (tvel) { tvel[0] = tvel[1] = tvel[2] = 0.0f; }
    if (avel) { avel[0] = avel[1] = avel[2] = 0.0f; }
}
void __cdecl Phys_ObjDestroy(int, int) {}
PhysObjUserData* __cdecl Phys_GetUserData(int) { return nullptr; }
bool __cdecl Phys_ObjIsAsleep(int) { return true; }
void __cdecl Phys_CalcPreset(PhysPreset*, float*, int) {}
PhysObjUserData* __cdecl Phys_ObjCreate(int, const float*, const float*, const float*, const PhysPreset*, gjk_geom_list_t*, bool, int) { return nullptr; }
void __cdecl Phys_ObjBulletImpact(int, const float*, const float*, float, float) {}
void __cdecl Phys_ObjGetInterpolatedState(int, float* pos, float* quat) {
    if (pos) { pos[0] = pos[1] = pos[2] = 0.0f; }
    if (quat) { quat[0] = quat[1] = quat[2] = 0.0f; quat[3] = 1.0f; }
}
void __cdecl Phys_ObjGetPosition(int, float* pos, float (*axis)[3]) {
    if (pos) { pos[0] = pos[1] = pos[2] = 0.0f; }
    if (axis) { std::memset(axis, 0, sizeof(float) * 9); axis[0][0] = axis[1][1] = axis[2][2] = 1.0f; }
}
int __cdecl Phys_GetCurrentTime() { return Sys_Milliseconds(); }
environment_rigid_body* phys_sys::get_environment_rigid_body() { return nullptr; }
rigid_body_constraint_distance* phys_sys::create_rbc_dist(environment_rigid_body*, environment_rigid_body*, int) { return nullptr; }
void rigid_body_constraint_distance::set(const phys_vec3*, const phys_vec3*, float, float) {}
void __cdecl phys_exec_debug_callback(void*) {}
void __cdecl create_gjk_geom(gentity_s*, gjk_collision_visitor*, bool, unsigned int, bool) {}
void __cdecl XDoll_DestroyXDoll(int) {}
PhysPreset* __cdecl PhysPresetPrecache(const char*, void* (__cdecl *)(int)) { return nullptr; }
PhysConstraints* __cdecl PhysConstraintsPrecache(const char*, void* (__cdecl *)(int)) { return nullptr; }
DestructibleDef* __cdecl DestructibleDefLoadFile(const char*, void* (__cdecl *)(int)) { return nullptr; }

VehicleParameter::VehicleParameter() { std::memset(this, 0, sizeof(*this)); }
void NitrousVehicle::destructible_damage(const char*, int) {}
NitrousVehicle* NitrousVehicle::add_vehicle(int) { return nullptr; }
void NitrousVehicle::init(gentity_s*, const VehicleParameter*) {}
void NitrousVehicle::remove_vehicle(NitrousVehicle*) {}
void NitrousVehicle::end_path() {}
double NitrousVehicle::get_max_speed(bool) { return 0.0; }
void NitrousVehicle::damage(int, const float*, const float*, int) {}
void NitrousVehicle::start_path(int) {}
void NitrousVehicleController::SetScriptTarget(NitrousVehicle*, phys_vec3*, float, float, bool) {}
