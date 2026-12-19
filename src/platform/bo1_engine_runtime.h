#pragma once
#include "platform/bo1_visionset.h"

#include <cstdint>

namespace bo1::engine {

struct SkinnedFrameData;

// Inicializa los subsistemas reales de BO1 Fase 1 (Dvar_Init, BG_RegisterDvars, Pmove handlers)
void InitPhase1Core();

// Prepara el clipMap_t real (::cm) cargado desde el FastFile para CM_BoxTrace y Pmove
void OnClipMapLoaded(const float spawnPos[3], float spawnYawRad);

// Limpia el estado de colision cuando se descarga la zona
void OnClipMapUnloaded();

// Inputs del jugador desde Android tactil -> usercmd_s real de BO1
struct PlayerControlInput {
    float forward = 0.0f;  // -1..+1
    float right   = 0.0f;  // -1..+1
    float up      = 0.0f;  // solo en modo noclip/volar
    float yawDeg  = 0.0f;  // grados BO1
    float pitchDeg = 0.0f; // grados BO1 (-85..+85, negativo = mirar arriba en Quake/BO1)
    bool jump     = false;
    bool sprint   = false;
    bool crouch   = false;
    bool prone    = false;
    bool noclip   = false;
    bool fire     = false;
    bool fireAfterAds = false;
    bool use      = false;
    bool reload   = false;
    bool melee    = false;
    bool ads      = false;
    bool frag     = false;
    bool tactical = false;
    bool scoreboard = false;
    bool swapWeapon = false;
    bool thirdPerson = false;
    bool paused   = false;
};

struct RealPlayerView {
    float origin[3]     = { 0, 0, 0 };  // pies reales (ps.origin)
    float eyePos[3]     = { 0, 0, 60 }; // camara real 1a persona (ps.origin + viewHeightCurrent + bob)
    float vel[3]        = { 0, 0, 0 };
    float viewAngles[3] = { 0, 0, 0 };  // pitch, yaw, roll (grados BO1)
    float viewHeight    = 60.0f;
    float bobCycle      = 0.0f;
    bool  onGround      = false;
    bool  sprinting     = false;
    bool  crouching     = false;
    bool  prone         = false;
    bool  noclip        = false;
    bool  cmActive      = false;

    // Telemetria real del servidor Zombies local (Fase 2b/3)
    bool  serverActive     = false;
    int   roundNumber      = 1;
    int   health           = 0;
    int   maxHealth        = 100;
    int   score            = 0;
    int   weaponIndex      = 0;
    int   weaponState      = 0;
    int   weaponTime       = 0;
    float adsFrac          = 0.0f;
    float lowHealthAlpha   = 0.0f; // Layer 3: Authentic CG_FadeLowHealthOverlay (cg_newDraw_mp.cpp:1588)
    float damageFlashAlpha = 0.0f; // Layer 1: Brief pain flash on ps.damageEvent (cg_playerstate.cpp:114)
    struct DamageDirSlot {
        float angleDeg = 0.0f;     // playerYaw - hitYaw (cg_draw_indicators.cpp:136)
        float alpha    = 0.0f;     // min(1, 2 - 2*t/maxTime)
    };
    DamageDirSlot damageDirs[4]{}; // Layer 2: Active directional hit_direction.iwi indicators
    int   damageDirCount   = 0;
    int   clipAmmo         = 0;
    int   stockAmmo        = 0;
    int   fragAmmo         = 0;
    int   kills            = 0;
    uint32_t perksMask     = 0;
    char  weaponName[48]   = "";
    char  weaponDisplay[64]= "";
    char  cursorHint[128]  = "";
    int   serverTimeMs     = 0;
    int   activeEnts       = 0;
    int   liveActors       = 0;
    int   sessionState     = 0;
    float nearestActorDist = -1.0f;

    // Fase 4c: Elementos 2D reales del servidor (ps.hud.archival + ps.hud.current + cg_sp_hud + cg_draw_reticles + cg_newDraw_mp)
    static constexpr int kMaxHudElems = 64;
    struct ServerHudElem {
        uint8_t type        = 0;   // 1=TEXT, 2=VALUE, 8=MATERIAL
        uint8_t alignOrg    = 0;   // alignX=(alignOrg>>2)&3, alignY=alignOrg&3
        uint8_t alignScreen = 0;   // horzAlign=(alignScreen>>4)&0xF, vertAlign=alignScreen&0xF
        uint8_t r           = 255;
        uint8_t g           = 255;
        uint8_t b           = 255;
        uint8_t a           = 255;
        float   x           = 0.0f;
        float   y           = 0.0f;
        float   width       = 0.0f;
        float   height      = 0.0f;
        float   rotation    = 0.0f; // degrees CW around element center (CG_DrawReticleSides)
        float   fontScale   = 1.0f;
        float   sort        = 0.0f;
        char    material[64]= "";
        char    text[128]   = "";
    };
    ServerHudElem hudElems[kMaxHudElems]{};
    int hudElemCount = 0;

    // Fase 5b: VisionSet & GfxFog activos (cg_visionsets.cpp + rb_fog.cpp -> Vulkan push constants)
    FilmGrade grade{};
    float visionFilmTint[4]        = { 1.0f, 1.0f, 1.0f, 0.0f };
    float visionFilmParams[4]      = { 1.0f, 1.0f, 0.0f, 0.92f };
    float visionFogColorDensity[4] = { 0.008f, 0.009f, 0.012f, 0.00055f };
    float visionFogStart           = 120.0f;
    char  visionName[64]           = "default";
};

// Ejecuta un tick real de Pmove(&pm) de engine/bgame/bg_pmove.cpp sobre el clipMap_t real!
void StepRealPmove(const PlayerControlInput& in, float dtSec, RealPlayerView& outView);

// Fase 2b/3: Servidor Zombies local real (SV_ClientThink + G_RunFrame 20 Hz + skinning DObj/XAnim)
void ResetLocalServerBeforeReload();
bool RestartCurrentLocalServer();
void AddLocalPlayerTestPoints(int delta);
bool IsLocalServerActive();
bool GetLocalServerSpawnAngles(float& outYawDeg, float& outPitchDeg);
bool StepLocalServerFrame(const PlayerControlInput& in, float dtSec,
                          RealPlayerView& outView, SkinnedFrameData* outSkinned = nullptr);

// Reinicia al jugador en el spawn real del mapa
void ResetPlayerToSpawn();

} // namespace bo1::engine
