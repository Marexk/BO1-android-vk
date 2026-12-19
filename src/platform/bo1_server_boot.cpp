// Authentic Phase 2/2b Local Zombies Listen Server Boot, Player Connect & 20 Hz Frame Loop on Android
// Drives real SV_Init -> SV_Startup -> SV_SpawnServer -> SV_DirectConnect -> SV_ClientEnterWorld
// -> SV_ClientThink + G_RunFrame (20 Hz) with zero mocked gameplay.

#include "platform/bo1_engine_runtime.h"
#include "platform/bo1_skinned_scene.h"
#include "platform/bo1_visionset.h"

#include <android/log.h>
#include <stringed/stringed_hooks.h>
#include <universal/dvar.h>
#include <universal/mem_userhunk.h>
#include <qcommon/common.h>
#include <qcommon/cmd.h>
#include <qcommon/com_clients.h>
#include <qcommon/dobj_management.h>
#include <qcommon/com_bsp.h>
#include <qcommon/net_chan_mp.h>
#include <universal/reliablemsg.h>
#include <ddl/ddl_api.h>
#include <clientscript/cscr_main.h>
#include <clientscript/cscr_compiler.h>
#include <clientscript/cscr_stringlist.h>
#include <clientscript/cscr_vm.h>
#include <xanim/xanim.h>
#include <xanim/dobj.h>
#include <game/g_bsp.h>
#include <game/actor.h>
#include <game_mp/g_main_mp.h>
#include <server_mp/sv_init_mp.h>
#include <server/sv_game.h>
#include <server_mp/sv_main_mp.h>
#include <client_mp/sv_client_mp.h>
#include <bgame/bg_local.h>
#include <bgame/bg_weapons.h>
#include <bgame/bg_weapons_ammo.h>
#include <bgame/bg_weapons_def.h>
#include <bgame/bg_weapons_view.h>
#include <universal/com_math_anglevectors.h>
#include <cgame_mp/cg_local_mp.h>
#include <win32/win_shared.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#define SVLOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-SV", __VA_ARGS__)
#define SVLOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-SV", __VA_ARGS__)
#define SVLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-SV", __VA_ARGS__)

extern void Bo1_RegisterPhase2ServerDvars();
extern void SV_RunClientConnectCallbacks();
extern void __cdecl SV_ResetSkeletonCache();
extern void __cdecl SEH_InitLanguage();
extern void __cdecl SEH_Init_StringEd();
namespace bo1::engine { void InitClientVm(); void ResetClientFxTable(); }
extern const dvar_s* zombiemode;
extern const dvar_s* bo1_zombies;
extern const dvar_s* sv_mapname;
extern int com_frameTime;
extern bgs_t level_bgs;
extern thread_local bgs_t* bgs;

namespace bo1::engine {

namespace {

std::mutex g_serverMtx;
std::atomic<bool> g_serverLive{false};
std::string g_activeServerMapName;
float g_serverTickAccum = 0.0f;
int   g_lastHeartbeatTimeMs = -10000;
int   g_clientCmdTimeMs = 0;
int   g_lastProcessedReliableSeq = 0;
bool  g_clientCscActive = false;
unsigned int g_selectedWeapon = 0;   // Authentic client persistent cl.cgameUserCmdWeapon
unsigned int g_lastServerWeapon = 0;

// Authentic BO1 Zombies low-health overlay state machine (engine/cgame_mp/cg_newDraw_mp.cpp:1546-1744)
struct LowHealthOverlayState {
    float oldHealth     = 1.0f;
    float fromAlpha     = 0.0f;
    float toAlpha       = 0.0f;
    int   pulseTime     = 0;
    int   pulseDuration = 0;
    int   pulsePhase    = 0;
    int   pulseIndex    = 0;
    int   lastHitTime   = 0;
    bool  hurt          = false;

    void Reset() {
        oldHealth = 1.0f;
        fromAlpha = 0.0f;
        toAlpha = 0.0f;
        pulseTime = 0;
        pulseDuration = 0;
        pulsePhase = 0;
        pulseIndex = 0;
        lastHitTime = 0;
        hurt = false;
    }

    float FadeAlpha(int curTime) const {
        int elapsed = curTime - pulseTime;
        if (elapsed < 0) elapsed = 0;
        float a = toAlpha;
        if (pulseDuration > 0 && elapsed < pulseDuration) {
            a = fromAlpha + (toAlpha - fromAlpha) * (static_cast<float>(elapsed) / static_cast<float>(pulseDuration));
        }
        return std::max(0.0f, std::min(1.0f, a));
    }

    float Update(int curTime, float healthRatio) {
        if (healthRatio <= 0.0f) {
            Reset();
            return 0.0f;
        }
        // Exact BO1 Zombies defaults from cg_newDraw_mp.cpp:154-238 (BG_ZombieFloatDefault)
        constexpr float kPulseStart     = 0.55f;
        constexpr float kPulseStop      = 0.90f;
        constexpr int   kRegenPauseMs   = 8000;
        constexpr int   kPhase1DurMs    = 150;
        constexpr float kPhase2Mult     = 1.0f;
        constexpr int   kPhase2DurMs    = 320;
        constexpr float kPhase3Mult     = 1.0f;
        constexpr int   kPhase3DurMs    = 400;
        constexpr float kPhaseEndTo     = 0.0f;
        constexpr int   kPhaseEndDurMs  = 700;
        constexpr float kPulseMags[4]   = { 1.0f, 1.0f, 1.0f, 0.3f };

        if (oldHealth > healthRatio && healthRatio < kPulseStart) {
            lastHitTime = curTime;
            pulseIndex  = 0;
        }
        oldHealth = healthRatio;

        if (pulseDuration + pulseTime <= curTime) {
            if (healthRatio < kPulseStart || hurt) {
                if (!hurt) hurt = true;
                pulseTime = curTime;
                fromAlpha = toAlpha;
                if (pulseIndex < 4) {
                    if (pulsePhase == 0) {
                        toAlpha = std::max(0.0f, std::min(1.0f, kPulseMags[pulseIndex]));
                        pulseDuration = kPhase1DurMs;
                        ++pulsePhase;
                    } else if (pulsePhase == 1) {
                        toAlpha = std::max(0.0f, std::min(1.0f, kPulseMags[pulseIndex] * kPhase2Mult));
                        pulseDuration = kPhase2DurMs;
                        ++pulsePhase;
                    } else {
                        toAlpha = std::max(0.0f, std::min(1.0f, kPulseMags[pulseIndex] * kPhase3Mult));
                        pulseDuration = kPhase3DurMs;
                        pulsePhase = 0;
                        if (curTime >= kRegenPauseMs + lastHitTime - 3 * (kPhase3DurMs + kPhase2DurMs + kPhase1DurMs)) {
                            ++pulseIndex;
                        }
                    }
                }
            }
            if (healthRatio > kPulseStop && hurt) {
                fromAlpha = FadeAlpha(curTime);
                hurt = false;
                pulseTime = curTime;
                toAlpha = kPhaseEndTo;
                pulseDuration = kPhaseEndDurMs;
                pulsePhase = 0;
            }
        }
        return FadeAlpha(curTime);
    }
};

LowHealthOverlayState g_lowHealthOverlay;

// Authentic BO1 CG_DamageFeedback + CG_DrawDamageDirectionIndicators (cg_playerstate.cpp:114, cg_draw_indicators.cpp:129)
struct DamageFeedbackState {
    struct Slot {
        int   time     = 0;
        int   duration = 2000;
        float yaw      = 0.0f;
    };
    Slot  slots[8]{};
    int   lastDamageEvent = -1;
    int   lastHitTimeMs   = -10000;
    float dmgKickPitch    = 0.0f;
    int   dmgKickEndMs    = 0;

