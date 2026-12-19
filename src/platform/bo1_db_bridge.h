#pragma once

#include "platform/bo1_textures.h"
#include <cstdint>
#include <string>
#include <vector>

namespace bo1 {

const std::vector<std::string>& MapBoxDisplayNames();

struct BspVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float color[3];
    float lmUv[2] = { -1.0f, -1.0f }; // UV2 de lightmap del BSP (< 0 = sin lightmap)
    float tangent[4] = { 1.0f, 0.0f, 0.0f, 1.0f }; // xyz = tangent, w = binormalSign
};

struct MaterialTextureSet {
    uint32_t diffuseIdx  = 0; // index in LoadedWorldMesh::textures (0 = neutral fallback)
    uint32_t normalIdx   = 1; // index in LoadedWorldMesh::textures (1 = identity normal 128,128,255,128)
    uint32_t specularIdx = 2; // index in LoadedWorldMesh::textures (2 = default low-spec)
};

struct CubemapTexture {
    uint32_t size = 0; // width == height per face
    float origin[3] = { 0.0f, 0.0f, 0.0f };
    std::vector<uint8_t> faces[6]; // +X,-X,+Y,-Y,+Z,-Z (RGBA8)
};

enum class MaterialRenderMode : uint8_t {
    Opaque     = 0, // depthWrite=ON,  blend=OFF
    AlphaTest  = 1, // depthWrite=ON,  blend=OFF, cutout discard
    AlphaBlend = 2, // depthWrite=OFF, SrcAlpha / InvSrcAlpha (glass, translucent)
    DecalAlpha = 3, // depthWrite=OFF, SrcAlpha / InvSrcAlpha + polygon offset bias
    Additive   = 4, // depthWrite=OFF, SrcAlpha|One / One (chalk wallbuys, halos, glows)
    Multiply   = 5, // depthWrite=OFF, DstColor / Zero (scorch/dirt/stained glass)
};

struct GpuLight {
    float posRadius[4]   = { 0.0f, 0.0f, 0.0f, 0.0f }; // xyz = world pos, w = radius (<=0 = off)
    float colorInt[4]    = { 1.0f, 1.0f, 1.0f, 0.0f }; // rgb = linear color, w = intensity
    float dirCosOuter[4] = { 0.0f, 0.0f, -1.0f, -2.0f }; // xyz = spot dir, w = cosHalfFovOuter (<= -1.5 = omni)
    float spotParams[4]  = { -2.0f, 1.0f, 0.0f, 0.0f };  // x = cosHalfFovInner, y = exponent
};

static constexpr uint32_t kMaxGpuLights = 12u;

struct GpuLightBlock {
    uint32_t lightCount = 0;
    uint32_t pad[3]{};
    GpuLight lights[kMaxGpuLights]{};
    float lightGains[4]{}; // baked, model, direct, emissive
    float materialGains[4]{}; // specular, probe, exterior, time

};

struct DrawBatch {
    uint32_t textureIndex = 0;  // indice en LoadedWorldMesh::materials (0 = fallback)
    uint32_t lightmapIndex = 0; // indice en LoadedWorldMesh::lightmaps (0 = blanco/sin lightmap)
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    MaterialRenderMode renderMode = MaterialRenderMode::Opaque;
    uint8_t sortKey = 0;
    bool cullBack = false;
    uint8_t reflectionProbeIndex = 0; // indice en LoadedWorldMesh::reflectionProbes
};

struct DynamicMeshDef {
    std::string name;
    float boundsMin[3] = { 0.0f, 0.0f, 0.0f };
    float boundsMax[3] = { 0.0f, 0.0f, 0.0f };
    std::vector<DrawBatch> batches; // indices dentro de LoadedWorldMesh::indices
};

struct WeaponInfo {
    std::string internalName;
    std::string displayName;
    int meshIndex = -1;
    int clipSize = 8;
    int maxAmmo = 80;
    int damage = 25;
    int fireTimeMs = 160;
    int reloadTimeMs = 1500;
    bool fullAuto = false;
    float boundsMin[3] = { 0.0f, 0.0f, 0.0f };
    float boundsMax[3] = { 0.0f, 0.0f, 0.0f };
};

// Fase 4c: submodelos GfxBrushModel (models[1..N] de GfxWorld) = puertas, escombros, movers.
// El motor los dibuja con R_AddBrushModelToSceneFromAngles(placement = origen/angulos de la entidad),
// asi que se excluyen del BSP estatico y se transforman cada frame segun la entidad viva del servidor.
struct BrushModelSurfGroup {
    uint32_t textureIndex = 0;
    uint32_t lightmapIndex = 0;
    MaterialRenderMode renderMode = MaterialRenderMode::Opaque;
    uint8_t sortKey = 0;
    uint8_t reflectionProbeIndex = 0;
    std::vector<uint32_t> indices; // indices locales dentro de BrushModelGeom::verts
};

struct BrushModelGeom {
    std::vector<BspVertex> verts;  // posiciones/normales tal como estan en GfxWorld (espacio del submodelo)
    std::vector<BrushModelSurfGroup> groups;
    float boundsMin[3] = { 0.0f, 0.0f, 0.0f };
    float boundsMax[3] = { 0.0f, 0.0f, 0.0f };
};

