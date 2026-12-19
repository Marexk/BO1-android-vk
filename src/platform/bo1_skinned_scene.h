#pragma once

#include "platform/bo1_db_bridge.h"
#include "platform/bo1_engine_runtime.h"
#include <cstdint>
#include <vector>

namespace bo1::engine {

struct SkinnedFrameData {
    std::vector<bo1::BspVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<bo1::DrawBatch> batches;
    uint32_t worldBatchCount = 0; // batches[0..worldBatchCount-1] = opaque world/entities
    uint32_t fxBatchCount    = 0; // batches[worldBatchCount..worldBatchCount+fxBatchCount-1] = alpha-blended FX
    int skinnedEntities = 0;
    int skinnedActors   = 0;
    int skinnedVerts    = 0;
    int skinnedTris     = 0;
    bo1::GpuLightBlock lights{};
};

// Evalua los DObj reales del servidor (G_DObjCalcPose + DObjAnimMat + XSurface weights)
// para zombies, cadaveres, power-ups, script_models vivos, FX de bala y viewmodel animado en 1a persona.
// Debe llamarse con el mutex del servidor tomado (bgs = &level_bgs).
void BuildSkinnedServerSceneLocked(const float cameraPos[3], float dtSec, bool thirdPerson, SkinnedFrameData& out);

// Lee level.round_number desde la VM GSC real del servidor (0 si aun no fue asignada).
int ReadServerRoundNumberLocked();

// Lee el prompt de interaccion real del servidor (ps.cursorHint + ps.cursorHintString -> configstring 419+idx).
void ReadServerCursorHintLocked(char* outBuf, size_t outSize);

// Fase 4c: Lee los hudelem_s activos de ps.hud.archival/current con interpolacion real de BO1
// y agrega la barra de puntos autentica CG_SP_OwnerDraw_MiniScoreboard (cg_sp_hud.cpp).
int ReadServerHudElemsLocked(RealPlayerView::ServerHudElem* outElems, int maxElems);

// Comandos SP de servidor '{' / '}' (CG_SP_ShowViewModelCommand / CG_SP_HideViewModelCommand)
void SetLocalViewmodelHidden(bool hidden);
void SetLocalScoreboardVisible(bool visible);
void ResetScoreBarState();

// Fase 5b: FX reales disparados por la VM cliente CSC (CScr_PlayFX / CScr_PlayLoopedFX / CScr_StopFX)
int  SpawnClientFxLocked(const void* fxEffectDef, const float pos[3], const float dir[3], float repeatDelaySec);
void StopClientFxLocked(int handle);
void ResetClientFxLocked();
void SetBoxDisplayFieldLocked(unsigned field);

} // namespace bo1::engine