    void Reset() {
        std::memset(slots, 0, sizeof(slots));
        lastDamageEvent = -1;
        lastHitTimeMs   = -10000;
        dmgKickPitch    = 0.0f;
        dmgKickEndMs    = 0;
    }

    void OnServerTick(int curTime, const playerState_s& ps, RealPlayerView& outView) {
        if (lastDamageEvent < 0) {
            lastDamageEvent = ps.damageEvent;
        } else if (ps.damageEvent != lastDamageEvent && ps.damageCount > 0) {
            lastDamageEvent = ps.damageEvent;
            lastHitTimeMs   = curTime;

            // Layer 1: view kick (cg_playerstate.cpp:131-148)
            float kick = std::max(5.0f, std::min(18.0f, static_cast<float>(ps.damageCount) * 0.25f));
            dmgKickPitch = -kick * 0.45f;
            dmgKickEndMs = curTime + 350;

            // Layer 2: directional blood indicator slot (cg_playerstate.cpp:179-189)
            if (!(ps.damageYaw == 255 && ps.damagePitch == 255)) {
                int slot = 0;
                for (int i = 1; i < 8; ++i) {
                    if (slots[i].time < slots[slot].time) slot = i;
                }
                const float yaw = (static_cast<float>(ps.damageYaw) / 255.0f) * 360.0f;
                const float jitter = (static_cast<float>((curTime * 13 + ps.damageEvent * 37) % 21) - 10.0f);
                slots[slot].time     = curTime;
                slots[slot].duration = 2000; // cg_hudDamageIconTime default
                slots[slot].yaw      = std::fmod(yaw + jitter + 360.0f, 360.0f);
            }
        }

        // Layer 1: brief red pain flash (~220 ms) + view kick decay
        const int sinceHit = curTime - lastHitTimeMs;
        if (sinceHit >= 0 && sinceHit < 220) {
            outView.damageFlashAlpha = (1.0f - static_cast<float>(sinceHit) / 220.0f) * 0.48f;
        } else {
            outView.damageFlashAlpha = 0.0f;
        }
        if (curTime < dmgKickEndMs && dmgKickEndMs > lastHitTimeMs) {
            const float frac = static_cast<float>(dmgKickEndMs - curTime) / 350.0f;
            outView.viewAngles[0] += dmgKickPitch * frac;
        }

        // Layer 2: harvest up to 4 active directional indicators (cg_draw_indicators.cpp:129-141)
        outView.damageDirCount = 0;
        for (int i = 0; i < 8 && outView.damageDirCount < 4; ++i) {
            const int maxT = slots[i].duration;
            const int t    = curTime - slots[i].time;
            if (slots[i].time > 0 && t > 0 && t < maxT) {
                float a = 2.0f - (2.0f * static_cast<float>(t)) / static_cast<float>(maxT);
                if (a > 1.0f) a = 1.0f;
                if (a > 0.01f) {
                    auto& dst = outView.damageDirs[outView.damageDirCount++];
                    dst.angleDeg = ps.viewangles[1] - slots[i].yaw;
                    dst.alpha    = a;
                }
            }
        }
    }
};

DamageFeedbackState g_damageFeedback;

inline int AngleToShort(float deg) {
    return static_cast<int>(deg * (65536.0f / 360.0f)) & 0xFFFF;
}

static int  g_cscClientSysStateChangeHandle = 0;
static int  g_cscLocalClientConnectHandle   = 0;
static char g_lastVisionConfigString[512]{};
static char g_lastFogConfigString[512]{};

void PollServerVisionSetLocked() {
    // Poll authentic BO1 GfxFog configstring (CS 10, g_cmds_mp.cpp:G_setfog)
    char fogBuf[512]{};
    SV_GetConfigstring(10, fogBuf, sizeof(fogBuf));
    if (fogBuf[0] != '\0' && std::strcmp(fogBuf, g_lastFogConfigString) != 0) {
        std::snprintf(g_lastFogConfigString, sizeof(g_lastFogConfigString), "%s", fogBuf);
        bo1::engine::ParseServerFogConfigString(fogBuf, level.time);
    }

    char csBuf[512]{};
    SV_GetConfigstring(1550, csBuf, sizeof(csBuf));
    if (csBuf[0] == '\0' || std::strcmp(csBuf, g_lastVisionConfigString) == 0) return;
    std::snprintf(g_lastVisionConfigString, sizeof(g_lastVisionConfigString), "%s", csBuf);

    // SP format (g_sp_vision.cpp): info-string keyed by client number "0" -> "\"<name>\" <ms>"
    // MP format (g_scr_main_mp.cpp): raw "\"<name>\" <ms>"
    const char* entry = Info_ValueForKey(csBuf, "0");
    if (!entry || !entry[0]) entry = csBuf;

    char visName[64]{};
    int durMs = 1000;
    const char* p = entry;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '"') {
        ++p;
        size_t i = 0;
        while (*p && *p != '"' && i + 1 < sizeof(visName)) visName[i++] = *p++;
        if (*p == '"') ++p;
    } else {
        size_t i = 0;
        while (*p && *p != ' ' && *p != '\t' && i + 1 < sizeof(visName)) visName[i++] = *p++;
    }
    while (*p == ' ' || *p == '\t') ++p;
    if (*p) durMs = std::max(0, std::atoi(p));