struct ZombieSpawnPoint {
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float yawRad = 0.0f;
};

struct ClipPlane {
    float normal[3];
    float dist;
};

struct ClipBrush {
    float mins[3];
    float maxs[3];
    int contents;
    uint32_t firstPlane;
    uint32_t planeCount;
};

struct ClipTri {
    float v0[3];
    float v1[3];
    float v2[3];
    float normal[3];
    float mins[3];
    float maxs[3];
};

struct CollisionWorld {
    static constexpr int kGridSize = 64;

    bool valid = false;
    float boundsMin[3] = { 0.0f, 0.0f, 0.0f };
    float boundsMax[3] = { 0.0f, 0.0f, 0.0f };
    float invCellX = 1.0f;
    float invCellY = 1.0f;

    std::vector<ClipBrush> brushes;
    std::vector<ClipPlane> planes;
    std::vector<ClipTri>   tris;

    std::vector<std::vector<uint32_t>> gridBrushes;
    std::vector<std::vector<uint32_t>> gridTris;

    void BuildSpatialGrid();
    bool TraceBox(const float start[3], const float end[3],
                  const float mins[3], const float maxs[3],
                  float& outFraction, float outNormal[3], bool& outStartSolid) const;
    bool TraceRay(const float start[3], const float end[3],
                  float& outFraction, float outNormal[3]) const;
};

struct LoadedWorldMesh {
    bool ok = false;
    std::string zoneName;
    std::string worldName;
    std::string error;

    int elapsedMs = 0;
    int surfaceCount = 0;
    int renderedSurfaces = 0;
    int staticModelInstances = 0;
    int entityModelInstances = 0;
    int xmodelCount = 0;
    int materialCount = 0;
    int imageCount = 0;
    int decodedTextures = 0;
    int missingTextures = 0;

    float spawnPos[3] = { 0.0f, 0.0f, 80.0f };
    float spawnYawRad = 0.0f;
    float boundsMin[3] = { -512.0f, -512.0f, -512.0f };
    float boundsMax[3] = {  512.0f,  512.0f,  512.0f };

    std::vector<BspVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<DrawBatch> batches;            // lotes del mundo estatico
    std::vector<DynamicMeshDef> dynamicMeshes; // armas 1a persona + zombies + props dinamicos
    std::vector<RgbaTexture> textures;         // [0]=neutral, [1]=identityNormal, [2]=defaultSpec, 3..N=images
    std::vector<MaterialTextureSet> materials; // cada DrawBatch::textureIndex indexa aqui (diffuse+normal+spec)
    std::vector<RgbaTexture> lightmaps;        // lightmaps[0] fallback blanco, 1..N = GfxWorld::draw.lightmaps[].secondary
    std::vector<CubemapTexture> reflectionProbes; // reflectionProbes[0] fallback + GfxWorld::draw.reflectionProbes[]

    std::vector<WeaponInfo> weapons;
    std::vector<int> zombieMeshIndices;        // indices en dynamicMeshes
    std::vector<ZombieSpawnPoint> zombieSpawns;

    CollisionWorld collision;
};

// Carga common_zombie.ff + mapa .ff con db_load.cpp, decodifica texturas y extrae malla, armas, zombies y clipMap_t
LoadedWorldMesh LoadMapWorldMesh(const std::string& ffPath,
                                 const std::string& zoneName,
                                 const std::string& mapSlug,
                                 const std::string& bo1DataRoot);

// Fase 3: Resuelve textura Vulkan decodificada de un Material* y XModel* real para skinning DObj/XAnim
uint32_t ResolveMaterialTextureIndex(const void* materialPtr);
const void* ResolveRealXModel(const void* xmodelPtr);
bool ShouldSkipMaterialName(const char* matName);
// Geometria de submodelos (indice = GfxWorld model index = entityState.index.brushmodel). Solo lectura tras la carga.
const std::vector<BrushModelGeom>& GetBrushModelGeometry();
// Resuelve el nombre de imagen .iwi difusa de un Material registrado por nombre (para HUD elems del servidor).
std::string ResolveMaterialDiffuseImageName(const char* matName);
void UnpackBo1NormalAndUv(uint32_t packedNormal, uint32_t packedTexCoord, float outNormal[3], float outUv[2]);
void UnpackBo1Tangent(uint32_t packedTangent, float binormalSign, float outTangent[4]);
uint8_t FindNearestReflectionProbe(const float pos[3]);

// Fase 5c: Iluminacion autentica BO1 (GfxWorld::lightGrid + materiales emisivos/unlit + GfxStateBits + PrimaryLights)
void SampleWorldLightGrid(const float pos[3], float outLinearRgb[3]);
bool IsMaterialEmissive(const void* materialPtr);
// Magnitude of tangent.w selects regular (1), emission mask (2) or dual scroll (3).
float MaterialEffectScale(const void* materialPtr);
MaterialRenderMode ClassifyMaterialRenderMode(const void* materialPtr, uint8_t* outSortKey = nullptr, uint32_t* cullBits = nullptr);
void GatherNearestPrimaryLights(const float camPos[3], GpuLightBlock& inoutLights);

} // namespace bo1