    if (visName[0]) {
        bo1::engine::StartVisionSetNakedLerp(visName, durMs, level.time);
    }
}

void RunOneServerTickLocked() {
    svs.time += 50;
    com_frameTime = svs.time;
    bgs = &level_bgs;
    SV_ResetSkeletonCache();
    SV_RunClientConnectCallbacks();
    G_RunFrame(svs.time);
    PollServerVisionSetLocked();
    if (g_clientCscActive) {
        Scr_IncTime(SCRIPTINSTANCE_CLIENT);
        Scr_RunCurrentThreads(SCRIPTINSTANCE_CLIENT);
    }
}

// Phase 5b: Boot real BO1 Client Script VM (SCRIPTINSTANCE_CLIENT) for clientscripts/<mapName>.csc
// + bind authentic clientscripts/_callbacks::statechange & localclientconnect (cg_scr_main_mp.cpp:1983).
void BootClientCscVmLocked(const std::string& mapName) {
    g_clientCscActive = false;
    g_cscClientSysStateChangeHandle = 0;
    g_cscLocalClientConnectHandle   = 0;
    g_lastVisionConfigString[0]     = '\0';
    g_lastFogConfigString[0]        = '\0';
    bo1::engine::ResetClientFxTable();
    bo1::engine::ResetClientFxLocked();
    bo1::engine::ResetVisionSets();
    // Initialize default map vision set (vision/<mapName>.vision)
    bo1::engine::StartVisionSetNakedLerp(mapName.c_str(), 0, level.time);

    InitClientVm();
    constexpr auto inst = SCRIPTINSTANCE_CLIENT;
    if (!gScrVarPub[inst].bInited) return;

    Scr_FreeScripts(inst, 1);
    Scr_Settings(0, 0, 0, inst);
    Scr_BeginLoadScripts(inst, 0);

    char cscPath[96]{};
    std::snprintf(cscPath, sizeof(cscPath), "clientscripts/%s", mapName.c_str());
    const unsigned int loaded = Scr_LoadScript(inst, cscPath);
    const int mainHandle = loaded ? Scr_GetFunctionHandle(inst, cscPath, "main") : 0;

    const unsigned int cbLoaded = Scr_LoadScript(inst, "clientscripts/_callbacks");
    if (cbLoaded) {
        g_cscClientSysStateChangeHandle = Scr_GetFunctionHandle(inst, "clientscripts/_callbacks", "statechange");
        g_cscLocalClientConnectHandle   = Scr_GetFunctionHandle(inst, "clientscripts/_callbacks", "localclientconnect");
    }
    // Object fields are keyed by canonical IDs, available during compilation.
    const unsigned boxString = SL_FindString("_display_box_weapons", inst);
    const unsigned boxField = boxString ? gScrCompilePub[inst].canonicalStrings[boxString] : 0;
    Scr_EndLoadScripts(inst);

    if (loaded && mainHandle) {
        Scr_InitSystem(inst, 1);
        const unsigned short th = Scr_ExecThread(inst, mainHandle, 0);
        Scr_FreeThread(th, inst);
        if (g_cscLocalClientConnectHandle) {
            Scr_AddInt(0, inst);
            const unsigned short cth = Scr_ExecThread(inst, g_cscLocalClientConnectHandle, 1);
            Scr_FreeThread(cth, inst);
        }
        SetBoxDisplayFieldLocked(boxField);
        g_clientCscActive = true;
        SVLOGI("[CSC-VM] LIVE: compiled & started %s::main (handle=%d, statechange=%d, connect=%d)",
               cscPath, mainHandle, g_cscClientSysStateChangeHandle, g_cscLocalClientConnectHandle);
    } else {
        SVLOGW("[CSC-VM] Could not load %s (loaded=%u handle=%d)", cscPath, loaded, mainHandle);
    }
}

// Authentic BO1 client server-command consumer (mirrors CG_DeployServerCommand in cg_servercmds_mp.cpp / cg_sp_servercmds.cpp)
// Consumes svs.clients[0].reliableCommandInfo so GSC SwitchToWeapon ("a <idx>"), SetClientDvar ("v <k> <v>"),
// hideviewmodel ("}") and showviewmodel ("{") work authentically and never overflow reliableSequence.
void ProcessLocalServerCommandsLocked(client_t* svCl, const playerState_s* ps) {
    if (!svCl) return;
    if (g_lastProcessedReliableSeq > svCl->reliableSequence) {
        g_lastProcessedReliableSeq = svCl->reliableSequence;
    }
    for (int seq = g_lastProcessedReliableSeq + 1; seq <= svCl->reliableSequence; ++seq) {
        const char* cmd = svCl->reliableCommandInfo[seq & 0x7F].cmd;
        if (!cmd || !cmd[0]) continue;
        const char op = cmd[0];
        if (op == 'a' && (cmd[1] == ' ' || cmd[1] == '\0')) {
            // case 0x61: CG_SelectWeaponIndex (used by GSC SwitchToWeapon -> perk bottles, Pack-a-Punch, etc.)
            const unsigned int weapIdx = (cmd[1] == ' ') ? static_cast<unsigned int>(std::atoi(cmd + 2)) : 0u;
            if (weapIdx > 0 && (!ps || BG_GetHeldWeapon(const_cast<playerState_s*>(ps), weapIdx))) {
                g_selectedWeapon = weapIdx;
                const WeaponVariantDef* wvd = BG_GetWeaponVariantDef(weapIdx);
                SVLOGI("[SVCMD] 'a' select weapon %u ('%s')",
                       weapIdx, (wvd && wvd->szInternalName) ? wvd->szInternalName : "?");
            }
        } else if (op == 'v' && cmd[1] == ' ') {
            // case 0x76: CG_SetClientDvarFromServer (sets cg_ScoresColor_*, cg_fov, etc. from GSC setClientDvar)
            const char* p = cmd + 2;
            while (*p) {
                while (*p == ' ' || *p == '\t') ++p;
                if (!*p) break;
                char key[128]{};
                size_t ki = 0;
                if (*p == '"') {
                    ++p;
                    while (*p && *p != '"' && ki + 1 < sizeof(key)) key[ki++] = *p++;
                    if (*p == '"') ++p;
                } else {
                    while (*p && *p != ' ' && *p != '\t' && ki + 1 < sizeof(key)) key[ki++] = *p++;
                }
                while (*p == ' ' || *p == '\t') ++p;
                if (!*p) break;
                char val[256]{};
                size_t vi = 0;
                if (*p == '"') {
                    ++p;
                    while (*p && *p != '"' && vi + 1 < sizeof(val)) val[vi++] = *p++;
                    if (*p == '"') ++p;
                } else {
                    while (*p && *p != ' ' && *p != '\t' && vi + 1 < sizeof(val)) val[vi++] = *p++;
                }
                if (key[0]) {
                    // Never allow server 'v' commands to re-enable GJK collision (Invariant #4: CM_BoxTrace only)
                    if (std::strncmp(key, "phys_", 5) == 0) {
                        SVLOGI("[SVCMD] 'v' ignored protected dvar '%s' = '%s'", key, val);
                    } else if (std::strncmp(key, "cg_", 3) == 0 || std::strncmp(key, "ui_", 3) == 0 ||
                               std::strncmp(key, "hud_", 4) == 0 || std::strncmp(key, "r_", 2) == 0 ||
                               std::strncmp(key, "compass", 7) == 0 || std::strncmp(key, "ammo", 4) == 0) {
                        Dvar_SetFromStringByName(key, val);
                        SVLOGI("[SVCMD] 'v' dvar '%s' = '%s'", key, val);
                    }
                }
            }
        } else if (op == '9' && cmd[1] == ' ') {
            // case 0x39 ('9'): Authentic CG_ParseClientSystemStateChange (cg_servercmds_mp.cpp:411)
            // Format from GScr_ClientSysSetState: "9 <sysIndex> <infoString>"
            const char* p = cmd + 2;
            const int sysIndex = std::atoi(p);
            while (*p && *p != ' ') ++p;
            while (*p == ' ') ++p;
            if (g_clientCscActive && g_cscClientSysStateChangeHandle && sysIndex >= 0 && sysIndex <= 8) {
                char csSys[512]{};
                SV_GetConfigstring(sysIndex + 1538, csSys, sizeof(csSys));
                const char* sysName = Info_ValueForKey(csSys, "n");
                char infoCopy[512]{};
                std::snprintf(infoCopy, sizeof(infoCopy), "%s", p);
                const char* rawState = Info_ValueForKey(infoCopy, "s");
                char stateStr[512]{};
                if (rawState) {
                    std::snprintf(stateStr, sizeof(stateStr), "%s", rawState);
                    for (size_t j = 0; stateStr[j]; ++j) {
                        if (stateStr[j] == '!') stateStr[j] = ' ';
                    }
                }
                if (sysName && sysName[0]) {
                    Scr_AddString(stateStr, SCRIPTINSTANCE_CLIENT);
                    Scr_AddString(const_cast<char*>(sysName), SCRIPTINSTANCE_CLIENT);
                    Scr_AddInt(0, SCRIPTINSTANCE_CLIENT);
                    const unsigned short t = Scr_ExecThread(SCRIPTINSTANCE_CLIENT, g_cscClientSysStateChangeHandle, 3u);
                    Scr_FreeThread(t, SCRIPTINSTANCE_CLIENT);
                    SVLOGI("[CSC-CLSYS] sys='%s' state='%s'", sysName, stateStr);
                }
            }
        } else if (op == '{') {
            SetLocalViewmodelHidden(false);
        } else if (op == '}') {
            SetLocalViewmodelHidden(true);
        }
    }
    g_lastProcessedReliableSeq = svCl->reliableSequence;
    svCl->reliableAcknowledge  = svCl->reliableSequence;
    svCl->reliableSent         = svCl->reliableSequence;
}

void BuildUserCmdFromInput(const playerState_s& ps, const PlayerControlInput& in, int cmdTimeMs, usercmd_s& cmd) {
    std::memset(&cmd, 0, sizeof(cmd));
    cmd.serverTime = cmdTimeMs;
    cmd.angles[0]  = AngleToShort(in.pitchDeg - ps.delta_angles[0]);
    cmd.angles[1]  = AngleToShort(in.yawDeg   - ps.delta_angles[1]);
    cmd.angles[2]  = 0;
    cmd.forwardmove = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.forward * 127.0f)));
    cmd.rightmove   = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.right   * 127.0f)));
    cmd.upmove      = static_cast<char>(std::max(-127.0f, std::min(127.0f, in.up      * 127.0f)));
    // Authentic BO1 client persistent weapon selection (mirrors cl.cgameUserCmdWeapon):
    // 1. Sync when server equips a new non-zero weapon (spawn, wallbuy, box, perk bottle, switch complete)
    if (ps.weapon != 0 && ps.weapon != g_lastServerWeapon) {
        g_selectedWeapon   = ps.weapon;
        g_lastServerWeapon = ps.weapon;
    }
    // 2. Allow primary, altmode, AND exclusive/item weapons (e.g. zombie_perk_bottle_*, knuckle crack, death machine)
    //    so server SwitchToWeapon() ("a <idx>") is never kicked back to primary!
    auto isOwnedPrimary = [&](unsigned int w) -> bool {
        if (w == 0 || w == ps.offHandIndex) return false;
        if (!BG_GetHeldWeapon(const_cast<playerState_s*>(&ps), w)) return false;
        const WeaponDef* cwd = BG_GetWeaponDef(w);
        return cwd && (cwd->inventoryType == WEAPINVENTORY_PRIMARY || cwd->inventoryType == WEAPINVENTORY_ALTMODE);
    };
    auto isOwnedSelectable = [&](unsigned int w) -> bool {
        if (w == 0 || w == ps.offHandIndex) return false;
        if (!BG_GetHeldWeapon(const_cast<playerState_s*>(&ps), w)) return false;
        const WeaponDef* cwd = BG_GetWeaponDef(w);
        return cwd && (cwd->inventoryType == WEAPINVENTORY_PRIMARY ||
                       cwd->inventoryType == WEAPINVENTORY_ALTMODE ||
                       cwd->inventoryType == WEAPINVENTORY_ITEM ||
                       cwd->inventoryType == WEAPINVENTORY_MELEE);
    };
    if (!isOwnedSelectable(g_selectedWeapon)) {
        if (isOwnedSelectable(ps.weapon)) {
            g_selectedWeapon = ps.weapon;
        } else {
            for (unsigned int w = 1; w < 128u; ++w) {
                if (isOwnedPrimary(w)) { g_selectedWeapon = w; break; }
            }
        }
    }
    // 3. Cycle to next owned primary weapon when player taps ARMA
    if (in.swapWeapon && g_selectedWeapon > 0) {
        const unsigned int curW = g_selectedWeapon;
        for (unsigned int step = 1; step < 128u; ++step) {
            const unsigned int cand = ((curW + step - 1u) % 127u) + 1u;
            if (cand == curW) continue;
            if (isOwnedPrimary(cand)) {
                g_selectedWeapon = cand;
                break;
            }
        }
    }

    cmd.weapon       = static_cast<unsigned char>(g_selectedWeapon ? g_selectedWeapon : ps.weapon);
    cmd.offHandIndex = static_cast<unsigned char>(ps.offHandIndex);

    // Sample the actual weapon state every command, including after a switch or reload.
    const bool held = in.fireAfterAds && ps.weapon && cmd.weapon == ps.weapon;
    const bool aimFirst = held && BG_IsAimDownSightWeapon(ps.weapon);
    const bool ready = held && (!aimFirst || BG_ADSFullyUp(&ps));
    if (in.fire || ready) cmd.button_bits.setBit(0u);  // ATTACK / FIRE
    if (in.sprint && !aimFirst) cmd.button_bits.setBit(1u);  // SPRINT
    if (in.melee)  cmd.button_bits.setBit(2u);  // MELEE
    if (in.use)    cmd.button_bits.setBit(3u);  // USE / ACTIVATE
    if (in.reload) cmd.button_bits.setBit(4u);  // RELOAD
    if (in.prone)  cmd.button_bits.setBit(8u);  // PRONE
    if (in.crouch) cmd.button_bits.setBit(9u);  // CROUCH
    if (in.jump)   cmd.button_bits.setBit(10u); // JUMP
    if (in.ads || aimFirst) cmd.button_bits.setBit(11u); // ADS
    if (in.frag)     cmd.button_bits.setBit(14u); // FRAG GRENADE (lethal offhand)
    if (in.tactical) cmd.button_bits.setBit(15u); // TACTICAL GRENADE (secondary offhand / monkey bombs)
}

void FillPlayerViewFromServerLocked(RealPlayerView& outView, bool logHeartbeat) {
    gentity_s* ent = &g_entities[0];
    gclient_s* cl  = ent->client;
    if (!cl) return;
    const playerState_s& ps = cl->ps;

    // Authentic BO1 CG_OffsetFirstPersonView bobbing (engine/cgame_mp/cg_view_mp.cpp:2980-2992
    // via real BG_GetBobCycle + BG_CalculateViewMovement_VerticalBobFactor / HorizontalBobFactor)
    const float bobCycle = static_cast<float>(BG_GetBobCycle(&ps));
    const float xySpeed  = std::sqrt(ps.velocity[0]*ps.velocity[0] + ps.velocity[1]*ps.velocity[1]);
    const bool  isNoclip = (cl->flags & 1u) != 0;
    const float vBob     = isNoclip ? 0.0f : static_cast<float>(BG_CalculateViewMovement_VerticalBobFactor(&ps, bobCycle, xySpeed));
    const float hBob     = isNoclip ? 0.0f : static_cast<float>(BG_CalculateViewMovement_HorizontalBobFactor(&ps, bobCycle, xySpeed));
    float vRight[3]{};
    AngleVectors(ps.viewangles, nullptr, vRight, nullptr);

    outView.origin[0] = ps.origin[0];
    outView.origin[1] = ps.origin[1];
    outView.origin[2] = ps.origin[2];

    outView.eyePos[0] = ps.origin[0] + hBob * vRight[0];
    outView.eyePos[1] = ps.origin[1] + hBob * vRight[1];
    outView.eyePos[2] = ps.origin[2] + ps.viewHeightCurrent + vBob + hBob * vRight[2];
    if (outView.eyePos[2] < ps.origin[2] + 8.0f) {
        outView.eyePos[2] = ps.origin[2] + 8.0f;
    }

    outView.vel[0] = ps.velocity[0];
    outView.vel[1] = ps.velocity[1];
    outView.vel[2] = ps.velocity[2];

    outView.viewAngles[0] = ps.viewangles[0];
    outView.viewAngles[1] = ps.viewangles[1];
    outView.viewAngles[2] = ps.viewangles[2];

    outView.viewHeight = ps.viewHeightCurrent;
    outView.bobCycle   = static_cast<float>(ps.bobCycle);
    outView.onGround   = (ps.groundEntityNum != 1023);
    outView.sprinting  = (ps.pm_flags & 0x8000) != 0;
    outView.crouching  = (ps.pm_flags & 0x2) != 0;
    outView.prone      = (ps.pm_flags & 0x1) != 0;
    outView.noclip     = (cl->flags & 1u) != 0;
    outView.cmActive   = true;

    outView.serverActive = true;
    const int rnd = ReadServerRoundNumberLocked();
    outView.roundNumber  = (rnd > 0) ? rnd : 1;
    outView.health       = ent->health;
    outView.maxHealth    = ent->maxHealth > 0 ? ent->maxHealth : 100;
    const float hpRatio  = std::max(0.0f, std::min(1.0f, static_cast<float>(outView.health) / static_cast<float>(outView.maxHealth)));
    outView.lowHealthAlpha = g_lowHealthOverlay.Update(level.time, hpRatio);
    g_damageFeedback.OnServerTick(level.time, ps, outView);
    outView.score        = cl->sess.cs.score.score;
    outView.weaponIndex  = static_cast<int>(ps.weapon);
    outView.weaponState  = ps.weaponstate;
    outView.weaponTime   = ps.weaponTime;
    outView.adsFrac      = ps.fWeaponPosFrac;
    outView.clipAmmo     = ps.weapon ? BG_GetAmmoInClip(&ps, ps.weapon) : 0;
    outView.stockAmmo    = ps.weapon ? BG_GetTotalAmmoReserve(&ps, ps.weapon) : 0;
    outView.fragAmmo     = ps.offHandIndex ? (BG_GetAmmoInClip(&ps, ps.offHandIndex) + BG_GetTotalAmmoReserve(&ps, ps.offHandIndex)) : 0;
    outView.kills        = cl->sess.cs.score.kills;
    outView.perksMask    = ps.perks[0];
    outView.serverTimeMs = level.time;
    outView.sessionState = static_cast<int>(cl->sess.sessionState);
    ReadServerCursorHintLocked(outView.cursorHint, sizeof(outView.cursorHint));
    outView.hudElemCount = ReadServerHudElemsLocked(outView.hudElems, bo1::engine::RealPlayerView::kMaxHudElems);

    const WeaponVariantDef* wvd = ps.weapon ? BG_GetWeaponVariantDef(ps.weapon) : nullptr;
    const char* wname = (wvd && wvd->szInternalName && wvd->szInternalName[0]) ? wvd->szInternalName : "none";
    std::snprintf(outView.weaponName, sizeof(outView.weaponName), "%s", wname);
    const char* dispRaw = (wvd && wvd->szDisplayName && wvd->szDisplayName[0]) ? wvd->szDisplayName : wname;
    const char* dispLoc = SEH_LocalizeTextMessage(dispRaw, "Weapon Name", LOCMSG_SAFE);
    std::snprintf(outView.weaponDisplay, sizeof(outView.weaponDisplay), "%s",
                  (dispLoc && dispLoc[0]) ? dispLoc : wname);

    int activeEnts = 0;
    int liveActors = 0;
    float nearestDistSq = -1.0f;
    int loggedActors = 0;
    char actorSample[220]{};
    size_t samplePos = 0;

    for (int i = 0; i < level.num_entities && i < 1024; ++i) {
        if (!g_entities[i].r.inuse) continue;
        ++activeEnts;
        if (g_entities[i].actor && g_entities[i].health > 0) {
            ++liveActors;
            const float dx = g_entities[i].r.currentOrigin[0] - ps.origin[0];
            const float dy = g_entities[i].r.currentOrigin[1] - ps.origin[1];
            const float dz = g_entities[i].r.currentOrigin[2] - ps.origin[2];
            const float d2 = dx*dx + dy*dy + dz*dz;
            if (nearestDistSq < 0.0f || d2 < nearestDistSq) nearestDistSq = d2;
            if (logHeartbeat && loggedActors < 3 && samplePos + 64 < sizeof(actorSample)) {
                actor_s* act = g_entities[i].actor;
                samplePos += static_cast<size_t>(std::snprintf(
                    actorSample + samplePos, sizeof(actorSample) - samplePos,
                    " [#%d hp=%d st=%d (%.0f,%.0f,%.0f) d=%.0f]",
                    i, g_entities[i].health, int(act->eState[act->stateLevel]),
                    g_entities[i].r.currentOrigin[0], g_entities[i].r.currentOrigin[1], g_entities[i].r.currentOrigin[2],
                    std::sqrt(d2)));
                ++loggedActors;
            }
        }
    }

    outView.activeEnts       = activeEnts;
    outView.liveActors       = liveActors;
    outView.nearestActorDist = (nearestDistSq >= 0.0f) ? std::sqrt(nearestDistSq) : -1.0f;

    bo1::engine::VisionSetRenderParams vis{};
    bo1::engine::EvaluateVisionSet(level.time, vis);
    outView.grade = vis.grade;
    std::memcpy(outView.visionFilmTint,        vis.filmTint,        sizeof(vis.filmTint));
    std::memcpy(outView.visionFilmParams,      vis.filmParams,      sizeof(vis.filmParams));
    std::memcpy(outView.visionFogColorDensity, vis.fogColorDensity, sizeof(vis.fogColorDensity));
    outView.visionFogStart = vis.fogStart;
    std::snprintf(outView.visionName, sizeof(outView.visionName), "%s", vis.activeName);

    if (logHeartbeat) {
        SVLOGI("TICK t=%dms | P0 pos=(%.0f,%.0f,%.0f) sess=%d hp=%d pts=%d weap=%s(%d/%d) | ents=%d liveZ=%d near=%.0f%s",
               level.time, ps.origin[0], ps.origin[1], ps.origin[2],
               int(cl->sess.sessionState), ent->health, cl->sess.cs.score.score,
               outView.weaponName, outView.clipAmmo, outView.stockAmmo,
               activeEnts, liveActors, outView.nearestActorDist, actorSample);
    }
}

void ConnectLocalPlayerLocked() {
    if (sv.state != SS_GAME || !SV_Loaded()) return;

    // 1. Authentic local loopback connect via SV_DirectConnect (protocol 1044)
    char connectCmd[512];
    std::snprintf(
        connectCmd, sizeof(connectCmd),
        "connect \"\\cg_predictItems\\1\\cl_punkbuster\\0\\cl_anonymous\\0\\color\\4\\head\\default"
        "\\model\\multi\\snaps\\20\\rate\\25000\\name\\Player\\clanAbbrev\\3arc"
        "\\bdOnlineUserID\\1\\protocol\\1044\\qport\\1\"");

    netadr_t from{};
    from.type = NA_LOOPBACK;
    from.port = 1;

    SV_Cmd_TokenizeString(connectCmd);
    SV_DirectConnect(from);
    SV_Cmd_EndTokenizedString();

    client_t* cl = &svs.clients[0];
    SVLOGI("SV_DirectConnect local client 0: header.state=%d name='%s' scriptId=%u",
           int(cl->header.state), cl->name, cl->scriptId);
    if (cl->header.state < CS_CONNECTED) {
        SVLOGE("Local client 0 connection was rejected (state=%d)", int(cl->header.state));
        return;
    }

    // 2. Tick 1: fires deferred SP Scr_PlayerConnect(&g_entities[0]) via SV_RunClientConnectCallbacks
    RunOneServerTickLocked();

    // 3. Local client finishes map load and enters world (CS_ACTIVE + ClientBegin + notify "begin")
    usercmd_s initCmd{};
    initCmd.serverTime = svs.time;
    SV_ClientEnterWorld(cl, &initCmd);
    // Run one frame, then report CA_ACTIVE (10) as a real client does upon parsing its first snapshot
    RunOneServerTickLocked();
    cl->connectState = 10; // CA_ACTIVE (checked by G_f_getnumconnectedplayers -> all_players_connected)
    SVLOGI("SV_ClientEnterWorld client 0: header.state=%d connectState=%d sess.connected=%d sessionState=%d",
           int(cl->header.state), int(cl->connectState),
           g_entities[0].client ? int(g_entities[0].client->sess.connected) : -1,
           g_entities[0].client ? int(g_entities[0].client->sess.sessionState) : -1);

    // 4. Run 5 warmup frames so _zombiemode.gsc spawns Player 0 into Kino lobby
    g_lastProcessedReliableSeq = 0;
    SetLocalViewmodelHidden(false);
    ResetScoreBarState();
    for (int f = 0; f < 5; ++f) {
        RunOneServerTickLocked();
        ProcessLocalServerCommandsLocked(cl, g_entities[0].client ? &g_entities[0].client->ps : nullptr);
        if (g_entities[0].client) {
            usercmd_s warmCmd{};
            warmCmd.serverTime   = svs.time;
            warmCmd.weapon       = static_cast<unsigned char>(g_selectedWeapon ? g_selectedWeapon : g_entities[0].client->ps.weapon);
            warmCmd.offHandIndex = static_cast<unsigned char>(g_entities[0].client->ps.offHandIndex);
            SV_ClientThink(cl, &warmCmd);
        }
    }

    g_clientCmdTimeMs = svs.time;
    g_serverTickAccum = 0.0f;
    g_lastHeartbeatTimeMs = -10000;
    g_selectedWeapon = 0;
    g_lastServerWeapon = 0;
    g_lowHealthOverlay.Reset();
    g_damageFeedback.Reset();

    RealPlayerView probe{};
    FillPlayerViewFromServerLocked(probe, true);
}

} // namespace

bool UseServerOnlyMapFx() {
    // Every Zombies map loads a generated createfx script with 112-372 placed
    // one-shot effects plus up to 14 looped effects. Their server-side FX handles
    // are never networked, so keep them out of the 1022-slot low entity pool
    // (actors, triggers and other networked entities) in the high server-only
    // range. G_SpawnHigh falls back to G_Spawn if that 512-slot range fills.
    return g_activeServerMapName.rfind("zombie_", 0) == 0;
}

void ResetLocalServerBeforeReload() {
    g_serverLive.store(false);
    std::lock_guard<std::mutex> lk(g_serverMtx);
    // G_FreeEntity reconnects links using the outgoing map's path nodes.
    // Finish shutdown before ResetZoneState frees them. The engine clears
    // gameInitialized here, so SV_SpawnServer won't free the entities twice.
    if (!g_activeServerMapName.empty()) {
        SVLOGI("Shutting down '%s' before zone reset", g_activeServerMapName.c_str());
        SV_ShutdownGameProgs();
    }
    g_serverTickAccum = 0.0f;
    g_lastHeartbeatTimeMs = -10000;
    g_lastProcessedReliableSeq = 0;
    g_clientCscActive = false;
    g_selectedWeapon = 0;
    g_lastServerWeapon = 0;
    SetLocalViewmodelHidden(false);
    ResetScoreBarState();
    g_lowHealthOverlay.Reset();
    g_damageFeedback.Reset();
}

void StartLocalServerAndSpawnMap(const std::string& mapName);

bool RestartCurrentLocalServer() {
    if (g_activeServerMapName.empty()) return false;
    SVLOGI("Restarting local Zombies server for '%s' (fast authentic SV_SpawnServer)...", g_activeServerMapName.c_str());
    ResetLocalServerBeforeReload();
    StartLocalServerAndSpawnMap(g_activeServerMapName);
    return g_serverLive.load();
}

bool IsLocalServerActive() {
    return g_serverLive.load();
}

bool GetLocalServerSpawnAngles(float& outYawDeg, float& outPitchDeg) {
    if (!g_serverLive.load()) return false;
    std::lock_guard<std::mutex> lk(g_serverMtx);
    if (!g_entities[0].client) return false;
    outPitchDeg = g_entities[0].client->ps.viewangles[0];
    outYawDeg   = g_entities[0].client->ps.viewangles[1];
    return true;
}

void StartLocalServerAndSpawnMap(const std::string& mapName) {
    std::lock_guard<std::mutex> lk(g_serverMtx);
    g_serverLive.store(false);

    InitPhase1Core();
    Bo1_RegisterPhase2ServerDvars();

    static std::once_flag startupOnce;
    static bool coreReady = false;
    std::call_once(startupOnce, [] {
        if (!com_maxclients || !com_sv_running || IsDedicatedServer()) {
            SVLOGE("Missing local server dvars");
            return;
        }
        Cbuf_Init();
        Cmd_Init();
        Com_InitClientGameStates();
        Com_LocalClient_SetControllerIndex(0, 0);
        Com_LocalClient_SetPrimary(0, 1);
        DDL_Init();
        SEH_InitLanguage();
        SEH_Init_StringEd();
        Netchan_Init(Sys_Milliseconds());
        RMsg_Init();
        XAnimInit();
        DObjInit();
        Com_InitDObj();
        G_RegisterDvars();
        G_RegisterRegisterToolDvars();
        SVLOGI("Tool dvars: g_loadScripts=%d g_connectpaths=%d",
               g_loadScripts ? int(g_loadScripts->current.enabled) : -1,
               g_connectpaths ? g_connectpaths->current.integer : -1);

        SV_Init();
        const int count = com_maxclients->current.integer;
        const auto required = reinterpret_cast<uintptr_t>(SV_AllocateClientMemory_SizeRequired(1, count));
        if (count < 1 || count > 32 || !required || required > 128u * 1024u * 1024u) {
            SVLOGE("Invalid client allocation: count=%d required=%zu", count, static_cast<size_t>(required));
            return;
        }
        static HunkUser* arena = nullptr;
        arena = Hunk_UserCreate((required + 8191u) & ~4095u, HU_SCHEME_DEFAULT, 0, nullptr, "SV client memory", 7);
        SV_AllocateClientMemory(arena, 1, count);
        SV_InitArchivedSnapshot();
        SV_Startup(0);
        coreReady = (svs.initialized && svs.clients != nullptr);
        SVLOGI("SV_Startup initialized=%d running=%d slots=%d clients=%d snapshots=%d state=%d loaded=%d",
               int(svs.initialized), int(com_sv_running->current.enabled), count,
               int(svs.clients != nullptr), svs.numSnapshotEntities, int(sv.state), int(SV_Loaded()));
    });

    if (!coreReady) {
        SVLOGE("Cannot spawn map '%s': server core not ready", mapName.c_str());
        return;
    }

    if (zombiemode)  Dvar_SetBool(const_cast<dvar_s*>(zombiemode), true);
    if (bo1_zombies) Dvar_SetBool(const_cast<dvar_s*>(bo1_zombies), true);
    // Emit authentic EV_BULLET_HIT temp entities for both world surfaces and zombies
    if (const dvar_s* csb = Dvar_FindVar("sv_clientSideBullets")) {
        Dvar_SetBool(const_cast<dvar_s*>(csb), false);
    }

    com_frameTime = Sys_Milliseconds();
    bgs = nullptr; // G_InitGame asserts bgs == nullptr on entry

    SVLOGI("Spawning real local Zombies server for map '%s' (comWorld.isInUse=%d pathNodes=%u)...",
           mapName.c_str(), int(comWorld.isInUse),
           gameWorldCurrent ? gameWorldCurrent->path.nodeCount : 0u);

    g_activeServerMapName = mapName;
    char mapBuf[64]{};
    std::snprintf(mapBuf, sizeof(mapBuf), "%s", mapName.c_str());
    SV_SpawnServer(0, mapBuf, 1 /*mapIsPreloaded*/, 0 /*savegame*/);
    SVLOGI("Entity pools '%s': low=%d serverOnly=%d scriptLimit=%d bits=%d",
           mapBuf, level.num_entities, g_numEntitiesHi, g_scrEntNumLimit, g_entNumBits);

    int activeEnts = 0;
    for (int i = 0; i < level.num_entities && i < 1024; ++i) {
        if (g_entities[i].r.inuse) ++activeEnts;
    }
    SVLOGI("SV_SpawnServer DONE map='%s' state=%d loaded=%d level.time=%d num_entities=%d activeEnts=%d pathNodes=%u",
           mapBuf, int(sv.state), int(SV_Loaded()), level.time, level.num_entities,
           activeEnts, gameWorldCurrent ? gameWorldCurrent->path.nodeCount : 0u);

    if (sv.state == SS_GAME && SV_Loaded()) {
        // Initial server tick before admitting local player 0
        svs.time = level.time;
        RunOneServerTickLocked();
        ConnectLocalPlayerLocked();
        if (svs.clients[0].header.state == CS_ACTIVE && g_entities[0].client) {
            BootClientCscVmLocked(mapName);
            g_serverLive.store(true);
            SVLOGI("Phase 2b/5 LIVE: Local Player 0 active on real Zombies server + CSC VM (20 Hz loop ready)");
        }
    }
}

bool StepLocalServerFrame(const PlayerControlInput& in, float dtSec,
                          RealPlayerView& outView, SkinnedFrameData* outSkinned) {
    if (!g_serverLive.load()) return false;
    std::lock_guard<std::mutex> lk(g_serverMtx);
    if (!g_serverLive.load() || sv.state != SS_GAME || !SV_Loaded()) return false;

    client_t* svCl = &svs.clients[0];
    gentity_s* ent = &g_entities[0];
    if (svCl->header.state != CS_ACTIVE || !ent->client) return false;

    bgs = &level_bgs;

    // Sync authentic noclip flag (Cmd_Noclip_f uses client->flags bit 0)
    if (in.noclip) ent->client->flags |= 1u;
    else           ent->client->flags &= ~1u;
    SetLocalScoreboardVisible(in.scoreboard && !in.paused);

    if (!in.paused) {
        // 1. Advance smooth client command clock & feed real usercmd_s into SV_ClientThink
        int dtMs = static_cast<int>(std::round(dtSec * 1000.0f));
        if (dtMs < 1)  dtMs = 1;
        if (dtMs > 50) dtMs = 50;
        g_clientCmdTimeMs += dtMs;
        if (g_clientCmdTimeMs < level.time)       g_clientCmdTimeMs = level.time;
        if (g_clientCmdTimeMs > level.time + 150) g_clientCmdTimeMs = level.time + 150;

        usercmd_s cmd{};
        BuildUserCmdFromInput(ent->client->ps, in, g_clientCmdTimeMs, cmd);
        SV_ClientThink(svCl, &cmd);

        // 2. Step authentic 20 Hz BO1 server frames (50 ms each, max 2 per render frame)
        g_serverTickAccum += dtSec;
        int ticksRun = 0;
        while (g_serverTickAccum >= 0.05f && ticksRun < 2) {
            g_serverTickAccum -= 0.05f;
            RunOneServerTickLocked();
            ProcessLocalServerCommandsLocked(svCl, &ent->client->ps);
            ++ticksRun;
        }
        if (g_serverTickAccum > 0.10f) g_serverTickAccum = 0.0f;
    }

    const bool logHeartbeat = (level.time - g_lastHeartbeatTimeMs >= 2000);
    if (logHeartbeat) g_lastHeartbeatTimeMs = level.time;

    FillPlayerViewFromServerLocked(outView, logHeartbeat);

    // Sync real cgArray[0] client state with live server frame
    if (cgArray && ent->client) {
        cgArray[0].time = level.time;
        cgArray[0].predictedPlayerState = ent->client->ps;
    }

    // 3. Skin live server DObj entities (zombies, corpses, power-ups, script_models, bullet FX, 1st-person viewmodel or 3rd-person player)
    if (outSkinned) {
        BuildSkinnedServerSceneLocked(outView.eyePos, dtSec, in.thirdPerson, *outSkinned);
        if (logHeartbeat) {
            SVLOGI("SKIN R%d: ents=%d actors=%d verts=%d tris=%d batches=%zu hint='%s'",
                   outView.roundNumber, outSkinned->skinnedEntities, outSkinned->skinnedActors,
                   outSkinned->skinnedVerts, outSkinned->skinnedTris, outSkinned->batches.size(),
                   outView.cursorHint);
        }
    }
    return true;
}

void AddLocalPlayerTestPoints(int delta) {
    if (!g_serverLive.load()) return;
    std::lock_guard<std::mutex> lk(g_serverMtx);
    if (!g_entities[0].client) return;
    gclient_s* cl = g_entities[0].client;
    int next = cl->sess.cs.score.score + delta;
    if (next < 0) next = 0;
    if (next > 999990) next = 999990;
    cl->sess.cs.score.score = next;
    SVLOGI("[TEST] Added %d pts -> score=%d", delta, next);
}

} // namespace bo1::engine
