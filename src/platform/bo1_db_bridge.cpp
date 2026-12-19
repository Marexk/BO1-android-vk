// Puente de runtime Android para la capa real database/ de BO1
// Deserializa multi-zona (common_zombie.ff + mapa .ff) con db_load.cpp, resuelve stubs ',',
// extrae malla 3D (GfxWorld + XModels con LOD inteligente) y colision real (clipMap_t)

#include "platform/bo1_db_bridge.h"
#include "platform/bo1_audio_android.h"

#include <database/database.h>
#include <database/db_file_load.h>
#include <database/db_memory.h>
#include <database/db_registry.h>
#include <database/db_assetnames.h>
#include <database/db_load.h>
#include <gfx_d3d/r_bsp.h>
#include <gfx_d3d/r_reflection_probe.h>
#include <gfx_d3d/r_image.h>
#include <gfx_d3d/r_material.h>
#include <qcommon/cm_load_obj.h>
#include <qcommon/cm_trace.h>
#include <xanim/xmodel.h>
#include <xanim/xanim.h>
#include <qcommon/com_bsp.h>
#include <game/g_bsp.h>
#include <game/pathnode.h>
#include <physics/physpreset_load_obj.h>
#include <physics/physconstraints_load_obj.h>
#include <physics/destructibledef_load_obj.h>
#include <EffectsCore/fx_system.h>
#include <cgame/cg_effects_load_obj.h>
#include <universal/com_stringtable.h>
#include <stringed/stringed_hooks.h>
#include <glass/glass.h>
#include <ddl/ddl_api.h>
#include <gfx_d3d/r_extracam.h>
#include <sound/snd.h>
#include <sound/snd_bank.h>
#include <bgame/bg_weapons.h>
#include <qcommon/common.h>
#include <universal/com_memory.h>
#include <universal/physicalmemory.h>
#include <clientscript/cscr_stringlist.h>

#include <android/log.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <csetjmp>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <ctime>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define DB_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-DB", __VA_ARGS__)
#define DB_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-DB", __VA_ARGS__)
#define DB_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-DB", __VA_ARGS__)

int g_dbTopAssetType = -1;
int skipLoadingMaterialsHack = -1;
bool skipShaderCreationHack = false;
extern const char *(__cdecl *DB_XAssetGetNameHandler[43])(const XAssetHeader *);

namespace bo1 {

namespace {

inline float Dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Clip swept AABB against a convex set of planes (misma matematica que CM_TraceThroughBrush en Quake/BO1)
bool TraceBoxConvexPlanes(const float start[3], const float end[3],
                          const float mins[3], const float maxs[3],
                          const ClipPlane* planes, size_t planeCount,
                          float& inoutFrac, float outNormal[3], bool& outStartSolid) {
    constexpr float kClipEps = 0.125f; // SURFACE_CLIP_EPSILON en Quake/CoD
    float enterFrac = -1.0f;
    float leaveFrac = 1.0f;
    bool startOut = false;
    bool getOut   = false;
    const ClipPlane* clipPlane = nullptr;

    for (size_t i = 0; i < planeCount; ++i) {
        const ClipPlane& pl = planes[i];
        // Desplazar plano segun esquina mas cercana del AABB del jugador
        const float ox = (pl.normal[0] < 0.0f) ? maxs[0] : mins[0];
        const float oy = (pl.normal[1] < 0.0f) ? maxs[1] : mins[1];
        const float oz = (pl.normal[2] < 0.0f) ? maxs[2] : mins[2];
        const float expDist = pl.dist - (pl.normal[0] * ox + pl.normal[1] * oy + pl.normal[2] * oz);

        const float d1 = Dot3(start, pl.normal) - expDist;
        const float d2 = Dot3(end,   pl.normal) - expDist;

        if (d2 > 0.0f) getOut = true;
        if (d1 > 0.0f) startOut = true;

        if (d1 > 0.0f && (d2 >= kClipEps || d2 >= d1)) {
            return false; // Completamente fuera de este semiplano
        }
        if (d1 <= 0.0f && d2 <= 0.0f) {
            continue; // Dentro en ambos extremos
        }

        if (d1 > d2) {
            float f = (d1 - kClipEps) / (d1 - d2);
            if (f < 0.0f) f = 0.0f;
            if (f > enterFrac) {
                enterFrac = f;
                clipPlane = &pl;
            }
        } else {
            float f = (d1 + kClipEps) / (d1 - d2);
            if (f > 1.0f) f = 1.0f;
            if (f < leaveFrac) {
                leaveFrac = f;
            }
        }
    }

    if (!startOut) {
        outStartSolid = true;
        return false;
    }

    if (enterFrac < leaveFrac && enterFrac > -1.0f && enterFrac < inoutFrac) {
        if (enterFrac < 0.0f) enterFrac = 0.0f;
        inoutFrac = enterFrac;
        if (clipPlane) {
            outNormal[0] = clipPlane->normal[0];
            outNormal[1] = clipPlane->normal[1];
            outNormal[2] = clipPlane->normal[2];
        }
        return true;
    }
    return false;
}

bool TraceBoxAgainstBrush(const float start[3], const float end[3],
                          const float mins[3], const float maxs[3],
                          const ClipBrush& b, const std::vector<ClipPlane>& allPlanes,
                          float& inoutFrac, float outNormal[3], bool& outStartSolid) {
    // 6 planos axiales + planos biselados no axiales
    ClipPlane stackPlanes[64];
    const size_t total = 6u + static_cast<size_t>(b.planeCount);
    std::vector<ClipPlane> heapPlanes;
    ClipPlane* p = stackPlanes;
    if (total > 64) {
        heapPlanes.resize(total);
        p = heapPlanes.data();
    }

    p[0] = { { -1.0f,  0.0f,  0.0f }, -b.mins[0] };
    p[1] = { {  1.0f,  0.0f,  0.0f },  b.maxs[0] };
    p[2] = { {  0.0f, -1.0f,  0.0f }, -b.mins[1] };
    p[3] = { {  0.0f,  1.0f,  0.0f },  b.maxs[1] };
    p[4] = { {  0.0f,  0.0f, -1.0f }, -b.mins[2] };
    p[5] = { {  0.0f,  0.0f,  1.0f },  b.maxs[2] };

    for (uint32_t i = 0; i < b.planeCount; ++i) {
        p[6 + i] = allPlanes[b.firstPlane + i];
    }

    return TraceBoxConvexPlanes(start, end, mins, maxs, p, total, inoutFrac, outNormal, outStartSolid);
}

bool TraceBoxAgainstTri(const float start[3], const float end[3],
                        const float mins[3], const float maxs[3],
                        const ClipTri& t,
                        float& inoutFrac, float outNormal[3], bool& outStartSolid) {
    // Cuña convexa de 5 planos (cara frontal, espalda a 6u, 3 biseles de arista)
    ClipPlane p[5];
    const float dFront = Dot3(t.normal, t.v0);
    p[0] = { { t.normal[0], t.normal[1], t.normal[2] }, dFront };
    p[1] = { { -t.normal[0], -t.normal[1], -t.normal[2] }, -dFront + 6.0f };

    const float* verts[3] = { t.v0, t.v1, t.v2 };
    size_t count = 2;
    for (int e = 0; e < 3; ++e) {
        const float* a = verts[e];
        const float* b = verts[(e + 1) % 3];
        const float* c = verts[(e + 2) % 3];
        const float ex = b[0] - a[0], ey = b[1] - a[1], ez = b[2] - a[2];
        // Normal de arista apuntando hacia afuera del triangulo
        float nx = ey * t.normal[2] - ez * t.normal[1];
        float ny = ez * t.normal[0] - ex * t.normal[2];
        float nz = ex * t.normal[1] - ey * t.normal[0];
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len < 1e-4f) continue;
        nx /= len; ny /= len; nz /= len;
        float dist = nx * a[0] + ny * a[1] + nz * a[2];
        // Verificar que el tercer vertice quede del lado interior (<= dist)
        if (nx * c[0] + ny * c[1] + nz * c[2] > dist) {
            nx = -nx; ny = -ny; nz = -nz;
            dist = -dist;
        }
        p[count++] = { { nx, ny, nz }, dist };
    }

    return TraceBoxConvexPlanes(start, end, mins, maxs, p, count, inoutFrac, outNormal, outStartSolid);
}

} // namespace

void CollisionWorld::BuildSpatialGrid() {
    gridBrushes.assign(kGridSize * kGridSize, {});
    gridTris.assign(kGridSize * kGridSize, {});
    if (brushes.empty() && tris.empty()) {
        valid = false;
        return;
    }

    const float spanX = std::max(1.0f, boundsMax[0] - boundsMin[0]);
    const float spanY = std::max(1.0f, boundsMax[1] - boundsMin[1]);
    invCellX = static_cast<float>(kGridSize) / spanX;
    invCellY = static_cast<float>(kGridSize) / spanY;

    auto cellRange = [&](float mn, float mx, float bMin, float invCell, int& c0, int& c1) {
        c0 = static_cast<int>(std::floor((mn - bMin) * invCell));
        c1 = static_cast<int>(std::floor((mx - bMin) * invCell));
        c0 = std::max(0, std::min(kGridSize - 1, c0));
        c1 = std::max(0, std::min(kGridSize - 1, c1));
    };

    for (uint32_t i = 0; i < static_cast<uint32_t>(brushes.size()); ++i) {
        const auto& b = brushes[i];
        int x0, x1, y0, y1;
        cellRange(b.mins[0], b.maxs[0], boundsMin[0], invCellX, x0, x1);
        cellRange(b.mins[1], b.maxs[1], boundsMin[1], invCellY, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                gridBrushes[y * kGridSize + x].push_back(i);
            }
        }
    }

    for (uint32_t i = 0; i < static_cast<uint32_t>(tris.size()); ++i) {
        const auto& t = tris[i];
        int x0, x1, y0, y1;
        cellRange(t.mins[0], t.maxs[0], boundsMin[0], invCellX, x0, x1);
        cellRange(t.mins[1], t.maxs[1], boundsMin[1], invCellY, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                gridTris[y * kGridSize + x].push_back(i);
            }
        }
    }
    valid = true;
}

bool CollisionWorld::TraceBox(const float start[3], const float end[3],
                              const float mins[3], const float maxs[3],
                              float& outFraction, float outNormal[3], bool& outStartSolid) const {
    outFraction = 1.0f;
    outNormal[0] = 0.0f; outNormal[1] = 0.0f; outNormal[2] = 1.0f;
    outStartSolid = false;
    if (!valid) return false;

    float sweepMin[3], sweepMax[3];
    for (int a = 0; a < 3; ++a) {
        sweepMin[a] = std::min(start[a], end[a]) + mins[a] - 1.0f;
        sweepMax[a] = std::max(start[a], end[a]) + maxs[a] + 1.0f;
    }

    int x0 = static_cast<int>(std::floor((sweepMin[0] - boundsMin[0]) * invCellX));
    int x1 = static_cast<int>(std::floor((sweepMax[0] - boundsMin[0]) * invCellX));
    int y0 = static_cast<int>(std::floor((sweepMin[1] - boundsMin[1]) * invCellY));
    int y1 = static_cast<int>(std::floor((sweepMax[1] - boundsMin[1]) * invCellY));
    x0 = std::max(0, std::min(kGridSize - 1, x0));
    x1 = std::max(0, std::min(kGridSize - 1, x1));
    y0 = std::max(0, std::min(kGridSize - 1, y0));
    y1 = std::max(0, std::min(kGridSize - 1, y1));

    bool hit = false;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const auto& bList = gridBrushes[y * kGridSize + x];
            for (uint32_t bi : bList) {
                const auto& b = brushes[bi];
                if (b.maxs[0] < sweepMin[0] || b.mins[0] > sweepMax[0] ||
                    b.maxs[1] < sweepMin[1] || b.mins[1] > sweepMax[1] ||
                    b.maxs[2] < sweepMin[2] || b.mins[2] > sweepMax[2]) {
                    continue;
                }
                if (TraceBoxAgainstBrush(start, end, mins, maxs, b, planes, outFraction, outNormal, outStartSolid)) {
                    hit = true;
                }
            }
            const auto& tList = gridTris[y * kGridSize + x];
            for (uint32_t ti : tList) {
                const auto& t = tris[ti];
                if (t.maxs[0] < sweepMin[0] || t.mins[0] > sweepMax[0] ||
                    t.maxs[1] < sweepMin[1] || t.mins[1] > sweepMax[1] ||
                    t.maxs[2] < sweepMin[2] || t.mins[2] > sweepMax[2]) {
                    continue;
                }
                if (TraceBoxAgainstTri(start, end, mins, maxs, t, outFraction, outNormal, outStartSolid)) {
                    hit = true;
                }
            }
        }
    }
    return hit;
}

bool CollisionWorld::TraceRay(const float start[3], const float end[3],
                              float& outFraction, float outNormal[3]) const {
    constexpr float kZero[3] = { 0.0f, 0.0f, 0.0f };
    bool startSolid = false;
    return TraceBox(start, end, kZero, kZero, outFraction, outNormal, startSolid);
}

} // namespace bo1

namespace {

jmp_buf g_comErrorJmp{};
bool g_comErrorArmed = false;
std::string g_lastComError;

std::vector<void*> g_zoneAllocs;
size_t g_zoneBytes = 0;

std::vector<std::string> g_slStrings;
std::unordered_map<std::string, uint16_t> g_slMap;

struct AssetBucket {
    std::unordered_map<std::string, XAssetHeader> byName;
    int count = 0;
};
AssetBucket g_assets[ASSET_TYPE_COUNT];

// Copias permanentes fuera del bloque temporal 0 (temp) que db_load.cpp reutiliza por cada asset
bool g_hasGfxWorld = false;
GfxWorld g_loadedGfxWorldCopy{};
bool g_hasMapEnts = false;
MapEnts g_loadedMapEntsCopy{};
bool g_hasClipMap = false;
clipMap_t g_loadedClipMapCopy{};
bool g_hasComWorld = false;
bool g_hasGameWorld = false;
std::deque<RawFile> g_rawFilePool;
std::deque<Material> g_materialPool;
std::deque<GfxImage> g_imagePool;
std::deque<XModel>   g_xmodelPool;
std::deque<WeaponVariantDef> g_weaponPool;
std::deque<XAnimParts> g_xanimPool;
std::deque<ComWorld> g_comWorldPool;
std::deque<GameWorldSp> g_gameWorldSpPool;
std::deque<GameWorldMp> g_gameWorldMpPool;
std::deque<PhysPreset> g_physPresetPool;
std::deque<PhysConstraints> g_physConstraintsPool;
std::deque<DestructibleDef> g_destructiblePool;
std::deque<FxEffectDef> g_fxPool;
std::deque<FxImpactTable> g_impactFxPool;
std::deque<StringTable> g_stringTablePool;
std::deque<LocalizeEntry> g_localizePool;
std::deque<Glasses> g_glassesPool;
std::deque<ddlRoot_t> g_ddlPool;
std::deque<XGlobals> g_xglobalsPool;
std::deque<SndBank> g_sndBankPool;
std::deque<SndPatch> g_sndPatchPool;
std::deque<SndDriverGlobals> g_sndGlobalsPool;
std::deque<Font_s> g_fontPool;
std::deque<menuDef_t> g_menuPool;
std::deque<MenuList> g_menuListPool;
std::deque<XAssetEntryPoolEntry> g_assetEntryPool;
std::unordered_map<std::string, XAssetEntryPoolEntry*> g_assetEntriesByKey[ASSET_TYPE_COUNT];
std::string g_activeDataRoot = "/storage/emulated/0/BO1/data";
std::string g_activeMapSlug;
std::string g_loadedZoneNames;
int g_resolvedStubCount = 0;

// Opt in by creating BO1/asset-audit. Keep a durable trace across logcat rotation.
class MapAssetAudit {
    std::mutex lock;
    std::unordered_set<std::string> seen;
    std::string zone;
    FILE* file = nullptr;
public:
    void begin(const std::string& root, const std::string& name) {
        std::lock_guard<std::mutex> guard(lock);
        if (file) std::fclose(file);
        file = std::fopen((root + "/../asset-audit/events.tsv").c_str(), "a");
        seen.clear();
        zone = name;
        if (file) {
            std::fprintf(file, "%s\tbegin\t-\t-\n", zone.c_str());
            std::fflush(file);
        }
    }
    void record(const char* kind, const char* name, const char* context = "-") {
        std::lock_guard<std::mutex> guard(lock);
        if (!file) return;
        std::string key = std::string(kind) + "\t" + (name ? name : "?") + "\t" + (context ? context : "?");
        for (char& c : key) if (c == '\n' || c == '\r') c = ' ';
        if (seen.insert(key).second) {
            std::fprintf(file, "%s\t%s\n", zone.c_str(), key.c_str());
            std::fflush(file);
        }
    }
};
MapAssetAudit audit;

struct SavedEmbeddedTexture {
    int format = 0;
    int resourceSize = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t mapType = 0;
    uint8_t levelCount = 0;
    uint8_t flags = 0;
    std::vector<uint8_t> data;
};
std::unordered_map<std::string, SavedEmbeddedTexture> g_savedEmbeddedTextures;
std::vector<std::array<float, 3>> g_probeOrigins;

std::string ToLowerAssetKey(const char* s) {
    std::string r;
    if (!s) return r;
    r.reserve(std::strlen(s));
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        r.push_back(static_cast<char>(std::tolower(*p)));
    }
    return r;
}

std::unordered_map<const Material*, uint32_t> g_materialToTexIdx;
std::unordered_map<std::string, uint32_t>     g_materialNameToTexIdx;
std::unordered_set<const Material*>           g_materialHasEmissiveMap;
std::unordered_set<const Material*>           g_scrollMaterials;
std::unordered_set<const Material*>           g_waterMaterials;
std::vector<bo1::BrushModelGeom>              g_brushModels;
const GfxWorld*                               g_loadedGfxWorld = nullptr;

void ResetZoneState() {
    g_loadedGfxWorld = nullptr;
    g_materialToTexIdx.clear();
    g_materialNameToTexIdx.clear();
    g_materialHasEmissiveMap.clear();
    g_scrollMaterials.clear();
    g_waterMaterials.clear();
    for (void* p : g_zoneAllocs) {
        std::free(p);
    }
    g_zoneAllocs.clear();
    g_zoneBytes = 0;

    for (int i = 0; i < ASSET_TYPE_COUNT; ++i) {
        g_assets[i].byName.clear();
        g_assets[i].count = 0;
    }
    g_hasGfxWorld = false;
    std::memset(&g_loadedGfxWorldCopy, 0, sizeof(g_loadedGfxWorldCopy));
    g_hasMapEnts = false;
    std::memset(&g_loadedMapEntsCopy, 0, sizeof(g_loadedMapEntsCopy));
    g_hasClipMap = false;
    std::memset(&g_loadedClipMapCopy, 0, sizeof(g_loadedClipMapCopy));
    g_hasComWorld = false;
    std::memset(&comWorld, 0, sizeof(comWorld));
    g_hasGameWorld = false;
    std::memset(&gameWorldMp, 0, sizeof(gameWorldMp));
    g_rawFilePool.clear();
    g_materialPool.clear();
    g_imagePool.clear();
    g_xmodelPool.clear();
    g_weaponPool.clear();
    g_xanimPool.clear();
    g_comWorldPool.clear();
    g_gameWorldSpPool.clear();
    g_gameWorldMpPool.clear();
    g_physPresetPool.clear();
    g_physConstraintsPool.clear();
    g_destructiblePool.clear();
    g_fxPool.clear();
    g_impactFxPool.clear();
    g_stringTablePool.clear();
    g_localizePool.clear();
    g_glassesPool.clear();
    g_ddlPool.clear();
    g_xglobalsPool.clear();
    g_sndBankPool.clear();
    bo1::audio::ClearSoundBanks();
    g_sndPatchPool.clear();
    g_sndGlobalsPool.clear();
    g_fontPool.clear();
    g_menuPool.clear();
    g_menuListPool.clear();
    g_assetEntryPool.clear();
    for (int i = 0; i < ASSET_TYPE_COUNT; ++i) {
        g_assetEntriesByKey[i].clear();
    }
    g_loadedZoneNames.clear();
    g_resolvedStubCount = 0;
    g_lastComError.clear();

    if (g_slStrings.empty()) {
        g_slStrings.emplace_back("");
    }
}

XAssetHeader FindRegisteredAsset(XAssetType type, const char* name) {
    if (type < 0 || type >= ASSET_TYPE_COUNT || !name || !name[0]) return XAssetHeader(nullptr);
    if (name[0] == ',') ++name;
    auto it = g_assets[type].byName.find(ToLowerAssetKey(name));
    if (it != g_assets[type].byName.end()) return it->second;
    return XAssetHeader(nullptr);
}

XAssetHeader RegisterDeserializedAsset(XAssetType type, XAssetHeader header) {
    if (type < 0 || type >= ASSET_TYPE_COUNT) return header;
    auto& bucket = g_assets[type];

    const char* rawName = nullptr;
    if (header.data && DB_XAssetGetNameHandler[type]) {
        rawName = DB_XAssetGetNameHandler[type](&header);
    }

    // En BO1 FastFiles, cualquier asset referenciado desde common_zombie.ff viene como stub con prefijo ','
    const bool isStub = (rawName && rawName[0] == ',');
    const char* cleanName = isStub ? (rawName + 1) : rawName;
    std::string key = (cleanName && cleanName[0]) ? ToLowerAssetKey(cleanName) : std::string();

    if (isStub && !key.empty()) {
        auto it = bucket.byName.find(key);
        if (it != bucket.byName.end() && it->second.data) {
            ++g_resolvedStubCount;
            return it->second; // Resolver al asset real cargado de common_zombie.ff!
        }
    }

    ++bucket.count;

    // Copiar headers clave fuera de block[0] (temp) antes de que el siguiente asset lo sobrescriba
    if (type == ASSET_TYPE_GFXWORLD && header.gfxWorld && !isStub) {
        g_loadedGfxWorldCopy = *header.gfxWorld;
        g_hasGfxWorld = true;
        header.gfxWorld = &g_loadedGfxWorldCopy;
    } else if (type == ASSET_TYPE_MAP_ENTS && header.mapEnts && !isStub) {
        g_loadedMapEntsCopy = *header.mapEnts;
        g_hasMapEnts = true;
        header.mapEnts = &g_loadedMapEntsCopy;
    } else if ((type == ASSET_TYPE_CLIPMAP || type == ASSET_TYPE_CLIPMAP_PVS) && header.clipMap && !isStub) {
        g_loadedClipMapCopy = *header.clipMap;
        // Copiar directamente al singleton real ::cm usado por engine/qcommon/cm_trace.cpp!
        cm = *header.clipMap;
        g_hasClipMap = true;
        header.clipMap = &cm;
    } else if (type == ASSET_TYPE_RAWFILE && header.rawfile) {
        g_rawFilePool.push_back(*header.rawfile);
        header.rawfile = &g_rawFilePool.back();
    } else if (type == ASSET_TYPE_MATERIAL && header.material) {
        g_materialPool.push_back(*header.material);
        header.material = &g_materialPool.back();
    } else if (type == ASSET_TYPE_IMAGE && header.image) {
        g_imagePool.push_back(*header.image);
        header.image = &g_imagePool.back();
    } else if (type == ASSET_TYPE_XMODEL && header.model) {
        g_xmodelPool.push_back(*header.model);
        header.model = &g_xmodelPool.back();
    } else if (type == ASSET_TYPE_WEAPON && header.weapon) {
        g_weaponPool.push_back(*header.weapon);
        header.weapon = &g_weaponPool.back();
    } else if (type == ASSET_TYPE_XANIMPARTS && header.parts) {
        g_xanimPool.push_back(*header.parts);
        header.parts = &g_xanimPool.back();
    } else if (type == ASSET_TYPE_COMWORLD && header.comWorld && !isStub) {
        comWorld = *header.comWorld;
        comWorld.isInUse = 1;
        g_hasComWorld = true;
        header.comWorld = &comWorld;
    } else if (type == ASSET_TYPE_GAMEWORLD_SP && header.gameWorldSp && !isStub) {
        gameWorldMp.name = header.gameWorldSp->name;
        gameWorldMp.path = header.gameWorldSp->path;
        gameWorldCurrent = &gameWorldMp;
        g_hasGameWorld = true;
        header.gameWorldMp = &gameWorldMp;
    } else if (type == ASSET_TYPE_GAMEWORLD_MP && header.gameWorldMp && !isStub) {
        gameWorldMp = *header.gameWorldMp;
        gameWorldCurrent = &gameWorldMp;
        g_hasGameWorld = true;
        header.gameWorldMp = &gameWorldMp;
    } else if (type == ASSET_TYPE_PHYSPRESET && header.physPreset) {
        g_physPresetPool.push_back(*header.physPreset);
        header.physPreset = &g_physPresetPool.back();
    } else if (type == ASSET_TYPE_PHYSCONSTRAINTS && header.physConstraints) {
        g_physConstraintsPool.push_back(*header.physConstraints);
        header.physConstraints = &g_physConstraintsPool.back();
    } else if (type == ASSET_TYPE_DESTRUCTIBLEDEF && header.destructibleDef) {
        g_destructiblePool.push_back(*header.destructibleDef);
        header.destructibleDef = &g_destructiblePool.back();
    } else if (type == ASSET_TYPE_FX && header.fx) {
        g_fxPool.push_back(*header.fx);
        header.fx = &g_fxPool.back();
    } else if (type == ASSET_TYPE_IMPACT_FX && header.impactFx) {
        g_impactFxPool.push_back(*header.impactFx);
        header.impactFx = &g_impactFxPool.back();
    } else if (type == ASSET_TYPE_STRINGTABLE && header.stringTable) {
        g_stringTablePool.push_back(*header.stringTable);
        header.stringTable = &g_stringTablePool.back();
    } else if (type == ASSET_TYPE_LOCALIZE_ENTRY && header.localize) {
        g_localizePool.push_back(*header.localize);
        header.localize = &g_localizePool.back();
    } else if (type == ASSET_TYPE_GLASSES && header.glasses) {
        g_glassesPool.push_back(*header.glasses);
        header.glasses = &g_glassesPool.back();
    } else if (type == ASSET_TYPE_DDL && header.ddlRoot) {
        g_ddlPool.push_back(*header.ddlRoot);
        header.ddlRoot = &g_ddlPool.back();
    } else if (type == ASSET_TYPE_FONT && header.font && !isStub) {
        g_fontPool.push_back(*header.font);
        header.font = &g_fontPool.back();
    } else if (type == ASSET_TYPE_MENU && header.menu && !isStub) {
        g_menuPool.push_back(*header.menu);
        header.menu = &g_menuPool.back();
    } else if (type == ASSET_TYPE_MENULIST && header.menuList && !isStub) {
        g_menuListPool.push_back(*header.menuList);
        header.menuList = &g_menuListPool.back();
    } else if (type == ASSET_TYPE_XGLOBALS && header.xGlobals) {
        g_xglobalsPool.push_back(*header.xGlobals);
        header.xGlobals = &g_xglobalsPool.back();
    } else if (type == ASSET_TYPE_SOUND && header.sound) {
        g_sndBankPool.push_back(*header.sound);
        header.sound = &g_sndBankPool.back();
    } else if (type == ASSET_TYPE_SOUND_PATCH && header.soundPatch) {
        g_sndPatchPool.push_back(*header.soundPatch);
        header.soundPatch = &g_sndPatchPool.back();
    } else if (type == ASSET_TYPE_SNDDRIVER_GLOBALS && header.sndDriverGlobals) {
        g_sndGlobalsPool.push_back(*header.sndDriverGlobals);
        header.sndDriverGlobals = &g_sndGlobalsPool.back();
    }

    if (!key.empty()) {
        // Nunca pisar un asset real con un stub vacio
        if (!isStub || bucket.byName.find(key) == bucket.byName.end()) {
            bucket.byName[key] = header;
            XAssetEntryPoolEntry*& slot = g_assetEntriesByKey[type][key];
            if (!slot) {
                g_assetEntryPool.emplace_back();
                slot = &g_assetEntryPool.back();
                std::memset(slot, 0, sizeof(*slot));
            }
            slot->entry.asset.type = type;
            slot->entry.asset.header = header;
            slot->entry.inuse = true;
        }
    }
    return header;
}

bool ShouldSkipMaterial(const char* name) {
    if (!name || !name[0]) return false;
    auto has = [&](const char* needle) { return strcasestr(name, needle) != nullptr; };
    // Collision materials include playerclip, weaponclip and clip_*.
    // A clipboard is a visible prop with a real color map.
    const bool collision = has("clip") && !has("clipboard");
    return has("sky") || collision || has("caulk") || has("nodraw") ||
           has("trigger") || has("portal") || has("hint") || has("origin") ||
           has("shadowcaster") || has("lightgrid") || has("occlusion") ||
           has("fog") || has("decal_shadow") || has("invisible") ||
           has("water_volume");
}

// Authentic BO1 R_HashString() sampler nameHash constants (r_utils.cpp:47, r_material_load_obj.cpp:6032)
constexpr uint32_t kHashColorMap       = 0xA0AB1041u;
constexpr uint32_t kHashColorMap00     = 0x77B02241u;
constexpr uint32_t kHashColorMap1      = 0xB60D1850u;
constexpr uint32_t kHashDiffuseSampler = 0x25D709F9u;
constexpr uint32_t kHashEmissiveMap    = 0x34614347u;
constexpr uint32_t kHashNormalMap      = 0x59D30D0Fu;
constexpr uint32_t kHashSpecularMap    = 0x34ECCCB3u;
constexpr uint32_t kHashCosinePowerMap = 0x1E8CAD9Eu;
constexpr uint32_t kHashAlphaMap       = 0x0A301628u;
constexpr uint32_t kHashAttenuationMap = 0x2EA1B51Eu;
constexpr uint32_t kHashRevealMap      = 0x34D849D5u;
constexpr uint32_t kHashOcclusionMap   = 0x6001F931u;
constexpr uint32_t kHashCamoMap        = 0x71B24D9Cu;
constexpr uint32_t kHashCamoMaskMap    = 0x77151208u;

const Material* ResolveRealMaterial(const Material* mat) {
    if (!mat) return nullptr;
    if (mat->info.name && mat->info.name[0] == ',') {
        XAssetHeader realMat = FindRegisteredAsset(ASSET_TYPE_MATERIAL, mat->info.name + 1);
        if (realMat.material && realMat.material != mat && realMat.material->textureCount > 0) {
            return realMat.material;
        }
    }
    return mat;
}

const GfxImage* PickImageByHashOrSemantic(const Material* mat, uint32_t targetHash, uint8_t fallbackSemantic, uint32_t excludeHash = 0u) {
    mat = ResolveRealMaterial(mat);
    if (!mat || !mat->textureTable || mat->textureCount == 0) return nullptr;
    auto resolveImg = [](const GfxImage* img) -> const GfxImage* {
        if (!img) return nullptr;
        if (img->name && img->name[0] == ',') {
            XAssetHeader realImg = FindRegisteredAsset(ASSET_TYPE_IMAGE, img->name + 1);
            if (realImg.image) return realImg.image;
        }
        return img;
    };
    for (unsigned int i = 0; i < mat->textureCount; ++i) {
        const MaterialTextureDef& td = mat->textureTable[i];
        if (td.semantic == 11) continue;
        if (td.nameHash == targetHash) {
            const GfxImage* img = resolveImg(td.u.image);
            if (img && (img->mapType == 3 || img->mapType == 0)) return img;
        }
    }
    if (fallbackSemantic != 0xFFu) {
        for (unsigned int i = 0; i < mat->textureCount; ++i) {
            const MaterialTextureDef& td = mat->textureTable[i];
            if (td.semantic == 11 || td.nameHash == excludeHash) continue;
            if (td.semantic == fallbackSemantic) {
                const GfxImage* img = resolveImg(td.u.image);
                if (img && (img->mapType == 3 || img->mapType == 0)) return img;
            }
        }
    }
    return nullptr;
}

const GfxImage* PickDiffuseImage(const Material* mat) {
    mat = ResolveRealMaterial(mat);
    if (!mat || !mat->textureTable || mat->textureCount == 0) return nullptr;

    auto resolveImg = [](const GfxImage* img) -> const GfxImage* {
        if (!img) return nullptr;
        if (img->name && img->name[0] == ',') {
            XAssetHeader realImg = FindRegisteredAsset(ASSET_TYPE_IMAGE, img->name + 1);
            if (realImg.image) return realImg.image;
        }
        return img;
    };

    // Pass 1: exact BO1 colorMap nameHash (0xA0AB1041).
    // Note: textureTable is sorted ascending by nameHash, so cosinePowerMap (0x1E8CAD9E),
    // alphaMap (0x0A301628), camoMap (0x71B24D9C), etc. sort BEFORE colorMap!
    for (unsigned int i = 0; i < mat->textureCount; ++i) {
        const MaterialTextureDef& td = mat->textureTable[i];
        if (td.semantic == 11) continue;
        if (td.nameHash == kHashColorMap) {
            const GfxImage* img = resolveImg(td.u.image);
            if (img && (img->mapType == 3 || img->mapType == 0)) return img;
        }
    }

    // Pass 2: multi-layer colorMap00 / colorMap1 / TS_COLOR0_MAP (semantic 12)
    for (unsigned int i = 0; i < mat->textureCount; ++i) {
        const MaterialTextureDef& td = mat->textureTable[i];
        if (td.semantic == 11) continue;
        if (td.nameHash == kHashColorMap00 || td.nameHash == kHashColorMap1 || td.semantic == 12) {
            const GfxImage* img = resolveImg(td.u.image);
            if (img && (img->mapType == 3 || img->mapType == 0)) return img;
        }
    }

    // Character, pressure suit and TV materials bind the color texture here.
    // Use the serialized binding before trying to infer a role from the filename.
    if (const auto* color = PickImageByHashOrSemantic(mat, kHashDiffuseSampler, 0xFFu))
        return color;

    // Pass 3: emissiveMap for purely emissive materials (cameraRegion == 2) that have no colorMap
    if (mat->cameraRegion == 2) {
        for (unsigned int i = 0; i < mat->textureCount; ++i) {
            const MaterialTextureDef& td = mat->textureTable[i];
            if (td.semantic == 11) continue;
            if (td.nameHash == kHashEmissiveMap) {
                const GfxImage* img = resolveImg(td.u.image);
                if (img && (img->mapType == 3 || img->mapType == 0)) return img;
            }
        }
    }

    // Pass 4: safe fallback excluding all known non-diffuse semantics/hashes (cosinePowerMap, normalMap, etc.)
    for (unsigned int i = 0; i < mat->textureCount; ++i) {
        const MaterialTextureDef& td = mat->textureTable[i];
        if (td.semantic == 5 || td.semantic == 8 || td.semantic == 11 || td.semantic == 28) continue;
        if (td.nameHash == kHashCosinePowerMap || td.nameHash == kHashNormalMap ||
            td.nameHash == kHashSpecularMap    || td.nameHash == kHashAlphaMap ||
            td.nameHash == kHashAttenuationMap || td.nameHash == kHashRevealMap ||
            td.nameHash == kHashOcclusionMap   || td.nameHash == kHashCamoMap ||
            td.nameHash == kHashCamoMaskMap) {
            continue;
        }
        const GfxImage* img = resolveImg(td.u.image);
        if (!img || (img->mapType != 3 && img->mapType != 0) || !img->name) continue;
        const char* n = img->name;
        const size_t len = std::strlen(n);
        const bool auxiliary = len >= 2 && (!strcasecmp(n + len - 2, "_n") ||
                                            !strcasecmp(n + len - 2, "_s"));
        if (strcasestr(n, "normal") || auxiliary ||
            strcasestr(n, "identity") || strcasestr(n, "spec") || strcasestr(n, "cosine") ||
            strcasestr(n, "gloss")) {
            continue;
        }
        return img;
    }
    return nullptr;
}

bool ParseSpawnFromMapEnts(const MapEnts* ents, float outPos[3], float& outYawRad) {
    if (!ents || !ents->entityString || ents->numEntityChars <= 0) return false;
    const char* s = ents->entityString;
    const char* end = s + ents->numEntityChars;

    auto extractField = [](const std::string& block, const char* key, std::string& val) -> bool {
        std::string needle = std::string("\"") + key + "\"";
        size_t pos = block.find(needle);
        if (pos == std::string::npos) return false;
        size_t q1 = block.find('"', pos + needle.size());
        if (q1 == std::string::npos) return false;
        size_t q2 = block.find('"', q1 + 1);
        if (q2 == std::string::npos) return false;
        val = block.substr(q1 + 1, q2 - q1 - 1);
        return true;
    };

    const char* p = s;
    int bestPriority = 999;
    float bestPos[3] = {0, 0, 0};
    float bestYaw = 0.0f;

    while (p < end) {
        const char* open = static_cast<const char*>(std::memchr(p, '{', static_cast<size_t>(end - p)));
        if (!open) break;
        const char* close = static_cast<const char*>(std::memchr(open, '}', static_cast<size_t>(end - open)));
        if (!close) break;

        std::string block(open, static_cast<size_t>(close - open + 1));
        std::string cls;
        if (extractField(block, "classname", cls)) {
            int prio = 999;
            if (cls == "info_player_start") prio = 1;
            else if (cls == "info_coop_player_start") prio = 2;
            else if (cls == "info_player_respawn") prio = 3;
            else if (cls.find("player_spawn") != std::string::npos) prio = 4;

            if (prio < bestPriority) {
                std::string originStr;
                if (extractField(block, "origin", originStr)) {
                    float ox = 0, oy = 0, oz = 0;
                    if (std::sscanf(originStr.c_str(), "%f %f %f", &ox, &oy, &oz) == 3) {
                        bestPriority = prio;
                        // En BO1 spawnPos representa los PIES del jugador (origin + 4u margen)
                        bestPos[0] = ox;
                        bestPos[1] = oy;
                        bestPos[2] = oz + 4.0f;
                        std::string angStr;
                        if (extractField(block, "angles", angStr)) {
                            float ap = 0, ay = 0, ar = 0;
                            if (std::sscanf(angStr.c_str(), "%f %f %f", &ap, &ay, &ar) >= 2) {
                                bestYaw = ay * (3.14159265f / 180.0f);
                            }
                        }
                        if (prio == 1) break;
                    }
                }
            }
        }
        p = close + 1;
    }

    if (bestPriority < 999) {
        outPos[0] = bestPos[0];
        outPos[1] = bestPos[1];
        outPos[2] = bestPos[2];
        outYawRad = bestYaw;
        return true;
    }
    return false;
}

// Formulas exactas de engine/universal/com_pack.cpp para XModel (GfxPackedVertex)
inline void UnpackBo1TexCoords(uint32_t packed, float outUv[2]) {
    const uint32_t hi = (packed >> 16) & 0xFFFFu;
    const uint32_t lo =  packed        & 0xFFFFu;
    uint32_t uBits = hi
        ? (((hi << 16) & 0x80000000u) | (((((hi << 14) & 0x0FFFC000u) - (~(hi << 14) & 0x10000000u)) ^ 0x80000000u) >> 1))
        : 0u;
    uint32_t vBits = lo
        ? (((lo << 16) & 0x80000000u) | (((((lo << 14) & 0x0FFFC000u) - (~(lo << 14) & 0x10000000u)) ^ 0x80000000u) >> 1))
        : 0u;
    std::memcpy(&outUv[0], &uBits, 4);
    std::memcpy(&outUv[1], &vBits, 4);
}

inline void UnpackBo1UnitVec(const PackedUnitVec& in, float out[3]) {
    const float scale = (static_cast<float>(in.array[3]) + 192.0f) / 32385.0f;
    out[0] = (static_cast<float>(in.array[0]) - 127.0f) * scale;
    out[1] = (static_cast<float>(in.array[1]) - 127.0f) * scale;
    out[2] = (static_cast<float>(in.array[2]) - 127.0f) * scale;
}

inline void AnglesToAxis(float pitchDeg, float yawDeg, float rollDeg, float axis[3][3]) {
    constexpr float kDegToRad = 3.14159265f / 180.0f;
    const float sp = std::sin(pitchDeg * kDegToRad), cp = std::cos(pitchDeg * kDegToRad);
    const float sy = std::sin(yawDeg   * kDegToRad), cy = std::cos(yawDeg   * kDegToRad);
    const float sr = std::sin(rollDeg  * kDegToRad), cr = std::cos(rollDeg  * kDegToRad);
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

struct EntModelPlacement {
    std::string modelName;
    float origin[3];
    float axis[3][3];
    float scale;
};

std::vector<EntModelPlacement> ParseModelEntitiesFromMapEnts(const MapEnts* ents) {
    std::vector<EntModelPlacement> result;
    if (!ents || !ents->entityString || ents->numEntityChars <= 0) return result;
    const char* s = ents->entityString;
    const char* end = s + ents->numEntityChars;

    auto extractField = [](const std::string& block, const char* key, std::string& val) -> bool {
        std::string needle = std::string("\"") + key + "\"";
        size_t pos = block.find(needle);
        if (pos == std::string::npos) return false;
        size_t q1 = block.find('"', pos + needle.size());
        if (q1 == std::string::npos) return false;
        size_t q2 = block.find('"', q1 + 1);
        if (q2 == std::string::npos) return false;
        val = block.substr(q1 + 1, q2 - q1 - 1);
        return true;
    };

    const char* p = s;
    while (p < end) {
        const char* open = static_cast<const char*>(std::memchr(p, '{', static_cast<size_t>(end - p)));
        if (!open) break;
        const char* close = static_cast<const char*>(std::memchr(open, '}', static_cast<size_t>(end - open)));
        if (!close) break;

        std::string block(open, static_cast<size_t>(close - open + 1));
        std::string modelName, originStr, cls;
        if (extractField(block, "model", modelName) &&
            !modelName.empty() && modelName[0] != '*' &&
            extractField(block, "origin", originStr)) {
            extractField(block, "classname", cls);
            // Fase 3c: script_model (barreras, puertas comprables, caja, maquinas) ahora se renderizan
            // en tiempo real desde g_entities (ET_SCRIPTMOVER) sin duplicado estatico en el BSP!
            // Script spawn templates and path nodes describe potential objects.
            // Their live instances are drawn from server entities, not baked here.
            if (cls != "script_model" && cls != "script_struct" && cls != "info_vehicle_node" &&
                cls.find("trigger") == std::string::npos &&
                cls.find("actor") == std::string::npos) {
                EntModelPlacement mp{};
                mp.modelName = modelName;
                mp.scale = 1.0f;
                if (std::sscanf(originStr.c_str(), "%f %f %f", &mp.origin[0], &mp.origin[1], &mp.origin[2]) == 3) {
                    float ap = 0, ay = 0, ar = 0;
                    std::string angStr, scaleStr;
                    if (extractField(block, "angles", angStr)) {
                        std::sscanf(angStr.c_str(), "%f %f %f", &ap, &ay, &ar);
                    }
                    if (extractField(block, "modelscale", scaleStr)) {
                        float sc = 1.0f;
                        if (std::sscanf(scaleStr.c_str(), "%f", &sc) == 1 && sc > 0.01f && sc < 50.0f) mp.scale = sc;
                    }
                    AnglesToAxis(ap, ay, ar, mp.axis);
                    result.push_back(std::move(mp));
                }
            }
        }
        p = close + 1;
    }
    return result;
}

void CollectLeafBrushNodeBrushes(const clipMap_t* cm, int nodeIdx,
                                 std::vector<uint8_t>& visitedNode,
                                 std::vector<uint8_t>& usedBrush) {
    if (nodeIdx < 0 || static_cast<unsigned int>(nodeIdx) >= cm->leafbrushNodesCount) return;
    if (visitedNode[nodeIdx]) return;
    visitedNode[nodeIdx] = 1;

    const cLeafBrushNode_s& node = cm->leafbrushNodes[nodeIdx];
    if (node.leafBrushCount > 0) {
        if (node.data.leaf.brushes) {
            for (int k = 0; k < node.leafBrushCount; ++k) {
                const uint16_t bIdx = node.data.leaf.brushes[k];
                if (bIdx < cm->numBrushes) usedBrush[bIdx] = 1;
            }
        }
        return;
    }
    if (node.leafBrushCount < 0) {
        CollectLeafBrushNodeBrushes(cm, nodeIdx + 1, visitedNode, usedBrush);
    }
    if (node.data.children.childOffset[0] > 0) {
        CollectLeafBrushNodeBrushes(cm, nodeIdx + node.data.children.childOffset[0], visitedNode, usedBrush);
    }
    if (node.data.children.childOffset[1] > 0) {
        CollectLeafBrushNodeBrushes(cm, nodeIdx + node.data.children.childOffset[1], visitedNode, usedBrush);
    }
}

void ParseGameplayEntitiesFromMapEnts(const MapEnts* ents, bo1::LoadedWorldMesh& out) {
    if (!ents || !ents->entityString || ents->numEntityChars <= 0) return;
    const char* s = ents->entityString;
    const char* end = s + ents->numEntityChars;

    auto extractField = [](const std::string& block, const char* key, std::string& val) -> bool {
        std::string needle = std::string("\"") + key + "\"";
        size_t pos = block.find(needle);
        if (pos == std::string::npos) return false;
        size_t q1 = block.find('"', pos + needle.size());
        if (q1 == std::string::npos) return false;
        size_t q2 = block.find('"', q1 + 1);
        if (q2 == std::string::npos) return false;
        val = block.substr(q1 + 1, q2 - q1 - 1);
        return true;
    };

    // Fase 4c: las interacciones (perks, caja, armas de pared, puertas) las ejecuta el GSC real
    // del servidor (_zombiemode_*.gsc). Aqui solo se extraen spawners para diagnostico.
    const char* p = s;
    while (p < end) {
        const char* open = static_cast<const char*>(std::memchr(p, '{', static_cast<size_t>(end - p)));
        if (!open) break;
        const char* close = static_cast<const char*>(std::memchr(open, '}', static_cast<size_t>(end - open)));
        if (!close) break;

        std::string block(open, static_cast<size_t>(close - open + 1));
        std::string originStr;
        if (extractField(block, "origin", originStr)) {
            float pos[3] = {0, 0, 0};
            if (std::sscanf(originStr.c_str(), "%f %f %f", &pos[0], &pos[1], &pos[2]) == 3) {
                std::string cls, tname, model, notew, zweapon;
                extractField(block, "classname", cls);
                extractField(block, "targetname", tname);
                extractField(block, "model", model);
                extractField(block, "script_noteworthy", notew);
                extractField(block, "zombie_weapon_upgrade", zweapon);

                std::string all = ToLowerAssetKey((cls + " " + tname + " " + model + " " + notew).c_str());

                // 1. Spawners de zombies reales del mapa
                if (all.find("actor_zombie") != std::string::npos ||
                    all.find("zombie_spawner") != std::string::npos ||
                    (cls == "script_struct" && (tname.find("spawner") != std::string::npos ||
                                                notew.find("spawn") != std::string::npos))) {
                    bo1::ZombieSpawnPoint zp{};
                    zp.pos[0] = pos[0]; zp.pos[1] = pos[1]; zp.pos[2] = pos[2] + 4.0f;
                    std::string angStr;
                    if (extractField(block, "angles", angStr)) {
                        float ap = 0, ay = 0, ar = 0;
                        if (std::sscanf(angStr.c_str(), "%f %f %f", &ap, &ay, &ar) >= 2) {
                            zp.yawRad = ay * (3.14159265f / 180.0f);
                        }
                    }
                    out.zombieSpawns.push_back(zp);
                }

            }
        }
        p = close + 1;
    }
    DB_LOGI("[MAPENTS GAME] spawners=%zu", out.zombieSpawns.size());
}

void ExtractClipMapGeometry(const clipMap_t* cm, const MapEnts* mapEnts, bo1::CollisionWorld& out) {
    if (!cm) return;
    out.brushes.clear();
    out.planes.clear();
    out.tris.clear();

    bool hasBounds = false;
    auto expandBounds = [&](const float mn[3], const float mx[3]) {
        if (!hasBounds) {
            for (int a = 0; a < 3; ++a) { out.boundsMin[a] = mn[a]; out.boundsMax[a] = mx[a]; }
            hasBounds = true;
        } else {
            for (int a = 0; a < 3; ++a) {
                if (mn[a] < out.boundsMin[a]) out.boundsMin[a] = mn[a];
                if (mx[a] > out.boundsMax[a]) out.boundsMax[a] = mx[a];
            }
        }
    };

    // MASK_PLAYERSOLID esencial: CONTENTS_SOLID(0x1) | CONTENTS_GLASS(0x10) | CONTENTS_PLAYERCLIP(0x10000)
    constexpr int kPlayerSolidMask = 0x00010011;

    // CRITICO: Recolectar SOLO los brushes que pertenecen a los leafs del mundo (cmodels[0])!
    // Los submodelos (cmodels[1..N]: puertas, escombros, elevadores) estan en espacio local cerca de (0,0,0)
    // y meterlos directamente creaba paredes invisibles fantasma en el lobby!
    std::vector<uint8_t> usedWorldBrush(cm->numBrushes, 0);
    if (cm->leafs && cm->numLeafs > 0 && cm->leafbrushNodes && cm->leafbrushNodesCount > 0) {
        std::vector<uint8_t> visitedNode(cm->leafbrushNodesCount, 0);
        for (unsigned int l = 0; l < cm->numLeafs; ++l) {
            const cLeaf_s& leaf = cm->leafs[l];
            if ((leaf.brushContents & kPlayerSolidMask) == 0) continue;
            if (leaf.leafBrushNode >= 0 && static_cast<unsigned int>(leaf.leafBrushNode) < cm->leafbrushNodesCount) {
                CollectLeafBrushNodeBrushes(cm, leaf.leafBrushNode, visitedNode, usedWorldBrush);
            }
        }
    } else {
        std::fill(usedWorldBrush.begin(), usedWorldBrush.end(), 1);
    }

    if (cm->brushes && cm->numBrushes > 0) {
        out.brushes.reserve(cm->numBrushes);
        for (unsigned int i = 0; i < cm->numBrushes; ++i) {
            if (!usedWorldBrush[i]) continue;
            const cbrush_t& src = cm->brushes[i];
            if ((src.contents & kPlayerSolidMask) == 0) continue;
            if (src.maxs[0] <= src.mins[0] || src.maxs[1] <= src.mins[1] || src.maxs[2] <= src.mins[2]) continue;

            bo1::ClipBrush dst{};
            for (int a = 0; a < 3; ++a) {
                dst.mins[a] = src.mins[a];
                dst.maxs[a] = src.maxs[a];
            }
            dst.contents = src.contents;
            dst.firstPlane = static_cast<uint32_t>(out.planes.size());
            dst.planeCount = 0;

            if (src.sides && src.numsides > 0 && src.numsides < 256) {
                for (unsigned int s = 0; s < src.numsides; ++s) {
                    const cplane_s* pl = src.sides[s].plane;
                    if (!pl) continue;
                    const float lenSq = pl->normal[0]*pl->normal[0] + pl->normal[1]*pl->normal[1] + pl->normal[2]*pl->normal[2];
                    if (lenSq < 0.5f || lenSq > 1.5f) continue;
                    out.planes.push_back({ { pl->normal[0], pl->normal[1], pl->normal[2] }, pl->dist });
                    ++dst.planeCount;
                }
            }
            expandBounds(dst.mins, dst.maxs);
            out.brushes.push_back(dst);
        }
    }

    // Agregar colision solida AABB a las maquinas de perks y caja misteriosa (script_models solidos)
    int propBoxes = 0;
    if (mapEnts) {
        const auto entProps = ParseModelEntitiesFromMapEnts(mapEnts);
        for (const auto& ep : entProps) {
            std::string ml = ToLowerAssetKey(ep.modelName.c_str());
            if (ml.find("vending_") == std::string::npos &&
                ml.find("treasure_chest") == std::string::npos &&
                ml.find("packapunch") == std::string::npos) {
                continue;
            }
            XAssetHeader h = FindRegisteredAsset(ASSET_TYPE_XMODEL, ep.modelName.c_str());
            if (!h.model) continue;
            // Transformar las 8 esquinas del AABB del XModel a espacio mundo
            float wMin[3] = {  1e9f,  1e9f,  1e9f };
            float wMax[3] = { -1e9f, -1e9f, -1e9f };
            for (int cx = 0; cx < 2; ++cx) {
                for (int cy = 0; cy < 2; ++cy) {
                    for (int cz = 0; cz < 2; ++cz) {
                        const float lx = (cx ? h.model->maxs[0] : h.model->mins[0]) * ep.scale;
                        const float ly = (cy ? h.model->maxs[1] : h.model->mins[1]) * ep.scale;
                        const float lz = (cz ? h.model->maxs[2] : h.model->mins[2]) * ep.scale;
                        const float wx = ep.origin[0] + lx * ep.axis[0][0] + ly * ep.axis[1][0] + lz * ep.axis[2][0];
                        const float wy = ep.origin[1] + lx * ep.axis[0][1] + ly * ep.axis[1][1] + lz * ep.axis[2][1];
                        const float wz = ep.origin[2] + lx * ep.axis[0][2] + ly * ep.axis[1][2] + lz * ep.axis[2][2];
                        if (wx < wMin[0]) wMin[0] = wx; if (wx > wMax[0]) wMax[0] = wx;
                        if (wy < wMin[1]) wMin[1] = wy; if (wy > wMax[1]) wMax[1] = wy;
                        if (wz < wMin[2]) wMin[2] = wz; if (wz > wMax[2]) wMax[2] = wz;
                    }
                }
            }
            if (wMax[0] > wMin[0] + 2.0f && wMax[1] > wMin[1] + 2.0f && wMax[2] > wMin[2] + 2.0f) {
                bo1::ClipBrush pb{};
                for (int a = 0; a < 3; ++a) { pb.mins[a] = wMin[a]; pb.maxs[a] = wMax[a]; }
                pb.contents = 1;
                pb.firstPlane = 0;
                pb.planeCount = 0;
                expandBounds(pb.mins, pb.maxs);
                out.brushes.push_back(pb);
                ++propBoxes;
            }
        }
    }

    out.BuildSpatialGrid();
    DB_LOGI("[CLIPMAP OK] worldBrushes=%zu (de %u totales, +%d maquinas) | planos=%zu | valid=%d",
            out.brushes.size(), static_cast<unsigned>(cm->numBrushes), propBoxes,
            out.planes.size(), out.valid ? 1 : 0);
}

void ExtractGfxWorldGeometry(const GfxWorld* w,
                             const MapEnts* mapEnts,
                             const bo1::IwdTextureStore& texStore,
                             bo1::LoadedWorldMesh& out) {
    if (!w || !w->draw.vd.vertices || !w->draw.indices || !w->dpvs.surfaces) {
        out.error = "GfxWorld sin buffers de vertices/indices/superficies";
        return;
    }

    g_loadedGfxWorld = w;
    out.worldName = w->name ? w->name : out.zoneName;
    out.surfaceCount = w->surfaceCount;
    for (int i = 0; i < 3; ++i) {
        out.boundsMin[i] = w->mins[i];
        out.boundsMax[i] = w->maxs[i];
    }

    // Textura 0: fallback gris neutro 2x2 para superficies sin textura resuelta
    bo1::RgbaTexture fallback{};
    fallback.width = 2;
    fallback.height = 2;
    fallback.pixels = {
        175, 172, 168, 255,  155, 152, 148, 255,
        155, 152, 148, 255,  175, 172, 168, 255
    };
    out.textures.push_back(std::move(fallback));
    // Texture 1: BO1 identity normal map (128, 128, 255, 128) — matches Image_LoadIdentityNormalMap
    {
        bo1::RgbaTexture idNorm{};
        idNorm.width = 2;
        idNorm.height = 2;
        idNorm.pixels = {
            128, 128, 255, 128,  128, 128, 255, 128,
            128, 128, 255, 128,  128, 128, 255, 128
        };
        out.textures.push_back(std::move(idNorm));
    }
    // Texture 2: default low-specular / low-gloss fallback (rgb=22, a=48)
    {
        bo1::RgbaTexture defSpec{};
        defSpec.width = 2;
        defSpec.height = 2;
        defSpec.pixels = {
            22, 22, 22, 48,  22, 22, 22, 48,
            22, 22, 22, 48,  22, 22, 22, 48
        };
        out.textures.push_back(std::move(defSpec));
    }
    out.materials.clear();
    out.materials.push_back({ 0u, 1u, 2u }); // material 0 = fallback

    // Lightmap 0: fallback blanco 2x2 para superficies sin lightmap
    out.lightmaps.clear();
    {
        bo1::RgbaTexture whiteLm{};
        whiteLm.width = 2;
        whiteLm.height = 2;
        whiteLm.pixels.assign(16, 255);
        out.lightmaps.push_back(std::move(whiteLm));
    }

    // Decodificar lightmaps horneados reales de GfxWorld (secondary=R5G6B5 croma + secondaryB=G16R16 luminancia HDR)
    std::vector<uint32_t> bspLmToTex;
    int decodedLms = 0;
    if (w->draw.lightmaps && w->draw.lightmapCount > 0) {
        bspLmToTex.assign(static_cast<size_t>(w->draw.lightmapCount), 0u);
        for (int li = 0; li < w->draw.lightmapCount; ++li) {
            const GfxImage* imgC = w->draw.lightmaps[li].secondary;
            const GfxImage* imgL = w->draw.lightmaps[li].secondaryB;
            auto itC = (imgC && imgC->name) ? g_savedEmbeddedTextures.find(imgC->name) : g_savedEmbeddedTextures.end();
            auto itL = (imgL && imgL->name) ? g_savedEmbeddedTextures.find(imgL->name) : g_savedEmbeddedTextures.end();
            const SavedEmbeddedTexture* blobC = (itC != g_savedEmbeddedTextures.end()) ? &itC->second : nullptr;
            const SavedEmbeddedTexture* blobL = (itL != g_savedEmbeddedTextures.end()) ? &itL->second : nullptr;

            DB_LOGI("[LIGHTMAP %d] sec='%s'(%ux%u fmt=%d sz=%d) secB='%s'(%ux%u fmt=%d sz=%d)",
                    li,
                    (imgC && imgC->name) ? imgC->name : "?",
                    blobC ? unsigned(blobC->width) : (imgC ? unsigned(imgC->width) : 0u),
                    blobC ? unsigned(blobC->height) : (imgC ? unsigned(imgC->height) : 0u),
                    blobC ? blobC->format : -1, blobC ? blobC->resourceSize : 0,
                    (imgL && imgL->name) ? imgL->name : "?",
                    blobL ? unsigned(blobL->width) : (imgL ? unsigned(imgL->width) : 0u),
                    blobL ? unsigned(blobL->height) : (imgL ? unsigned(imgL->height) : 0u),
                    blobL ? blobL->format : -1, blobL ? blobL->resourceSize : 0);

            // Reconstruccion autentica BO1 (r_bsp_load_obj.cpp:721-906):
            //   secondary  (D3DFMT_R5G6B5 = 23, w x 2h):
            //     mitad superior [0..h-1]    = croma base/indirecta (loR bits 0..4, dir bits 5..10, loB bits 11..15)
            //     mitad inferior [h..2h-1]   = croma direccional    (mismo empaquetado R5G6B5)
            //   secondaryB (D3DFMT_G16R16 = 34, w x h):
            //     l0 (low 16b)  = luminancia HDR mitad superior  [0..31.875]
            //     l1 (high 16b) = luminancia HDR mitad inferior  [0..31.875]
            //   lmapCoord.y cubre [0..1] sobre el tile w x h (512x512), NO sobre 512x1024!
            if (blobC && blobC->format == 23 /* D3DFMT_R5G6B5 */ && blobC->width > 0 && blobC->height > 0) {
                const uint32_t wC = blobC->width;
                const uint32_t hC = blobC->height;
                const size_t needC = static_cast<size_t>(wC) * hC * 2u;
                const bool hasLum = (blobL && blobL->format == 34 /* D3DFMT_G16R16 */ &&
                                     blobL->width > 0 && blobL->height > 0 &&
                                     blobL->data.size() >= static_cast<size_t>(blobL->width) * blobL->height * 4u);
                if (blobC->data.size() >= needC) {
                    const uint32_t tileW = hasLum ? blobL->width : wC;
                    const uint32_t tileH = hasLum ? blobL->height : std::max(1u, hC / 2u);
                    const bool isDualHalf = (hC >= tileH * 2u);
                    const uint32_t step = (std::max(tileW, tileH) > 1024u) ? 2u : 1u;
                    const uint32_t outW = std::max(1u, tileW / step);
                    const uint32_t outH = std::max(1u, tileH / step);
                    bo1::RgbaTexture decoded{};
                    decoded.width = outW;
                    decoded.height = outH;
                    decoded.pixels.resize(static_cast<size_t>(outW) * outH * 4u);

                    auto decodeHalfRgb = [&](uint32_t cx, uint32_t cy, float lum, float outRgb[3]) {
                        const size_t idxC = (static_cast<size_t>(cy) * wC + cx) * 2u;
                        const uint16_t p16 = static_cast<uint16_t>(blobC->data[idxC]) |
                                             (static_cast<uint16_t>(blobC->data[idxC + 1]) << 8);
                        float cR = static_cast<float>(p16 & 0x1Fu) * (1.0f / 31.0f);
                        float cB = static_cast<float>((p16 >> 11) & 0x1Fu) * (1.0f / 31.0f);
                        // Suprimir ruido de cuantizacion de 5 bits en sombras muy oscuras
                        const float chromaFade = std::max(0.0f, std::min(1.0f, (lum - 0.008f) * 35.0f));
                        cR = 0.25f + (cR - 0.25f) * chromaFade;
                        cB = 0.25f + (cB - 0.25f) * chromaFade;
                        const float cG = std::max(0.0f, 1.0f - cR - cB);
                        outRgb[0] = 4.0f * cR * lum;
                        outRgb[1] = 2.0f * cG * lum;
                        outRgb[2] = 4.0f * cB * lum;
                    };

                    for (uint32_t oy = 0; oy < outH; ++oy) {
                        const uint32_t ly = std::min(tileH - 1u, oy * step);
                        const uint32_t sy0 = std::min(hC - 1u, ly);
                        const uint32_t sy1 = isDualHalf ? std::min(hC - 1u, ly + tileH) : sy0;
                        for (uint32_t ox = 0; ox < outW; ++ox) {
                            const uint32_t lx = std::min(tileW - 1u, ox * step);
                            const uint32_t sx = std::min(wC - 1u, (lx * wC) / tileW);

                            float lum0 = 0.25f, lum1 = 0.0f;
                            if (hasLum) {
                                const size_t idxL = (static_cast<size_t>(ly) * tileW + lx) * 4u;
                                const uint16_t l0 = static_cast<uint16_t>(blobL->data[idxL + 0]) |
                                                    (static_cast<uint16_t>(blobL->data[idxL + 1]) << 8);
                                const uint16_t l1 = static_cast<uint16_t>(blobL->data[idxL + 2]) |
                                                    (static_cast<uint16_t>(blobL->data[idxL + 3]) << 8);
                                lum0 = static_cast<float>(l0) * (31.875f / 65535.0f);
                                lum1 = static_cast<float>(l1) * (31.875f / 65535.0f);
                            }

                            float baseRgb[3]{}, dirRgb[3]{};
                            decodeHalfRgb(sx, sy0, lum0, baseRgb);
                            if (isDualHalf && lum1 > 0.001f) {
                                decodeHalfRgb(sx, sy1, lum1, dirRgb);
                            }
                            const float rLin = baseRgb[0] + dirRgb[0] * 0.50f;
                            const float gLin = baseRgb[1] + dirRgb[1] * 0.50f;
                            const float bLin = baseRgb[2] + dirRgb[2] * 0.50f;

                            auto enc = [](float v) -> uint8_t {
                                // Encode up to 16.0 linear HDR radiance (decoded as lm * lm * 16.0 in shader)
                                float n = std::sqrt(std::max(0.0f, std::min(1.0f, v * 0.0625f)));
                                return static_cast<uint8_t>(std::min(255.0f, n * 255.0f + 0.5f));
                            };
                            const size_t dstIdx = (static_cast<size_t>(oy) * outW + ox) * 4u;
                            decoded.pixels[dstIdx + 0] = enc(rLin);
                            decoded.pixels[dstIdx + 1] = enc(gLin);
                            decoded.pixels[dstIdx + 2] = enc(bLin);
                            decoded.pixels[dstIdx + 3] = 255;
                        }
                    }

                    bspLmToTex[li] = static_cast<uint32_t>(out.lightmaps.size());
                    out.lightmaps.push_back(std::move(decoded));
                    ++decodedLms;
                    continue;
                }
            }

            // Fallback generico si algun mapa usa lightmap RGBA/DXT estandar
            const GfxImage* lmImg = imgC ? imgC : w->draw.lightmaps[li].primary;
            if (!lmImg) continue;
            bo1::RgbaTexture decoded{};
            if (texStore.LoadGfxImage(lmImg, decoded, 512u)) {
                bspLmToTex[li] = static_cast<uint32_t>(out.lightmaps.size());
                out.lightmaps.push_back(std::move(decoded));
                ++decodedLms;
            } else audit.record("lightmap", lmImg->name);
        }
        DB_LOGI("[LIGHTMAPS] Decodificados %d / %d lightmaps reales de GfxWorld", decodedLms, w->draw.lightmapCount);
    }

    // Decodificar cubemaps reales de GfxWorld::draw.reflectionProbes (D3DFMT_DXT1 / RGBA8, 6 caras)
    out.reflectionProbes.clear();
    g_probeOrigins.clear();
    {
        bo1::CubemapTexture defCube{};
        defCube.size = 4;
        for (int f = 0; f < 6; ++f) {
            defCube.faces[f].resize(4 * 4 * 4);
            const uint8_t base = (f == 4) ? 58 : ((f == 5) ? 18 : 34); // +Z slightly brighter ceiling, -Z darker floor
            for (size_t p = 0; p < 16; ++p) {
                defCube.faces[f][p*4 + 0] = base;
                defCube.faces[f][p*4 + 1] = static_cast<uint8_t>(base + 2);
                defCube.faces[f][p*4 + 2] = static_cast<uint8_t>(base + 6);
                defCube.faces[f][p*4 + 3] = 255;
            }
        }
        out.reflectionProbes.push_back(std::move(defCube));
        g_probeOrigins.push_back({ 0.0f, 0.0f, 0.0f });
    }
    std::vector<uint8_t> worldProbeToIdx;
    if (w->draw.reflectionProbes && w->draw.reflectionProbeCount > 0) {
        const uint32_t pCount = w->draw.reflectionProbeCount;
        worldProbeToIdx.assign(pCount, 0u);
        int decodedProbes = 0;
        for (uint32_t pi = 0; pi < pCount; ++pi) {
            const GfxReflectionProbe& rp = w->draw.reflectionProbes[pi];
            const GfxImage* img = rp.reflectionImage;
            if (!img || !img->name) continue;
            auto it = g_savedEmbeddedTextures.find(img->name);
            if (it == g_savedEmbeddedTextures.end()) continue;
            const SavedEmbeddedTexture& blob = it->second;
            if (blob.width == 0 || blob.width != blob.height || blob.data.empty()) continue;

            // Compute face stride across mip chain (r_image.cpp:801-823: face 0 all mips, face 1 all mips, ...)
            const bool isDxt1 = (blob.format == D3DFMT_DXT1);
            const bool isDxt5 = (blob.format == D3DFMT_DXT5);
            const bool isBgra = (blob.format == D3DFMT_A8R8G8B8 || blob.format == D3DFMT_X8R8G8B8);
            if (!isDxt1 && !isDxt5 && !isBgra) continue;

            auto mipSz = [&](uint32_t dim) -> size_t {
                const uint32_t b = std::max(1u, (dim + 3u) >> 2);
                if (isDxt1) return static_cast<size_t>(b) * b * 8u;
                if (isDxt5) return static_cast<size_t>(b) * b * 16u;
                return static_cast<size_t>(dim) * dim * 4u;
            };
            uint32_t mipCount = 1;
            if ((blob.flags & 0x02u) == 0) {
                uint32_t m = blob.width;
                while (m > 1) { m >>= 1; ++mipCount; }
            }
            if (blob.levelCount > 0 && blob.levelCount < mipCount) mipCount = blob.levelCount;

            size_t faceStride = 0;
            uint32_t chosenMip = 0;
            size_t chosenMipOff = 0;
            uint32_t chosenDim = blob.width;
            bool pickedMip = false;
            for (uint32_t ml = 0; ml < mipCount; ++ml) {
                const uint32_t d = std::max<uint32_t>(1u, static_cast<uint32_t>(blob.width) >> ml);
                const size_t sz = mipSz(d);
                if (!pickedMip && (d <= 64u || ml + 1 == mipCount)) {
                    chosenMip = ml;
                    chosenMipOff = faceStride;
                    chosenDim = d;
                    pickedMip = true;
                }
                faceStride += sz;
            }
            if (faceStride * 6u > blob.data.size()) {
                // Single-mip fallback if resourceSize only holds mip0 * 6
                const size_t m0 = mipSz(blob.width);
                if (m0 * 6u <= blob.data.size()) {
                    faceStride = m0;
                    chosenMipOff = 0;
                    chosenDim = blob.width;
                } else {
                    continue;
                }
            }

            bo1::CubemapTexture cube{};
            cube.size = chosenDim;
            cube.origin[0] = rp.origin[0];
            cube.origin[1] = rp.origin[1];
            cube.origin[2] = rp.origin[2];
            for (int f = 0; f < 6; ++f) {
                const uint8_t* src = blob.data.data() + faceStride * static_cast<size_t>(f) + chosenMipOff;
                cube.faces[f].resize(static_cast<size_t>(chosenDim) * chosenDim * 4u);
                if (isDxt1) {
                    bo1::DecodeDxt1ToRgba(src, chosenDim, chosenDim, cube.faces[f].data());
                } else if (isDxt5) {
                    bo1::DecodeDxt5ToRgba(src, chosenDim, chosenDim, cube.faces[f].data());
                } else {
                    for (size_t p = 0; p < static_cast<size_t>(chosenDim) * chosenDim; ++p) {
                        cube.faces[f][p*4 + 0] = src[p*4 + 2];
                        cube.faces[f][p*4 + 1] = src[p*4 + 1];
                        cube.faces[f][p*4 + 2] = src[p*4 + 0];
                        cube.faces[f][p*4 + 3] = 255;
                    }
                }
            }
            if (out.reflectionProbes.size() < 255u) {
                worldProbeToIdx[pi] = static_cast<uint8_t>(out.reflectionProbes.size());
                out.reflectionProbes.push_back(std::move(cube));
                g_probeOrigins.push_back({ rp.origin[0], rp.origin[1], rp.origin[2] });
                ++decodedProbes;
            }
        }
        for (uint32_t pi = 0; pi < pCount; ++pi) {
            const auto* image = w->draw.reflectionProbes[pi].reflectionImage;
            if (!worldProbeToIdx[pi] && image) audit.record("probe", image->name);
        }
        DB_LOGI("[PROBES] Decodificados %d / %u reflection probes cubemap de GfxWorld", decodedProbes, pCount);
    }
    g_savedEmbeddedTextures.clear();

    const uint32_t vCount = w->draw.vertexCount;
    const uint32_t iCount = static_cast<uint32_t>(std::max(0, w->draw.indexCount));
    const GfxWorldVertex* srcVerts = w->draw.vd.vertices;
    const uint16_t* srcIdx = w->draw.indices;

    out.vertices.resize(vCount);
    for (uint32_t i = 0; i < vCount; ++i) {
        auto& dst = out.vertices[i];
        dst.pos[0] = srcVerts[i].xyz[0];
        dst.pos[1] = srcVerts[i].xyz[1];
        dst.pos[2] = srcVerts[i].xyz[2];
        UnpackBo1UnitVec(srcVerts[i].normal, dst.normal);
        const float nlen = std::sqrt(dst.normal[0]*dst.normal[0] + dst.normal[1]*dst.normal[1] + dst.normal[2]*dst.normal[2]);
        if (nlen > 1e-4f) {
            dst.normal[0] /= nlen; dst.normal[1] /= nlen; dst.normal[2] /= nlen;
        } else {
            dst.normal[0] = 0.0f; dst.normal[1] = 0.0f; dst.normal[2] = 0.0f;
        }
        UnpackBo1UnitVec(srcVerts[i].tangent, dst.tangent);
        const float tlen = std::sqrt(dst.tangent[0]*dst.tangent[0] + dst.tangent[1]*dst.tangent[1] + dst.tangent[2]*dst.tangent[2]);
        if (tlen > 1e-4f) {
            dst.tangent[0] /= tlen; dst.tangent[1] /= tlen; dst.tangent[2] /= tlen;
        } else {
            dst.tangent[0] = 1.0f; dst.tangent[1] = 0.0f; dst.tangent[2] = 0.0f;
        }
        dst.tangent[3] = (srcVerts[i].binormalSign < 0.0f) ? -1.0f : 1.0f;
        dst.uv[0] = srcVerts[i].texCoord[0];
        dst.uv[1] = srcVerts[i].texCoord[1];
        dst.lmUv[0] = srcVerts[i].lmapCoord[0];
        dst.lmUv[1] = srcVerts[i].lmapCoord[1];

        const uint32_t c = srcVerts[i].color.packed;
        const float cb = ((c >>  0) & 0xFF) / 255.0f;
        const float cg = ((c >>  8) & 0xFF) / 255.0f;
        const float cr = ((c >> 16) & 0xFF) / 255.0f;
        dst.color[0] = 0.12f + 0.88f * cr;
        dst.color[1] = 0.12f + 0.88f * cg;
        dst.color[2] = 0.12f + 0.88f * cb;
    }

    std::unordered_map<const GfxImage*, uint32_t> imgToTexIdx;
    std::unordered_map<uint64_t, uint32_t> matTupleToIdx;
    matTupleToIdx[0ull | (1ull << 20) | (2ull << 40)] = 0u;
    g_materialToTexIdx.clear();
    g_materialNameToTexIdx.clear();
    struct BatchKey {
        uint32_t texIdx = 0;
        uint32_t lmIdx  = 0;
        bo1::MaterialRenderMode mode = bo1::MaterialRenderMode::Opaque;
        uint8_t sortKey = 0;
        uint8_t probeIdx = 0;
        bool cullBack = false;
        bool operator==(const BatchKey& o) const {
            return texIdx == o.texIdx && lmIdx == o.lmIdx && mode == o.mode &&
                   sortKey == o.sortKey && probeIdx == o.probeIdx && cullBack == o.cullBack;
        }
    };
    struct BatchKeyHash {
        size_t operator()(const BatchKey& k) const {
            uint64_t h = (static_cast<uint64_t>(k.texIdx) << 32) |
                         (static_cast<uint64_t>(k.lmIdx & 0xFFu) << 24) |
                         (static_cast<uint64_t>(k.probeIdx) << 16) |
                         (static_cast<uint64_t>(static_cast<uint8_t>(k.mode)) << 8) |
                         static_cast<uint64_t>(k.sortKey);
            return std::hash<uint64_t>{}(h) ^ size_t(k.cullBack);
        }
    };
    std::unordered_map<BatchKey, std::vector<uint32_t>, BatchKeyHash> worldBuckets;
    int missingLogged = 0;

    auto loadImageCached = [&](const GfxImage* img, uint32_t maxDim, uint32_t fallbackIdx, const char* material) -> uint32_t {
        if (!img) return fallbackIdx;
        if (img->name && std::strstr(img->name, "identitynormalmap") != nullptr) return 1u;
        auto iit = imgToTexIdx.find(img);
        if (iit != imgToTexIdx.end()) return iit->second;
        bo1::RgbaTexture decoded{};
        uint32_t tid = fallbackIdx;
        if (texStore.LoadGfxImage(img, decoded, maxDim)) {
            tid = static_cast<uint32_t>(out.textures.size());
            out.textures.push_back(std::move(decoded));
            ++out.decodedTextures;
        } else audit.record(fallbackIdx ? "normal" : "portal", img->name, material);
        imgToTexIdx[img] = tid;
        return tid;
    };

    auto resolveMaterialTex = [&](const Material* mat, uint32_t preferredMaxDim = 0) -> uint32_t {
        mat = ResolveRealMaterial(mat);
        if (!mat) return 0;
        auto mit = g_materialToTexIdx.find(mat);
        if (mit != g_materialToTexIdx.end()) return mit->second;

        // These water techniques have no diffuse image. Keep color constants
        // in a 2x2 parameter texture and use the other two slots for wave normals.
        const auto* wave0 = PickImageByHashOrSemantic(mat, 0x1aca8a8fu, 0xFFu);
        const auto* wave1 = wave0 ? PickImageByHashOrSemantic(mat, 0x1aca8a8eu, 0xFFu) : nullptr;
        const auto constant = [mat](uint32_t hash) -> const float* {
            if (mat->constantTable) {
                for (int i = 0; i < mat->constantCount; ++i)
                    if (mat->constantTable[i].nameHash == hash) return mat->constantTable[i].literal;
            }
            return nullptr;
        };
        const float* nearColor = wave1 ? constant(0xbd748e86u) : nullptr;
        const float* farColor = nearColor ? constant(0xbd748e8eu) : nullptr;
        const float* specColor = farColor ? constant(0xbd748e9bu) : nullptr;
        const float* scroll = specColor ? constant(0x134cd3ccu) : nullptr;
        const bool water = scroll != nullptr;
        const GfxImage* img = water ? nullptr : PickDiffuseImage(mat);
        uint32_t diffIdx = 0;
        const uint32_t maxDim = (preferredMaxDim > 0)
            ? preferredMaxDim
            : ((out.textures.size() < 260) ? 256u : 128u);

        if (water) {
            bo1::RgbaTexture params{};
            params.width = params.height = 2;
            for (const float* values : {nearColor, farColor, specColor, scroll}) {
                for (int c = 0; c < 4; ++c) {
                    float value = values[c] * (values == scroll ? 10.0f : 1.0f);
                    params.pixels.push_back(static_cast<uint8_t>(255.f * std::min(1.f, std::max(0.f, value)) + 0.5f));
                }
            }
            diffIdx = static_cast<uint32_t>(out.textures.size());
            out.textures.push_back(std::move(params));
            g_waterMaterials.insert(mat);
            audit.record("water", mat->info.name, wave0->name);
        } else if (img) {
            auto iit = imgToTexIdx.find(img);
            if (iit != imgToTexIdx.end()) {
                diffIdx = iit->second;
            } else {
                bo1::RgbaTexture decoded{};
                if (texStore.LoadGfxImage(img, decoded, maxDim)) {
                    diffIdx = static_cast<uint32_t>(out.textures.size());
                    out.textures.push_back(std::move(decoded));
                    ++out.decodedTextures;
                } else {
                    audit.record("diffuse", img->name, mat->info.name);
                    ++out.missingTextures;
                    if (missingLogged < 12) {
                        DB_LOGW("Textura faltante: mat='%s' img='%s' (mapType=%u)",
                                (mat->info.name ? mat->info.name : "?"),
                                (img->name ? img->name : "?"),
                                static_cast<unsigned>(img->mapType));
                        ++missingLogged;
                    }
                }
                imgToTexIdx[img] = diffIdx;
            }
            if (diffIdx && img->name && mat->info.name &&
                (strcasestr(mat->info.name, "nikolai_body") || strcasestr(mat->info.name, "clipboard") ||
                 strcasestr(mat->info.name, "nixon_head") || strcasestr(mat->info.name, "pent_art_tv") ||
                 strcasestr(mat->info.name, "zom_") || strcasestr(mat->info.name, "viet_zombie") ||
                 strcasestr(mat->info.name, "pressure_suit")))
                audit.record("resolved_color", mat->info.name, img->name);
        } else {
            // Fallback autentico para materiales stub (',mc/mtl_*'): buscar su .iwi difuso real en los .iwd
            bool resolvedFallback = false;
            if (mat->info.name && mat->info.name[0]) {
                std::string base = (mat->info.name[0] == ',') ? (mat->info.name + 1) : mat->info.name;
                const size_t slash = base.find('/');
                if (slash != std::string::npos) base = base.substr(slash + 1);
                if (base.rfind("mtl_", 0) == 0) base = base.substr(4);

                // Viewhand material names use viewmodel_, their IWI atlases use viewarm_.
                const bool viewHands = base.rfind("viewmodel_", 0) == 0;
                if (viewHands) base.replace(0, 10, "viewarm_");
                std::vector<std::string> candidates = {
                    base + "_c",
                    base + "_col",
                    base,
                    std::string("~") + base + "_c"
                };
                if (viewHands) candidates.push_back("~-g" + base + "_c");
                // The factory FF reports a failed two-layer techset for this
                // stub (zombie_factory_notes + glo_dec_blood_smear02_blend).
                if (g_activeMapSlug == "riese" && base == "*111_187n")
                    candidates.insert(candidates.begin(), "~-gzombie_factory_notes_c");
                static const char* kSplitSuffixes[] = {
                    "_linen", "_lthr", "_leather", "_metal", "_cloth", "_skin", "_hair", "_detail", "_rubber"
                };
                for (const char* suf : kSplitSuffixes) {
                    const size_t slen = std::strlen(suf);
                    if (base.size() > slen && base.compare(base.size() - slen, slen, suf) == 0) {
                        std::string stem = base.substr(0, base.size() - slen);
                        candidates.push_back(stem + "_c");
                        if (viewHands) candidates.push_back("~-g" + stem + "_c");
                        candidates.push_back(stem + "_body1_c");
                        candidates.push_back(stem + "_col");
                        candidates.push_back(stem);
                        break;
                    }
                }
                for (const auto& cand : candidates) {
                    if (cand.empty()) continue;
                    bo1::RgbaTexture decoded{};
                    if (texStore.LoadIwiByName(cand, decoded, maxDim)) {
                        diffIdx = static_cast<uint32_t>(out.textures.size());
                        out.textures.push_back(std::move(decoded));
                        ++out.decodedTextures;
                        resolvedFallback = true;
                        audit.record("iwi_fallback", mat->info.name, cand.c_str());
                        break;
                    }
                }
            }
            if (!resolvedFallback) {
                audit.record("no_diffuse", mat->info.name, std::to_string(mat->textureCount).c_str());
                ++out.missingTextures;
                if (missingLogged < 12) {
                    DB_LOGW("Material sin difusa: mat='%s' (texCount=%u)",
                            (mat->info.name ? mat->info.name : "?"),
                            static_cast<unsigned>(mat->textureCount));
                    ++missingLogged;
                }
            }
        }

        // Resolve authentic BO1 normalMap (0x59D30D0F) + specularMap (0x34ECCCB3) / cosinePowerMap (0x1E8CAD9E)
        const GfxImage* normImg = water ? wave0 : PickImageByHashOrSemantic(mat, kHashNormalMap, 5u);
        uint32_t normIdx  = loadImageCached(normImg, 128u, 1u, mat->info.name);

        const GfxImage* specImg = PickImageByHashOrSemantic(mat, kHashSpecularMap, 0xFFu);
        if (!specImg) specImg = PickImageByHashOrSemantic(mat, 0x2352C7B3u /* specularMap00 */, 0xFFu);
        const GfxImage* cosImg  = PickImageByHashOrSemantic(mat, kHashCosinePowerMap, 0xFFu);
        uint32_t specIdx = 2u;
        if (water) {
            specIdx = loadImageCached(wave1, 128u, 1u, mat->info.name);
        } else if (specImg) {
            auto sit = imgToTexIdx.find(specImg);
            if (sit != imgToTexIdx.end()) {
                specIdx = sit->second;
            } else {
                bo1::RgbaTexture specTex{};
                if (texStore.LoadGfxImage(specImg, specTex, 128u)) {
                    const size_t np = specTex.pixels.size() / 4u;
                    uint64_t sumR = 0, sumG = 0, sumB = 0;
                    uint8_t minA = 255;
                    for (size_t p = 0; p < np; ++p) {
                        sumR += specTex.pixels[p*4 + 0];
                        sumG += specTex.pixels[p*4 + 1];
                        sumB += specTex.pixels[p*4 + 2];
                        if (specTex.pixels[p*4 + 3] < minA) minA = specTex.pixels[p*4 + 3];
                    }
                    // Detect BO1 green-channel-only packed gloss/specular maps (R~0, B~0, G>0)
                    const bool greenOnly = (np > 0) && (sumG > np * 4u) && (sumG > (std::max(sumR, sumB) * 2u + np * 4u));
                    const bool opaqueAlpha = (minA == 255);
                    if (greenOnly || opaqueAlpha) {
                        for (size_t p = 0; p < np; ++p) {
                            uint8_t r = specTex.pixels[p*4 + 0];
                            uint8_t g = specTex.pixels[p*4 + 1];
                            uint8_t b = specTex.pixels[p*4 + 2];
                            if (greenOnly) {
                                // Neutralize green-only packed gloss into subtle monochrome specular + gloss
                                const uint8_t s = static_cast<uint8_t>(g / 3u);
                                specTex.pixels[p*4 + 0] = s;
                                specTex.pixels[p*4 + 1] = s;
                                specTex.pixels[p*4 + 2] = s;
                                specTex.pixels[p*4 + 3] = g;
                            } else if (opaqueAlpha) {
                                // DXT1 specular map has no alpha gloss channel: derive conservative gloss from luminance
                                const uint8_t lum = static_cast<uint8_t>((r * 77u + g * 150u + b * 29u) >> 8);
                                specTex.pixels[p*4 + 3] = static_cast<uint8_t>(std::min<uint32_t>(180u, 24u + (lum * 2u) / 3u));
                            }
                        }
                    }
                    specIdx = static_cast<uint32_t>(out.textures.size());
                    out.textures.push_back(std::move(specTex));
                    ++out.decodedTextures;
                } else audit.record("specular", specImg->name, mat->info.name);
                imgToTexIdx[specImg] = specIdx;
            }
        } else if (cosImg) {
            // Material has cosinePowerMap (green gloss) without dedicated specularMap
            auto cit = imgToTexIdx.find(cosImg);
            if (cit != imgToTexIdx.end()) {
                specIdx = cit->second;
            } else {
                bo1::RgbaTexture cosTex{};
                if (texStore.LoadGfxImage(cosImg, cosTex, 128u)) {
                    const size_t np = cosTex.pixels.size() / 4u;
                    for (size_t p = 0; p < np; ++p) {
                        const uint8_t gloss = cosTex.pixels[p*4 + 1]; // green channel = cosine power
                        const uint8_t s = static_cast<uint8_t>(gloss / 4u);
                        cosTex.pixels[p*4 + 0] = s;
                        cosTex.pixels[p*4 + 1] = s;
                        cosTex.pixels[p*4 + 2] = s;
                        cosTex.pixels[p*4 + 3] = gloss;
                    }
                    specIdx = static_cast<uint32_t>(out.textures.size());
                    out.textures.push_back(std::move(cosTex));
                    ++out.decodedTextures;
                } else audit.record("gloss", cosImg->name, mat->info.name);
                imgToTexIdx[cosImg] = specIdx;
            }
        }

        // Check for authentic BO1 emissiveMap (0x34614347) on opaque lit_emissive materials (lamps, Quick Revive sign, etc.)
        const GfxImage* emImg = PickImageByHashOrSemantic(mat, kHashEmissiveMap, 0xFFu);
        if (emImg && diffIdx < out.textures.size() &&
            bo1::ClassifyMaterialRenderMode(mat) == bo1::MaterialRenderMode::Opaque) {
            bo1::RgbaTexture emTex{};
            if (texStore.LoadGfxImage(emImg, emTex, 128u) && emTex.width > 0 && emTex.height > 0) {
                bo1::RgbaTexture combined = out.textures[diffIdx];
                if (combined.width > 0 && combined.height > 0) {
                    for (uint32_t y = 0; y < combined.height; ++y) {
                        const uint32_t ey = (y * emTex.height) / combined.height;
                        for (uint32_t x = 0; x < combined.width; ++x) {
                            const uint32_t ex = (x * emTex.width) / combined.width;
                            const size_t ei = (static_cast<size_t>(ey) * emTex.width + ex) * 4u;
                            const uint8_t emLum = static_cast<uint8_t>(
                                (emTex.pixels[ei + 0] * 77u + emTex.pixels[ei + 1] * 150u + emTex.pixels[ei + 2] * 29u) >> 8);
                            const size_t di = (static_cast<size_t>(y) * combined.width + x) * 4u;
                            combined.pixels[di + 3] = emLum;
                        }
                    }
                    diffIdx = static_cast<uint32_t>(out.textures.size());
                    out.textures.push_back(std::move(combined));
                    g_materialHasEmissiveMap.insert(mat);
                }
            } else audit.record("emissive", emImg->name, mat->info.name);
        }

        // For layered portal effects reuse slots 1/2 as base and scroll maps.
        // This avoids adding two sampled images to every regular material.
        if (mat->info.name && std::strstr(mat->info.name, "zombie_teleporter_glow")) {
            auto* base = PickImageByHashOrSemantic(mat, 0x7b63364du, 16u);
            auto* scroll = PickImageByHashOrSemantic(mat, 0x71009794u, 17u);
            const auto a = loadImageCached(base, 256u, 0u, mat->info.name);
            const auto b = loadImageCached(scroll, 256u, 0u, mat->info.name);
            if (a > 2 && b > 2) {
                normIdx = a;
                specIdx = b;
                g_scrollMaterials.insert(mat);
            }
            DB_LOGI("Portal layers %s base=%u scroll=%u", mat->info.name, a, b);
        }
        const uint64_t mKey = (static_cast<uint64_t>(diffIdx & 0xFFFFFu)) |
                              (static_cast<uint64_t>(normIdx & 0xFFFFFu) << 20) |
                              (static_cast<uint64_t>(specIdx & 0xFFFFFu) << 40);
        uint32_t matIdx = 0;
        auto mkit = matTupleToIdx.find(mKey);
        if (mkit != matTupleToIdx.end()) {
            matIdx = mkit->second;
        } else {
            matIdx = static_cast<uint32_t>(out.materials.size());
            out.materials.push_back({ diffIdx, normIdx, specIdx });
            matTupleToIdx[mKey] = matIdx;
        }

        g_materialToTexIdx[mat] = matIdx;
        if (mat->info.name && mat->info.name[0]) {
            const char* n = (mat->info.name[0] == ',') ? (mat->info.name + 1) : mat->info.name;
            if (matIdx != 0 || g_materialNameToTexIdx.find(n) == g_materialNameToTexIdx.end()) {
                g_materialNameToTexIdx[n] = matIdx;
            }
        }
        return matIdx;
    };

    // Funcion reutilizable para anexar cualquier XModel con seleccion inteligente de LOD (60 FPS en Adreno 619)
    auto appendXModelInstance = [&](const XModel* model,
                                    const float origin[3],
                                    const float axis[3][3],
                                    float scale,
                                    const float tintRgb[3],
                                    bool preferLowerLod,
                                    uint8_t probeIdx = 0) -> bool {
        if (!model) return false;
        // Si el XModel es stub, resolver al real de common_zombie.ff
        if (model->name && model->name[0] == ',') {
            XAssetHeader realM = FindRegisteredAsset(ASSET_TYPE_XMODEL, model->name + 1);
            if (realM.model) model = realM.model;
        }
        if (!model->surfs || !model->materialHandles || model->numLods == 0) {
            audit.record("model_geometry", model->name, preferLowerLod ? "static" : "entity");
            return false;
        }
        if (model->name && (strcasestr(model->name, "skybox") || strcasestr(model->name, "collision"))) return false;

        // Elegir LOD optimo: LOD 1/2 para props estaticos densos (recupera 60 FPS), LOD 0 para maquinas/entidades clave
        int lodIdx = 0;
        if (preferLowerLod && model->numLods > 1) {
            uint32_t lod0Tris = 0;
            const XModelLodInfo& l0 = model->lodInfo[0];
            if (l0.surfIndex + l0.numsurfs <= model->numsurfs) {
                for (uint32_t s = 0; s < l0.numsurfs; ++s) {
                    lod0Tris += model->surfs[l0.surfIndex + s].triCount;
                }
            }
            if (lod0Tris > 700 && model->numLods > 2 && model->lodInfo[2].numsurfs > 0) {
                lodIdx = 2;
            } else if (lod0Tris > 120 && model->lodInfo[1].numsurfs > 0) {
                lodIdx = 1;
            }
        }

        const XModelLodInfo& lod = model->lodInfo[lodIdx];
        const uint32_t startSurf = lod.surfIndex;
        const uint32_t numSurfs  = lod.numsurfs;
        if (numSurfs == 0 || startSurf + numSurfs > model->numsurfs) {
            audit.record("model_lod", model->name);
            return false;
        }

        bool addedAny = false;
        for (uint32_t s = 0; s < numSurfs; ++s) {
            const XSurface& surf = model->surfs[startSurf + s];
            const Material* mat  = model->materialHandles[startSurf + s];
            const Material* realMat = ResolveRealMaterial(mat);
            const char* matName  = (realMat && realMat->info.name) ? realMat->info.name : nullptr;
            if (ShouldSkipMaterial(matName)) continue;
            if (realMat && realMat->cameraRegion == 3) continue; // CAMERA_REGION_NONE
            if (!surf.verts0 || !surf.triIndices || surf.vertCount == 0 || surf.triCount == 0) continue;

            const uint32_t texIdx = resolveMaterialTex(realMat);
            uint8_t sortKey = 0;
            const bo1::MaterialRenderMode renderMode = bo1::ClassifyMaterialRenderMode(realMat, &sortKey);
            auto& bucket = worldBuckets[{ texIdx, 0u, renderMode, sortKey, probeIdx }];

            const uint32_t baseOutVert = static_cast<uint32_t>(out.vertices.size());
            out.vertices.resize(baseOutVert + surf.vertCount);

            for (uint32_t v = 0; v < surf.vertCount; ++v) {
                const GfxPackedVertex& pv = surf.verts0[v];
                auto& dst = out.vertices[baseOutVert + v];

                const float lx = pv.xyz[0] * scale;
                const float ly = pv.xyz[1] * scale;
                const float lz = pv.xyz[2] * scale;
                dst.pos[0] = origin[0] + lx * axis[0][0] + ly * axis[1][0] + lz * axis[2][0];
                dst.pos[1] = origin[1] + lx * axis[0][1] + ly * axis[1][1] + lz * axis[2][1];
                dst.pos[2] = origin[2] + lx * axis[0][2] + ly * axis[1][2] + lz * axis[2][2];

                float ln[3];
                UnpackBo1UnitVec(pv.normal, ln);
                float wx = ln[0] * axis[0][0] + ln[1] * axis[1][0] + ln[2] * axis[2][0];
                float wy = ln[0] * axis[0][1] + ln[1] * axis[1][1] + ln[2] * axis[2][1];
                float wz = ln[0] * axis[0][2] + ln[1] * axis[1][2] + ln[2] * axis[2][2];
                float nlen = std::sqrt(wx*wx + wy*wy + wz*wz);
                if (nlen > 1e-5f) { dst.normal[0] = wx/nlen; dst.normal[1] = wy/nlen; dst.normal[2] = wz/nlen; }
                else              { dst.normal[0] = 0.0f;    dst.normal[1] = 0.0f;    dst.normal[2] = 1.0f; }

                float lt[3];
                UnpackBo1UnitVec(pv.tangent, lt);
                float tx = lt[0] * axis[0][0] + lt[1] * axis[1][0] + lt[2] * axis[2][0];
                float ty = lt[0] * axis[0][1] + lt[1] * axis[1][1] + lt[2] * axis[2][1];
                float tz = lt[0] * axis[0][2] + lt[1] * axis[1][2] + lt[2] * axis[2][2];
                float tlen = std::sqrt(tx*tx + ty*ty + tz*tz);
                if (tlen > 1e-5f) { dst.tangent[0] = tx/tlen; dst.tangent[1] = ty/tlen; dst.tangent[2] = tz/tlen; }
                else              { dst.tangent[0] = 1.0f;    dst.tangent[1] = 0.0f;    dst.tangent[2] = 0.0f; }
                const float effectScale = bo1::MaterialEffectScale(realMat);
                dst.tangent[3] = ((pv.binormalSign < 0.0f) ? -1.0f : 1.0f) * effectScale;

                UnpackBo1TexCoords(pv.texCoord.packed, dst.uv);
                const bool emissive = bo1::IsMaterialEmissive(mat);
                dst.lmUv[0] = emissive ? -2.0f : -1.0f;
                dst.lmUv[1] = emissive ? -2.0f : -1.0f;

                const uint32_t c = pv.color.packed;
                const float cb = ((c >>  0) & 0xFF) / 255.0f;
                const float cg = ((c >>  8) & 0xFF) / 255.0f;
                const float cr = ((c >> 16) & 0xFF) / 255.0f;
                if (emissive) {
                    dst.color[0] = 0.85f + 0.15f * cr;
                    dst.color[1] = 0.85f + 0.15f * cg;
                    dst.color[2] = 0.85f + 0.15f * cb;
                } else {
                    dst.color[0] = (0.70f + 0.30f * cr) * tintRgb[0];
                    dst.color[1] = (0.70f + 0.30f * cg) * tintRgb[1];
                    dst.color[2] = (0.70f + 0.30f * cb) * tintRgb[2];
                }
            }

            const uint32_t idxTotal = static_cast<uint32_t>(surf.triCount) * 3u;
            bucket.reserve(bucket.size() + idxTotal);
            for (uint32_t k = 0; k < idxTotal; ++k) {
                uint16_t li = surf.triIndices[k];
                if (li < surf.vertCount) {
                    bucket.push_back(baseOutVert + li);
                }
            }
            addedAny = true;
        }
        if (!addedAny) audit.record("model_filtered", model->name);
        else if (model->name && strcasestr(model->name, "clipboard")) audit.record("model_drawn", model->name);
        return addedAny;
    };

    // 1. Geometria BSP del mundo
    //    Fase 4c: las superficies de submodelos (GfxWorld::models[1..N]) NO son mundo estatico:
    //    el motor las dibuja con R_AddBrushModelToSceneFromAngles segun la entidad viva (puertas/escombros).
    g_brushModels.clear();
    std::vector<uint16_t> surfToBrushModel(static_cast<size_t>(std::max(0, w->surfaceCount)), 0);
    if (w->models && w->modelCount > 1) {
        g_brushModels.resize(static_cast<size_t>(w->modelCount));
        for (int m = 1; m < w->modelCount && m < 0xFFFF; ++m) {
            const GfxBrushModel& bm = w->models[m];
            for (int a = 0; a < 3; ++a) {
                g_brushModels[m].boundsMin[a] = bm.bounds[0][a];
                g_brushModels[m].boundsMax[a] = bm.bounds[1][a];
            }
            for (unsigned int k = 0; k < bm.surfaceCount; ++k) {
                const unsigned int si = bm.startSurfIndex + k;
                if (si < surfToBrushModel.size()) surfToBrushModel[si] = static_cast<uint16_t>(m);
            }
        }
    }
    struct PendingBrushSurf {
        uint16_t model;
        uint32_t tex;
        uint32_t lm;
        bo1::MaterialRenderMode mode;
        uint8_t sortKey;
        uint8_t probeIdx;
        int surf;
    };
    std::vector<PendingBrushSurf> pendingBrushSurfs;
    int renderedSurfs = 0;
    const bool theater = out.zoneName == "zombie_theater";
    unsigned hiddenLightCards = 0, skyTriangles = 0;
    for (int s = 0; s < w->surfaceCount; ++s) {
        const GfxSurface& surf = w->dpvs.surfaces[s];
        const Material* realMat = ResolveRealMaterial(surf.material);
        const char* matName = (realMat && realMat->info.name) ? realMat->info.name : nullptr;
        // The sky mesh is the aperture mask: foreground depth still occludes it.
        const bool sky = matName && std::strcmp(matName, "wc/sky_day") == 0;
        if (!sky && ShouldSkipMaterial(matName)) continue;
        if (realMat && realMat->cameraRegion == 3) continue; // CAMERA_REGION_NONE
        const uint16_t brushModelIdx = surfToBrushModel[s];

        const uint32_t firstV = static_cast<uint32_t>(surf.tris.firstVertex);
        const uint32_t baseI  = static_cast<uint32_t>(surf.tris.baseIndex);
        const uint32_t triCnt = surf.tris.triCount;
        if (triCnt == 0 || baseI + triCnt * 3u > iCount || firstV >= vCount) continue;

        if (sky && !brushModelIdx) {
            // Copy sky vertices, since lmapCoord is also used by adjacent faces.
            auto& skyIndices = worldBuckets[{0u, 0u, bo1::MaterialRenderMode::Opaque, 0u, 0u, false}];
            for (uint32_t t = 0; t < triCnt; ++t) {
                uint32_t ids[3];
                for (int r=0; r<3; ++r) ids[r] = firstV + srcIdx[baseI + t*3 + r];
                if (std::max({ids[0],ids[1],ids[2]}) >= vCount) continue;
                for (uint32_t id : ids) {
                    auto vertex = out.vertices[id];
                    vertex.lmUv[0] = vertex.lmUv[1] = -3.0f;
                    skyIndices.push_back(static_cast<uint32_t>(out.vertices.size()));
                    out.vertices.push_back(vertex);
                }
            }
            skyTriangles += triCnt;
            continue;
        }
        const uint32_t texIdx = resolveMaterialTex(realMat);
        uint32_t lmTexIdx = 0;
        if (surf.lightmapIndex < bspLmToTex.size()) {
            lmTexIdx = bspLmToTex[surf.lightmapIndex];
        }
        // Kino places an unlightmapped white shell in front of the actual
        // baked hallway. Leave other maps, moving brush models and lit faces alone.
        if (theater && !brushModelIdx && !lmTexIdx && matName &&
            std::strcmp(matName, "wc/incandescent_white") == 0) {
            ++hiddenLightCards;
            continue;
        }
        uint8_t probeIdx = 0;
        if (surf.reflectionProbeIndex < worldProbeToIdx.size()) {
            probeIdx = worldProbeToIdx[surf.reflectionProbeIndex];
        }
        uint8_t sortKey = 0;
        uint32_t cullBits;
        const auto renderMode = bo1::ClassifyMaterialRenderMode(realMat, &sortKey, &cullBits);
        // R_HW_SetCullFace: 0x8000 rejects CCW, 0xc000 rejects CW.
        // Reverse the latter at upload so both share a clockwise pipeline.
        const bool cullBack = !brushModelIdx && renderMode == bo1::MaterialRenderMode::Opaque &&
                              (cullBits == 0x8000u || cullBits == 0xc000u);
        std::vector<uint32_t> brushScratch;
        // Compiled layered materials (*...(...:...)) store blend weights in RGB.
        // While rendering only their base layer, these weights must not tint it.
        const char* name = matName && matName[0] == ',' ? matName + 1 : matName;
        const bool layered = name && name[0] == '*' && std::strchr(name, '(') &&
                             std::strchr(name, ':');
        auto& bucket = brushModelIdx ? brushScratch : worldBuckets[{ texIdx, lmTexIdx, renderMode, sortKey, probeIdx, cullBack }];
        if (brushModelIdx) {
            pendingBrushSurfs.push_back({ brushModelIdx, texIdx, lmTexIdx, renderMode, sortKey, probeIdx, s });
        } else {
            ++renderedSurfs;
        }

        const bool surfEmissive = bo1::IsMaterialEmissive(realMat);
        const float effectScale = bo1::MaterialEffectScale(realMat);
        for (uint32_t t = 0; t < triCnt; ++t) {
            const uint32_t idx0 = firstV + srcIdx[baseI + t * 3 + 0];
            const uint32_t idx1 = firstV + srcIdx[baseI + t * 3 + 1];
            const uint32_t idx2 = firstV + srcIdx[baseI + t * 3 + 2];
            if (idx0 >= vCount || idx1 >= vCount || idx2 >= vCount) continue;

            if (surfEmissive) {
                out.vertices[idx0].lmUv[0] = -2.0f; out.vertices[idx0].lmUv[1] = -2.0f;
                out.vertices[idx1].lmUv[0] = -2.0f; out.vertices[idx1].lmUv[1] = -2.0f;
                out.vertices[idx2].lmUv[0] = -2.0f; out.vertices[idx2].lmUv[1] = -2.0f;
            } else if (lmTexIdx == 0) {
                out.vertices[idx0].lmUv[0] = -1.0f; out.vertices[idx0].lmUv[1] = -1.0f;
                out.vertices[idx1].lmUv[0] = -1.0f; out.vertices[idx1].lmUv[1] = -1.0f;
                out.vertices[idx2].lmUv[0] = -1.0f; out.vertices[idx2].lmUv[1] = -1.0f;
            }
            if (layered && lmTexIdx != 0 && !surfEmissive) {
                for (uint32_t vi : {idx0, idx1, idx2}) {
                    auto& rgb = out.vertices[vi].color;
                    rgb[0] = rgb[1] = rgb[2] = 1.0f;
                }
            }
            if (effectScale > 1.0f) {
                for (uint32_t vi : {idx0, idx1, idx2}) {
                    if (std::fabs(out.vertices[vi].tangent[3]) < 1.5f) {
                        out.vertices[vi].tangent[3] *= effectScale;
                    }
                }
            }

            bucket.push_back(idx0);
            const bool reverse = cullBack && cullBits == 0xc000u;
            bucket.push_back(reverse ? idx2 : idx1);
            bucket.push_back(reverse ? idx1 : idx2);

            const auto& v0 = out.vertices[idx0];
            const auto& v1 = out.vertices[idx1];
            const auto& v2 = out.vertices[idx2];

            const float e1x = v1.pos[0] - v0.pos[0];
            const float e1y = v1.pos[1] - v0.pos[1];
            const float e1z = v1.pos[2] - v0.pos[2];
            const float e2x = v2.pos[0] - v0.pos[0];
            const float e2y = v2.pos[1] - v0.pos[1];
            const float e2z = v2.pos[2] - v0.pos[2];
            const float nx = e1y * e2z - e1z * e2y;
            const float ny = e1z * e2x - e1x * e2z;
            const float nz = e1x * e2y - e1y * e2x;

            for (uint32_t vi : {idx0, idx1, idx2}) {
                // Only synthesize triangle normal if unpacked BO1 GfxWorldVertex::normal was zero
                auto& vn = out.vertices[vi].normal;
                if (vn[0]*vn[0] + vn[1]*vn[1] + vn[2]*vn[2] < 1e-4f) {
                    vn[0] += nx; vn[1] += ny; vn[2] += nz;
                }
            }
        }
    }

    for (auto& v : out.vertices) {
        const float len = std::sqrt(v.normal[0]*v.normal[0] + v.normal[1]*v.normal[1] + v.normal[2]*v.normal[2]);
        if (len > 1e-5f) {
            v.normal[0] /= len; v.normal[1] /= len; v.normal[2] /= len;
        } else {
            v.normal[0] = 0.0f; v.normal[1] = 0.0f; v.normal[2] = 1.0f;
        }
    }

    // 1b. Copiar geometria de submodelos (ya con normales finales) a su almacen dinamico
    {
        std::vector<std::unordered_map<uint32_t, uint32_t>> remap(g_brushModels.size());
        int bmSurfs = 0, bmModelsWithGeo = 0;
        for (const auto& pb : pendingBrushSurfs) {
            auto& geom = g_brushModels[pb.model];
            auto& rm = remap[pb.model];
            bo1::BrushModelSurfGroup* grp = nullptr;
            for (auto& g : geom.groups) {
                if (g.textureIndex == pb.tex && g.lightmapIndex == pb.lm &&
                    g.renderMode == pb.mode && g.sortKey == pb.sortKey &&
                    g.reflectionProbeIndex == pb.probeIdx) {
                    grp = &g;
                    break;
                }
            }
            if (!grp) {
                geom.groups.push_back({ pb.tex, pb.lm, pb.mode, pb.sortKey, pb.probeIdx, {} });
                grp = &geom.groups.back();
            }
            const GfxSurface& surf = w->dpvs.surfaces[pb.surf];
            const uint32_t firstV = static_cast<uint32_t>(surf.tris.firstVertex);
            const uint32_t baseI  = static_cast<uint32_t>(surf.tris.baseIndex);
            for (uint32_t t = 0; t < surf.tris.triCount; ++t) {
                uint32_t tri[3];
                bool ok = true;
                for (int k = 0; k < 3; ++k) {
                    tri[k] = firstV + srcIdx[baseI + t * 3 + k];
                    if (tri[k] >= vCount) ok = false;
                }
                if (!ok) continue;
                for (int k = 0; k < 3; ++k) {
                    auto it = rm.find(tri[k]);
                    uint32_t local;
                    if (it == rm.end()) {
                        local = static_cast<uint32_t>(geom.verts.size());
                        geom.verts.push_back(out.vertices[tri[k]]);
                        rm.emplace(tri[k], local);
                    } else {
                        local = it->second;
                    }
                    grp->indices.push_back(local);
                }
            }
            ++bmSurfs;
        }
        for (size_t m = 1; m < g_brushModels.size(); ++m) {
            if (g_brushModels[m].verts.empty()) continue;
            ++bmModelsWithGeo;
            if (bmModelsWithGeo <= 24) {
                const auto& g = g_brushModels[m];
                DB_LOGI("[BMODEL %zu] verts=%zu grupos=%zu bounds=(%.0f %.0f %.0f)-(%.0f %.0f %.0f)",
                        m, g.verts.size(), g.groups.size(),
                        g.boundsMin[0], g.boundsMin[1], g.boundsMin[2],
                        g.boundsMax[0], g.boundsMax[1], g.boundsMax[2]);
            }
        }
        DB_LOGI("[BMODELS] %d superficies de %d submodelos movidas a pase dinamico (modelCount=%d)",
                bmSurfs, bmModelsWithGeo, w->modelCount);
    }

    // 2. Props estaticos del mapa con iluminacion real del LightGrid BO1 + LOD inteligente (60 FPS)
    auto encodeLgTint = [](const float lgLin[3], float outTint[3]) {
        // Codificacion sqrt(lin * 0.25) para decodificar lg = c*c*4.0 en bsp_world.frag (preserva sombras profundas!)
        for (int c = 0; c < 3; ++c) {
            outTint[c] = std::sqrt(std::max(0.0005f, std::min(1.0f, lgLin[c] * 0.25f)));
        }
    };
    if (w->dpvs.smodelDrawInsts && w->dpvs.smodelCount > 0) {
        const uint32_t smCount = w->dpvs.smodelCount;
        for (uint32_t i = 0; i < smCount; ++i) {
            const GfxStaticModelDrawInst& sm = w->dpvs.smodelDrawInsts[i];
            if (!sm.model) {
                audit.record("model_null", std::to_string(i).c_str(), "static");
                continue;
            }
            float lgLin[3] = { 0.18f, 0.18f, 0.20f };
            const float* samplePos = w->dpvs.smodelInsts
                ? w->dpvs.smodelInsts[i].lightingOrigin : sm.placement.origin;
            bo1::SampleWorldLightGrid(samplePos, lgLin);
            if (w->dpvs.smodelInsts) {
                const uint32_t gl = w->dpvs.smodelInsts[i].groundLighting.packed;
                const float lb = ((gl >>  0) & 0xFF) / 255.0f;
                const float lg = ((gl >>  8) & 0xFF) / 255.0f;
                const float lr = ((gl >> 16) & 0xFF) / 255.0f;
                if (lr + lg + lb > 0.02f) {
                    lgLin[0] = 0.65f * lgLin[0] + 0.35f * (lr * lr);
                    lgLin[1] = 0.65f * lgLin[1] + 0.35f * (lg * lg);
                    lgLin[2] = 0.65f * lgLin[2] + 0.35f * (lb * lb);
                }
            }
            float lightTint[3];
            encodeLgTint(lgLin, lightTint);
            const float sc = (sm.placement.scale > 0.001f && sm.placement.scale < 100.0f) ? sm.placement.scale : 1.0f;
            const uint8_t smProbe = (sm.reflectionProbeIndex < worldProbeToIdx.size())
                                        ? worldProbeToIdx[sm.reflectionProbeIndex] : 0u;
            if (appendXModelInstance(sm.model, sm.placement.origin, sm.placement.axis, sc, lightTint, true, smProbe)) {
                ++out.staticModelInstances;
            }
        }
    }

    // 3. Entidades script_model de MapEnts en LOD 0 nitido (maquinas de perks, caja, puertas, barreras)
    if (mapEnts) {
        const auto entProps = ParseModelEntitiesFromMapEnts(mapEnts);
        for (const auto& ep : entProps) {
            XAssetHeader h = FindRegisteredAsset(ASSET_TYPE_XMODEL, ep.modelName.c_str());
            if (h.model) {
                float lgLin[3] = { 0.18f, 0.18f, 0.20f };
                bo1::SampleWorldLightGrid(ep.origin, lgLin);
                float entTint[3];
                encodeLgTint(lgLin, entTint);
                if (appendXModelInstance(h.model, ep.origin, ep.axis, ep.scale, entTint, false,
                                         bo1::FindNearestReflectionProbe(ep.origin))) {
                    ++out.entityModelInstances;
                }
            } else audit.record("model_missing", ep.modelName.c_str(), "entity");
        }
    }

    DB_LOGI("HDR sky triangles: %u", skyTriangles);
    if (hiddenLightCards) DB_LOGI("Kino: skipped %u unlit white surfaces", hiddenLightCards);
    out.indices.reserve(iCount);
    out.batches.clear();
    // Construir lotes del mundo (BSP + props estaticos) ordenados por pase autentico BO1:
    // 1) Opaque / AlphaTest (agrupados por lightmap + textura)
    // 2) Decals / Multiply / AlphaBlend (cristal) / Additive (tiza, halos) ordenados por Material::info.sortKey
    struct PendingWorldBatch {
        BatchKey key;
        const std::vector<uint32_t>* indices = nullptr;
    };
    std::vector<PendingWorldBatch> sortedBatches;
    sortedBatches.reserve(worldBuckets.size());
    for (const auto& kv : worldBuckets) {
        if (!kv.second.empty()) {
            sortedBatches.push_back({ kv.first, &kv.second });
        }
    }
    std::sort(sortedBatches.begin(), sortedBatches.end(),
              [](const PendingWorldBatch& a, const PendingWorldBatch& b) {
                  const bool aTrans = (a.key.mode != bo1::MaterialRenderMode::Opaque &&
                                       a.key.mode != bo1::MaterialRenderMode::AlphaTest);
                  const bool bTrans = (b.key.mode != bo1::MaterialRenderMode::Opaque &&
                                       b.key.mode != bo1::MaterialRenderMode::AlphaTest);
                  if (aTrans != bTrans) return !aTrans; // Opaque/AlphaTest always before translucent
                  if (aTrans) {
                      if (a.key.sortKey != b.key.sortKey) return a.key.sortKey < b.key.sortKey;
                      if (a.key.mode != b.key.mode) return static_cast<uint8_t>(a.key.mode) < static_cast<uint8_t>(b.key.mode);
                  } else {
                      if (a.key.mode != b.key.mode) return static_cast<uint8_t>(a.key.mode) < static_cast<uint8_t>(b.key.mode);
                      if (a.key.lmIdx != b.key.lmIdx) return a.key.lmIdx < b.key.lmIdx;
                  }
                  return a.key.texIdx < b.key.texIdx;
              });

    int modeCounts[6]{};
    for (const auto& sb : sortedBatches) {
        bo1::DrawBatch batch{};
        batch.textureIndex         = sb.key.texIdx;
        batch.lightmapIndex        = sb.key.lmIdx;
        batch.renderMode           = sb.key.mode;
        batch.cullBack             = sb.key.cullBack;
        batch.sortKey              = sb.key.sortKey;
        batch.reflectionProbeIndex = sb.key.probeIdx;
        batch.firstIndex           = static_cast<uint32_t>(out.indices.size());
        batch.indexCount           = static_cast<uint32_t>(sb.indices->size());
        out.indices.insert(out.indices.end(), sb.indices->begin(), sb.indices->end());
        out.batches.push_back(batch);
        ++modeCounts[static_cast<size_t>(sb.key.mode) % 6];
    }
    DB_LOGI("[BATCHES] Mundo=%zu (opaque=%d alphaTest=%d alphaBlend=%d decal=%d additive=%d multiply=%d)",
            out.batches.size(), modeCounts[0], modeCounts[1], modeCounts[2], modeCounts[3], modeCounts[4], modeCounts[5]);

    // 4. Extraer XModels dinamicos (armas 1a persona de WeaponVariantDef + zombies reales!)
    auto buildDynamicMeshFromModels = [&](const std::string& meshName,
                                          const std::vector<const XModel*>& models,
                                          const std::vector<float>& zOffsets,
                                          float uniformScale) -> int {
        std::unordered_map<uint32_t, std::vector<uint32_t>> dynBuckets;
        float mn[3] = {  1e9f,  1e9f,  1e9f };
        float mx[3] = { -1e9f, -1e9f, -1e9f };
        bool any = false;

        for (size_t mi = 0; mi < models.size(); ++mi) {
            const XModel* m = models[mi];
            if (!m) continue;
            if (m->name && m->name[0] == ',') {
                XAssetHeader rm = FindRegisteredAsset(ASSET_TYPE_XMODEL, m->name + 1);
                if (rm.model) m = rm.model;
            }
            if (!m->surfs || !m->materialHandles || m->numLods == 0) {
                audit.record("model_geometry", m->name, "dynamic");
                continue;
            }

            const XModelLodInfo& lod = m->lodInfo[0];
            if (lod.numsurfs == 0 || lod.surfIndex + lod.numsurfs > m->numsurfs) {
                audit.record("model_lod", m->name, "dynamic");
                continue;
            }
            const float zOff = (mi < zOffsets.size()) ? zOffsets[mi] : 0.0f;

            for (uint32_t s = 0; s < lod.numsurfs; ++s) {
                const XSurface& surf = m->surfs[lod.surfIndex + s];
                const Material* mat  = m->materialHandles[lod.surfIndex + s];
                const char* matName  = (mat && mat->info.name) ? mat->info.name : nullptr;
                if (ShouldSkipMaterial(matName)) continue;
                if (!surf.verts0 || !surf.triIndices || surf.vertCount == 0 || surf.triCount == 0) continue;

                const uint32_t texIdx = resolveMaterialTex(mat, 256u);
                auto& bucket = dynBuckets[texIdx];

                const uint32_t baseV = static_cast<uint32_t>(out.vertices.size());
                out.vertices.resize(baseV + surf.vertCount);

                for (uint32_t v = 0; v < surf.vertCount; ++v) {
                    const GfxPackedVertex& pv = surf.verts0[v];
                    auto& dst = out.vertices[baseV + v];
                    dst.pos[0] = pv.xyz[0] * uniformScale;
                    dst.pos[1] = pv.xyz[1] * uniformScale;
                    dst.pos[2] = pv.xyz[2] * uniformScale + zOff;

                    for (int a = 0; a < 3; ++a) {
                        if (dst.pos[a] < mn[a]) mn[a] = dst.pos[a];
                        if (dst.pos[a] > mx[a]) mx[a] = dst.pos[a];
                    }

                    UnpackBo1UnitVec(pv.normal, dst.normal);
                    UnpackBo1UnitVec(pv.tangent, dst.tangent);
                    const float effectScale = bo1::MaterialEffectScale(mat);
                    dst.tangent[3] = ((pv.binormalSign < 0.0f) ? -1.0f : 1.0f) * effectScale;
                    UnpackBo1TexCoords(pv.texCoord.packed, dst.uv);
                dst.lmUv[0] = -1.0f;
                dst.lmUv[1] = -1.0f;

                    const uint32_t c = pv.color.packed;
                    const float cb = ((c >>  0) & 0xFF) / 255.0f;
                    const float cg = ((c >>  8) & 0xFF) / 255.0f;
                    const float cr = ((c >> 16) & 0xFF) / 255.0f;
                    dst.color[0] = 0.65f + 0.35f * cr;
                    dst.color[1] = 0.65f + 0.35f * cg;
                    dst.color[2] = 0.65f + 0.35f * cb;
                }

                const uint32_t idxTotal = static_cast<uint32_t>(surf.triCount) * 3u;
                bucket.reserve(bucket.size() + idxTotal);
                for (uint32_t k = 0; k < idxTotal; ++k) {
                    uint16_t li = surf.triIndices[k];
                    if (li < surf.vertCount) bucket.push_back(baseV + li);
                }
                any = true;
            }
        }

        if (!any) return -1;
        bo1::DynamicMeshDef def{};
        def.name = meshName;
        for (int a = 0; a < 3; ++a) { def.boundsMin[a] = mn[a]; def.boundsMax[a] = mx[a]; }
        for (auto& kv : dynBuckets) {
            if (kv.second.empty()) continue;
            bo1::DrawBatch batch{};
            batch.textureIndex = kv.first;
            batch.firstIndex   = static_cast<uint32_t>(out.indices.size());
            batch.indexCount   = static_cast<uint32_t>(kv.second.size());
            out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
            def.batches.push_back(batch);
        }
        const int idx = static_cast<int>(out.dynamicMeshes.size());
        out.dynamicMeshes.push_back(std::move(def));
        return idx;
    };

    // 4a. Extraer armas reales de BO1 Zombies (WeaponVariantDef -> gunXModel[0])
    struct DesiredWeap { const char* internalName; const char* displayName; bool forceAuto; };
    const DesiredWeap kDesiredWeapons[] = {
        { "m1911_zm",      "M1911",       false },
        { "m14_zm",        "M14",         false },
        { "olympia_zm",    "Olympia",     false },
        { "mp40_zm",       "MP40",        true  },
        { "ak74u_zm",      "AK74u",       true  },
        { "stakeout_zm",   "Stakeout",    false },
        { "mpl_zm",        "MPL",         true  },
        { "pm63_zm",       "PM63",        true  },
        { "mp5k_zm",       "MP5K",        true  },
        { "m16_zm",        "M16",         true  },
        { "galil_zm",      "Galil",       true  },
        { "commando_zm",   "Commando",    true  },
        { "python_zm",     "Python",      false },
        { "spas_zm",       "SPAS-12",     false },
        { "hk21_zm",       "HK21",        true  },
        { "rpk_zm",        "RPK",         true  },
        { "ray_gun_zm",    "Ray Gun",     false },
        { "thundergun_zm", "Thundergun",  false }
    };

    auto tryAddWeapon = [&](const WeaponVariantDef* wv, const char* niceName, bool forceAuto) {
        if (!wv || !wv->weapDef || !wv->weapDef->gunXModel) return;
        const XModel* gunModel = wv->weapDef->gunXModel[0];
        if (!gunModel) return;
        const std::string iname = wv->szInternalName ? ToLowerAssetKey(wv->szInternalName) : std::string();
        for (const auto& ex : out.weapons) {
            if (ex.internalName == iname) return;
        }
        int meshIdx = buildDynamicMeshFromModels("weap:" + iname, { gunModel }, { 0.0f }, 1.0f);
        if (meshIdx < 0) return;

        bo1::WeaponInfo wi{};
        wi.internalName = iname;
        wi.displayName  = niceName ? niceName : iname;
        wi.meshIndex    = meshIdx;
        wi.clipSize     = std::max(1, std::min(200, wv->iClipSize > 0 ? wv->iClipSize : 8));
        wi.maxAmmo      = std::max(wi.clipSize * 2, wv->weapDef->iMaxAmmo > 0 ? wv->weapDef->iMaxAmmo : wi.clipSize * 6);
        wi.damage       = std::max(15, wv->weapDef->damage > 0 ? wv->weapDef->damage : 40);
        wi.fireTimeMs   = std::max(60, std::min(1500, wv->weapDef->iFireTime > 0 ? wv->weapDef->iFireTime : 150));
        wi.reloadTimeMs = std::max(600, std::min(4000, wv->iReloadTime > 0 ? wv->iReloadTime : 1600));
        wi.fullAuto     = forceAuto || (wv->weapDef->fireType == WEAPON_FIRETYPE_FULLAUTO);
        for (int a = 0; a < 3; ++a) {
            wi.boundsMin[a] = out.dynamicMeshes[meshIdx].boundsMin[a];
            wi.boundsMax[a] = out.dynamicMeshes[meshIdx].boundsMax[a];
        }
        out.weapons.push_back(std::move(wi));
    };

    for (const auto& dw : kDesiredWeapons) {
        XAssetHeader h = FindRegisteredAsset(ASSET_TYPE_WEAPON, dw.internalName);
        if (h.weapon) {
            tryAddWeapon(h.weapon, dw.displayName, dw.forceAuto);
        }
    }
    // Tambien registrar el resto de armas cargadas (botellas de perks, armas mejoradas, granadas, etc.)
    for (const auto& kv : g_assets[ASSET_TYPE_WEAPON].byName) {
        if (out.weapons.size() >= 64) break;
        tryAddWeapon(kv.second.weapon, kv.first.c_str(), false);
    }

    // 4b-pre. Pre-decodificar texturas de TODOS los XModels registrados para que ningun script_model/zombie/arma quede blanco
    for (const auto& kv : g_assets[ASSET_TYPE_XMODEL].byName) {
        const std::string& n = kv.first;
        const XModel* m = kv.second.model;
        if (!m || !m->surfs || !m->materialHandles || m->numLods == 0) {
            audit.record("registry_no_geometry", n.c_str());
            continue;
        }
        const uint32_t prefDim = (n.rfind("c_", 0) == 0 || n.rfind("char_", 0) == 0 ||
                                  n.rfind("t5_", 0) == 0 || n.rfind("weapon_", 0) == 0 ||
                                  n.rfind("viewmodel_", 0) == 0) ? 256u : 128u;
        uint32_t bestFallbackTex = 0;
        for (uint32_t s = 0; s < m->numsurfs; ++s) {
            const Material* mat = m->materialHandles[s];
            if (mat && !ShouldSkipMaterial(mat->info.name)) {
                const uint32_t tid = resolveMaterialTex(mat, prefDim);
                if (tid != 0 && bestFallbackTex == 0) {
                    bestFallbackTex = tid;
                }
            }
        }
        // Si un sub-material stub de LOD 0 (ej. *_linen/*_lthr/*_metal en zombies) quedo sin textura (0),
        // heredar la textura difusa real resuelta en LOD 1/2 del MISMO XModel (comparten el mismo atlas UV).
        if (bestFallbackTex != 0) {
            for (uint32_t s = 0; s < m->numsurfs; ++s) {
                const Material* mat = m->materialHandles[s];
                if (!mat || ShouldSkipMaterial(mat->info.name)) continue;
                auto it = g_materialToTexIdx.find(mat);
                if (it != g_materialToTexIdx.end() && it->second == 0) {
                    audit.record("atlas_fallback", mat->info.name, n.c_str());
                    it->second = bestFallbackTex;
                    if (mat->info.name && mat->info.name[0]) {
                        const char* cn = (mat->info.name[0] == ',') ? (mat->info.name + 1) : mat->info.name;
                        g_materialNameToTexIdx[cn] = bestFallbackTex;
                    }
                }
            }
        }
    }

    // 4a-fx. Subir a Vulkan las texturas reales de sprites FxEffectDef (muzzle flash, sangre, chispas, explosiones)
    {
        std::unordered_set<uint32_t> uploaded;
        auto uploadFx = [&](const FxEffectDef* fx) {
            if (!fx || !fx->elemDefs) return;
            const int total = fx->elemDefCountOneShot + fx->elemDefCountLooping;
            for (int e = 0; e < total && e < 64 && uploaded.size() < 48; ++e) {
                const FxElemDef& el = fx->elemDefs[e];
                if (el.elemType > 3u || el.visualCount == 0u) continue;
                const Material* mat = (el.visualCount == 1u)
                                          ? el.visuals.instance.material
                                          : (el.visuals.array ? el.visuals.array[0].material : nullptr);
                if (mat && mat->info.name && mat->info.name[0]) {
                    const uint32_t tid = resolveMaterialTex(mat, 128u);
                    if (tid != 0 && !uploaded.count(tid) && tid < out.materials.size() && out.materials[tid].diffuseIdx < out.textures.size()) {
                        // Additive BO1 FX sprites (DXT1, black background, alpha=255 everywhere):
                        // derive alpha from luminance so opaque-pass alpha-cutout discards the black box cleanly!
                        auto& fxTex = out.textures[out.materials[tid].diffuseIdx];
                        const size_t nPix = fxTex.pixels.size() / 4u;
                        uint8_t minA = 255;
                        for (size_t p = 0; p < nPix; ++p) {
                            const uint8_t a = fxTex.pixels[p * 4u + 3u];
                            if (a < minA) { minA = a; if (minA < 245) break; }
                        }
                        if (minA >= 245) {
                            for (size_t p = 0; p < nPix; ++p) {
                                const uint8_t r = fxTex.pixels[p * 4u + 0u];
                                const uint8_t g = fxTex.pixels[p * 4u + 1u];
                                const uint8_t b = fxTex.pixels[p * 4u + 2u];
                                fxTex.pixels[p * 4u + 3u] = std::max(r, std::max(g, b));
                            }
                        }
                        uploaded.insert(tid);
                    }
                }
            }
        };
        // Reserve space for actual projectile effects before the name scan.
        for (const auto& weapon : g_weaponPool) {
            if (weapon.weapDef) uploadFx(weapon.weapDef->projExplosionEffect);
        }
        if (!g_impactFxPool.empty() && g_impactFxPool.back().table) {
            for (int row = 12; row <= 14; ++row)
                for (const auto* fx : g_impactFxPool.back().table[row].nonflesh)
                    uploadFx(fx);
        }
        for (const auto& kv : g_assets[ASSET_TYPE_FX].byName) {
            const std::string& fn = kv.first;
            const FxEffectDef* fx = kv.second.fx;
            if (!fx || !fx->elemDefs) continue;
            const bool isCombatFx =
                (fn.find("blood") != std::string::npos || fn.find("flesh") != std::string::npos ||
                 fn.find("muzzle") != std::string::npos || fn.find("flash") != std::string::npos ||
                 fn.find("bullet") != std::string::npos || fn.find("spark") != std::string::npos ||
                 fn.find("impact") != std::string::npos || fn.find("grenade") != std::string::npos ||
                 fn.find("explo") != std::string::npos);
            if (!isCombatFx) continue;
            uploadFx(fx);
        }
        const int fxTexLoaded = static_cast<int>(uploaded.size());
        DB_LOGI("[FX-TEX] Uploaded %d authentic FxEffectDef sprite textures to Vulkan pool", fxTexLoaded);
    }

    // 4b. Extraer XModels reales de Zombies (cuerpo humanoide + cabeza de common_zombie.ff / mapa)
    std::vector<const XModel*> zBodies;
    std::vector<const XModel*> zHeads;
    for (const auto& kv : g_assets[ASSET_TYPE_XMODEL].byName) {
        const std::string& n = kv.first;
        const XModel* m = kv.second.model;
        if (!m || !m->surfs || m->numLods == 0) continue;

        // SOLO personajes reales (prefijo "c_" o "char_"), nunca props como "zombie_theater_projector" o "static_zombie_*"!
        const bool isCharModel = (n.rfind("c_", 0) == 0 || n.rfind("char_", 0) == 0);
        if (!isCharModel) continue;

        if (n.find("gib") != std::string::npos || n.find("arm") != std::string::npos ||
            n.find("leg") != std::string::npos || n.find("view") != std::string::npos ||
            n.find("crawler") != std::string::npos || n.find("dog") != std::string::npos ||
            n.find("quad") != std::string::npos || n.find("hat") != std::string::npos ||
            n.find("gear") != std::string::npos || n.find("hand") != std::string::npos ||
            n.find("corpse") != std::string::npos || n.find("cap") != std::string::npos ||
            n.find("helmet") != std::string::npos) {
            continue;
        }

        const float height = m->maxs[2] - m->mins[2];
        if (n.find("head") != std::string::npos) {
            if (height >= 4.0f && height <= 25.0f) {
                if (n.find("zom") != std::string::npos) zHeads.insert(zHeads.begin(), m);
                else zHeads.push_back(m);
            }
        } else if (n.find("body") != std::string::npos || n.find("_fb") != std::string::npos ||
                   n.find("torso") != std::string::npos || n.find("honorguard") != std::string::npos ||
                   n.find("zombie") != std::string::npos) {
            if (height >= 35.0f && height <= 95.0f) {
                if (n.find("zom") != std::string::npos || n.find("honorguard") != std::string::npos) {
                    zBodies.insert(zBodies.begin(), m);
                } else {
                    zBodies.push_back(m);
                }
            }
        }
    }

    const size_t maxZomVariants = std::min<size_t>(4, zBodies.size());
    for (size_t i = 0; i < maxZomVariants; ++i) {
        const XModel* body = zBodies[i];
        const bool isFullBody = (body->name && (strcasestr(body->name, "_fb") != nullptr ||
                                                (body->maxs[2] - body->mins[2]) > 64.0f));
        const XModel* head = (isFullBody || zHeads.empty()) ? nullptr : zHeads[i % zHeads.size()];
        const float bodyZOff = -body->mins[2];
        std::vector<const XModel*> parts = { body };
        std::vector<float> zOffs = { bodyZOff };
        if (head) {
            const float headZOff = (body->maxs[2] + bodyZOff) - head->mins[2] - 3.0f;
            parts.push_back(head);
            zOffs.push_back(headZOff);
        }
        int zMeshIdx = buildDynamicMeshFromModels(std::string("zombie:") + (body->name ? body->name : "zom"),
                                                  parts, zOffs, 1.0f);
        if (zMeshIdx >= 0) {
            out.zombieMeshIndices.push_back(zMeshIdx);
            DB_LOGI("[ZOMBIE MODEL] %s (h=%.1f, head=%s)",
                    body->name ? body->name : "?", body->maxs[2] - body->mins[2],
                    (head && head->name) ? head->name : "none");
        }
    }

    DB_LOGI("[DYNAMIC ASSETS] armas=%zu (de %zu WeaponDefs, primera=%s) | zombies=%zu (bodies=%zu, heads=%zu)",
            out.weapons.size(), g_assets[ASSET_TYPE_WEAPON].byName.size(),
            out.weapons.empty() ? "ninguna" : out.weapons[0].internalName.c_str(),
            out.zombieMeshIndices.size(), zBodies.size(), zHeads.size());

    out.renderedSurfaces = renderedSurfs;
}

bool LoadSingleZoneFile(const std::string& ffPath, const std::string& zoneName, std::string& outErr) {
    FILE* fp = std::fopen(ffPath.c_str(), "rb");
    if (!fp) return false;

    void* rawReadBuf = nullptr;
    if (posix_memalign(&rawReadBuf, 16, 0x80000) != 0 || !rawReadBuf) {
        std::fclose(fp);
        outErr = "Sin memoria para buffer 512 KB";
        return false;
    }

    XBlock blocks[7]{};
    bool ok = false;
    g_comErrorArmed = true;
    if (setjmp(g_comErrorJmp) == 0) {
        DB_LoadXFile(ffPath.c_str(), fp, zoneName.c_str(), blocks, nullptr,
                     static_cast<unsigned __int8*>(rawReadBuf), 0, 0);
        ok = true;
    } else {
        outErr = g_lastComError;
    }
    g_comErrorArmed = false;
    std::free(rawReadBuf);
    return ok;
}

bool FileExists(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

} // namespace

// =============================================================================
// Simbolos requeridos por libbo1_database.a
// =============================================================================
#include <clientscript/cscr_parser.h>

static XAssetHeader MakeDefaultAsset(XAssetType type, const char* name) {
    if (type == ASSET_TYPE_STRINGTABLE) {
        static StringTable s_defTable{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defTable, 0, sizeof(s_defTable));
            s_defTable.name = "default";
            init = true;
        }
        return XAssetHeader(&s_defTable);
    }
    if (type == ASSET_TYPE_PHYSPRESET) {
        static PhysPreset s_defPhys{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defPhys, 0, sizeof(s_defPhys));
            s_defPhys.name = "default";
            s_defPhys.mass = 1.0f;
            init = true;
        }
        return XAssetHeader(&s_defPhys);
    }
    if (type == ASSET_TYPE_IMPACT_FX) {
        static FxImpactTable s_defImpact{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defImpact, 0, sizeof(s_defImpact));
            s_defImpact.name = "default";
            init = true;
        }
        return XAssetHeader(&s_defImpact);
    }
    if (type == ASSET_TYPE_FX) {
        static FxEffectDef s_defFx{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defFx, 0, sizeof(s_defFx));
            s_defFx.name = "default";
            init = true;
        }
        return XAssetHeader(&s_defFx);
    }
    if (type == ASSET_TYPE_LOCALIZE_ENTRY) {
        static LocalizeEntry s_defLoc{};
        s_defLoc.name = name ? name : "";
        s_defLoc.value = name ? name : "";
        return XAssetHeader(&s_defLoc);
    }
    if (type == ASSET_TYPE_XANIMPARTS) {
        static XAnimParts s_defAnim{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defAnim, 0, sizeof(s_defAnim));
            s_defAnim.name = "void";
            init = true;
        }
        return XAssetHeader(&s_defAnim);
    }
    if (type == ASSET_TYPE_XMODEL) {
        XAssetHeader fallback = FindRegisteredAsset(ASSET_TYPE_XMODEL, "defaultactor");
        if (fallback.model) return fallback;
        fallback = FindRegisteredAsset(ASSET_TYPE_XMODEL, "void");
        if (fallback.model) return fallback;
        static XModel s_defModel{};
        static bool init = false;
        if (!init) {
            std::memset(&s_defModel, 0, sizeof(s_defModel));
            s_defModel.name = "void";
            init = true;
        }
        return XAssetHeader(&s_defModel);
    }
    if (type == ASSET_TYPE_WEAPON) {
        XAssetHeader fallback = FindRegisteredAsset(ASSET_TYPE_WEAPON, "defaultweapon_mp");
        if (fallback.weapon) return fallback;
        fallback = FindRegisteredAsset(ASSET_TYPE_WEAPON, "defaultweapon");
        if (fallback.weapon) return fallback;
    }
    return XAssetHeader(nullptr);
}

XAssetHeader DB_FindXAssetHeader(XAssetType type, char* name, bool allowCreateDefault, int) {
    if (type < 0 || type >= ASSET_TYPE_COUNT) return XAssetHeader(nullptr);
    // CG_RegisterImpactEffects_FastFile requests the map table by empty name.
    if (type == ASSET_TYPE_IMPACT_FX && name && !*name && !g_impactFxPool.empty()) {
        XAssetHeader impact(nullptr);
        impact.impactFx = &g_impactFxPool.back();
        return impact;
    }
    if (type == ASSET_TYPE_CLIPMAP || type == ASSET_TYPE_CLIPMAP_PVS) {
        if (g_hasClipMap && g_hasMapEnts && !cm.mapEnts) cm.mapEnts = &g_loadedMapEntsCopy;
        return g_hasClipMap ? XAssetHeader(&cm) : XAssetHeader(nullptr);
    }
    if (type == ASSET_TYPE_COMWORLD) {
        return g_hasComWorld ? XAssetHeader(&comWorld) : XAssetHeader(nullptr);
    }
    if (type == ASSET_TYPE_GAMEWORLD_SP || type == ASSET_TYPE_GAMEWORLD_MP) {
        return g_hasGameWorld ? XAssetHeader(&gameWorldMp) : XAssetHeader(nullptr);
    }
    if (type == ASSET_TYPE_MAP_ENTS) {
        return g_hasMapEnts ? XAssetHeader(&g_loadedMapEntsCopy) : XAssetHeader(nullptr);
    }
    if (type == ASSET_TYPE_GFXWORLD) {
        return g_hasGfxWorld ? XAssetHeader(&g_loadedGfxWorldCopy) : XAssetHeader(nullptr);
    }
    auto result = FindRegisteredAsset(type, name);
    bool foundReal = (result.data != nullptr);
    if (foundReal && DB_XAssetGetNameHandler[type]) {
        const char* assetName = DB_XAssetGetNameHandler[type](&result);
        if (assetName && assetName[0] == ',') foundReal = false;
    }
    if (!foundReal) {
        if (type == ASSET_TYPE_XMODEL || type == ASSET_TYPE_IMAGE || type == ASSET_TYPE_MATERIAL)
            audit.record(type == ASSET_TYPE_XMODEL ? "lookup_model" :
                         type == ASSET_TYPE_IMAGE ? "lookup_image" : "lookup_material",
                         name, allowCreateDefault ? "fallback_requested" : "optional");
        if (type == ASSET_TYPE_RAWFILE && name && name[0]) {
            DB_LOGW("[DB-MISS] rawfile '%s' not in loaded zones", name);
        }
        if (allowCreateDefault && type != ASSET_TYPE_RAWFILE) {
            return MakeDefaultAsset(type, name);
        }
        return XAssetHeader(nullptr);
    }
    if (type == ASSET_TYPE_RAWFILE) {
        const auto* raw = result.rawfile;
        if (!raw || !raw->name || raw->name[0] == ',' || !raw->buffer) return XAssetHeader(nullptr);
        const char* ext = std::strrchr(raw->name, '.');
        if (ext && (!strcasecmp(ext, ".gsc") || !strcasecmp(ext, ".csc"))) {
            uint32_t lengths[2];
            if (raw->len < 8) return XAssetHeader(nullptr);
            std::memcpy(lengths, raw->buffer, sizeof(lengths));
            if (!lengths[0] || lengths[0] > 8*1024*1024 || !lengths[1] ||
                lengths[1] > unsigned(raw->len - 8)) return XAssetHeader(nullptr);
        }
    }
    return result;
}
bool DB_IsXAssetDefault(XAssetType type, const char* name) {
    return !DB_FindXAssetHeader(type, const_cast<char*>(name), false, 0).data;
}

void __cdecl DB_SyncXAssets() {}

int __cdecl DB_GetAllXAssetOfType(XAssetType type, XAssetHeader* assets, int maxCount) {
    if (type < 0 || type >= ASSET_TYPE_COUNT || !assets || maxCount <= 0) return 0;
    int count = 0;
    for (const auto& kv : g_assets[type].byName) {
        if (count >= maxCount) break;
        if (!kv.second.data) continue;
        if (DB_XAssetGetNameHandler[type]) {
            const char* n = DB_XAssetGetNameHandler[type](&kv.second);
            if (n && n[0] == ',') continue;
        }
        assets[count++] = kv.second;
    }
    return count;
}

void __cdecl DB_EnumXAssets(XAssetType type, void (__cdecl *func)(XAssetHeader, void*), void* inData, bool /*includeOverride*/) {
    if (type < 0 || type >= ASSET_TYPE_COUNT || !func) return;
    for (const auto& kv : g_assets[type].byName) {
        if (!kv.second.data) continue;
        if (DB_XAssetGetNameHandler[type]) {
            const char* n = DB_XAssetGetNameHandler[type](&kv.second);
            if (n && n[0] == ',') continue;
        }
        func(kv.second, inData);
    }
}

XAssetEntryPoolEntry* __cdecl DB_FindXAssetEntry(XAssetType type, const char* name) {
    if (type < 0 || type >= ASSET_TYPE_COUNT || !name || !name[0]) return nullptr;
    if (name[0] == ',') ++name;
    auto it = g_assetEntriesByKey[type].find(ToLowerAssetKey(name));
    return (it != g_assetEntriesByKey[type].end()) ? it->second : nullptr;
}

void __cdecl DB_ReplaceModel(const char* original, const char* replacement) {
    if (!original || !replacement) return;
    XAssetHeader rep = FindRegisteredAsset(ASSET_TYPE_XMODEL, replacement);
    if (!rep.model) return;
    const std::string key = ToLowerAssetKey(original);
    g_assets[ASSET_TYPE_XMODEL].byName[key] = rep;
    auto it = g_assetEntriesByKey[ASSET_TYPE_XMODEL].find(key);
    if (it != g_assetEntriesByKey[ASSET_TYPE_XMODEL].end() && it->second) {
        it->second->entry.asset.header = rep;
    }
}

char __cdecl DB_FileExists(const char* zoneName, FF_DIR /*source*/) {
    if (!zoneName || !zoneName[0]) return 0;
    const std::string leaf = std::string(zoneName) + ".ff";
    if (!g_activeMapSlug.empty()) {
        if (FileExists(g_activeDataRoot + "/maps/" + g_activeMapSlug + "/zone/Common/" + leaf)) return 1;
    }
    if (FileExists(g_activeDataRoot + "/game/zone/Common/" + leaf)) return 1;
    return 0;
}

void __cdecl DB_AddUserMapDir(char* /*zoneName*/) {}
const char* DB_GetModExtraZones() { return ""; }
bool DB_GetModExtraZoneName(int /*index*/, char* out, int outSize) {
    if (out && outSize > 0) out[0] = '\0';
    return false;
}
char* __cdecl DB_ReferencedFFChecksums() {
    static char empty[] = "";
    return empty;
}
char* __cdecl DB_ReferencedFFNameList() {
    static char buf[512]{};
    std::snprintf(buf, sizeof(buf), "%s", g_loadedZoneNames.c_str());
    return buf;
}

namespace bo1 {
const std::string& GetActiveDataRoot() { return g_activeDataRoot; }
const std::string& GetActiveMapSlug()  { return g_activeMapSlug; }
} // namespace bo1

namespace bo1::engine { void ResetLocalServerBeforeReload(); void StartLocalServerAndSpawnMap(const std::string& mapName); void CheckServerSyntax(const char*, const char*); }
extern const dvar_s* useFastFile;
#include <universal/q_parse.h>
static std::vector<std::string> mapBoxNames;
const std::vector<std::string>& bo1::MapBoxDisplayNames() { return mapBoxNames; }

// Preserve literal include_weapon calls when the client VM exits before
// populating level._display_box_weapons. Com_Parse skips comments.
static void ReadBoxIncludes(const char* path, const char* cursor) {
    Com_BeginParseSession(path);
    Com_SetSpaceDelimited(0);
    auto token = [&]() -> std::string {
        return cursor ? Com_Parse(&cursor)->token : "";
    };
    while (cursor) {
        if (token() != "include_weapon" || token() != "(") continue;
        if (!cursor) break;
        const auto* arg = Com_Parse(&cursor);
        if (arg->tokenType != PARSE_TOKEN_STRING) continue;
        const std::string name = arg->token;
        const auto separator = token();
        if (separator == ")" || (separator == "," && token() == "true"))
            mapBoxNames.push_back(name);
    }
    Com_EndParseSession();
    DB_LOGI("[BOX] %s display entries=%zu", path, mapBoxNames.size());
}

static void CheckMapScripts(const std::string& zone) {
    mapBoxNames.clear();
    const auto clientPath = "clientscripts/" + zone + ".csc";
    if (!useFastFile || !useFastFile->current.enabled) {
        DB_LOGE("[GSC] FastFile reader unavailable");
        return;
    }
    int gsc = 0, csc = 0, failed = 0;
    bool mapOk = false, modeOk = false;
    const auto mapPath = "maps/" + zone + ".gsc";
    for (const auto& entry : g_assets[ASSET_TYPE_RAWFILE].byName) {
        auto path = entry.first;
        if (path.size() < 4) continue;
        const bool server = path.compare(path.size()-4, 4, ".gsc") == 0;
        if (!server && path.compare(path.size()-4, 4, ".csc") != 0) continue;
        if (path != mapPath && path != clientPath && path != "maps/_zombiemode.gsc") {
#ifndef BO1_CHECK_ALL_SCRIPTS
            continue;
#endif
        }
        auto* raw = DB_FindXAssetHeader(ASSET_TYPE_RAWFILE, path.data(), false, 0).rawfile;
        if (!raw) {
            DB_LOGE("[GSC] invalid or unresolved %s", path.c_str());
            ++failed;
            continue;
        }
        uint32_t sizes[2];
        std::memcpy(sizes, raw->buffer, sizeof(sizes));
        const auto base = path.substr(0, path.size()-4);
        const auto inst = server ? SCRIPTINSTANCE_SERVER : SCRIPTINSTANCE_CLIENT;
        extern void AndroidFreeTempHigh(char*);
        std::unique_ptr<char, decltype(&AndroidFreeTempHigh)> source(
            Scr_ReadFile_FastFile(inst, base.c_str(), path.c_str(), nullptr, false), &AndroidFreeTempHigh);
        if (!source || source.get()[sizes[0]-1] != 0) {
            DB_LOGE("[GSC] decompression or terminator failed %s", path.c_str());
            ++failed;
            continue;
        }
        if (path == clientPath) ReadBoxIncludes(path.c_str(), source.get());
        if (server) ++gsc; else ++csc;
#ifndef NDEBUG
        if (path == mapPath || path == "maps/_zombiemode.gsc")
            bo1::engine::CheckServerSyntax(path.c_str(), source.get());
#endif
        if (path == mapPath) mapOk = true;
        if (path == "maps/_zombiemode.gsc") modeOk = true;
        if (path == mapPath || path == "maps/_zombiemode.gsc")
            DB_LOGI("[GSC] %s compressed=%u bytes=%u", path.c_str(), sizes[1], sizes[0]);
    }
    DB_LOGI("[GSC] read server=%d client=%d failed=%d map=%d mode=%d", gsc, csc, failed, mapOk, modeOk);
    int atrCount = 0;
    for (const auto& kv : g_assets[ASSET_TYPE_RAWFILE].byName) {
        if (kv.first.size() > 4 && kv.first.compare(kv.first.size() - 4, 4, ".atr") == 0) {
            ++atrCount;
            if (atrCount <= 12) DB_LOGI("[ATR] %s (len=%d)", kv.first.c_str(), kv.second.rawfile ? kv.second.rawfile->len : -1);
        }
    }
    DB_LOGI("[ATR] total=%d (generic_human=%d multiplayer=%d playeranimtypes=%d playeranim=%d)", atrCount,
            int(FindRegisteredAsset(ASSET_TYPE_RAWFILE, "animtrees/generic_human.atr").rawfile != nullptr),
            int(FindRegisteredAsset(ASSET_TYPE_RAWFILE, "animtrees/multiplayer.atr").rawfile != nullptr),
            int(FindRegisteredAsset(ASSET_TYPE_RAWFILE, "mp/playeranimtypes.txt").rawfile != nullptr),
            int(FindRegisteredAsset(ASSET_TYPE_RAWFILE, "mp/playeranim.script").rawfile != nullptr));
}

int __cdecl Sys_Milliseconds() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int>(ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL);
}

void __cdecl Com_Printf(int /*channel*/, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    DB_LOGI("%s", buf);
}

void __cdecl Com_Error(errorParm_t /*code*/, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_lastComError = buf;
    DB_LOGE("Com_Error: %s", buf);
    if (g_comErrorArmed) std::longjmp(g_comErrorJmp, 1);
}

bool Assert_MyHandler(const char* filename, int line, int, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    DB_LOGW("ASSERT %s:%d -> %s", filename ? filename : "?", line, buf);
    return true;
}

// va() ahora viene directamente de engine/universal/q_shared.cpp!

unsigned __int8* __cdecl _PMem_AllocNamed(
    unsigned int size, unsigned int alignment, int, unsigned int, const char* name, EMemTrack)
{
    if (alignment < 16) alignment = 16;
    void* ptr = nullptr;
    const size_t allocSize = (size == 0) ? 16 : static_cast<size_t>(size);
    if (posix_memalign(&ptr, alignment, allocSize) != 0 || !ptr) return nullptr;
    std::memset(ptr, 0, allocSize);
    // Scr_InitVariables allocates once per instance, across map changes.
    if (name && std::strcmp(name, "ScriptVars") == 0) {
        using Block = std::unique_ptr<void, decltype(&std::free)>;
        static std::mutex lock;
        static std::vector<Block> blocks;
        Block owned(ptr, &std::free);
        std::lock_guard<std::mutex> guard(lock);
        blocks.emplace_back(std::move(owned));
        return static_cast<unsigned __int8*>(ptr);
    }
    g_zoneAllocs.push_back(ptr);
    g_zoneBytes += allocSize;
    return static_cast<unsigned __int8*>(ptr);
}

int __cdecl PMem_GetOverAllocatedSize() { return 0; }

unsigned int* __cdecl Z_Malloc(int size, const char*, int) {
    void* p = std::calloc(1, size > 0 ? static_cast<size_t>(size) : 16);
    if (p) {
        g_zoneAllocs.push_back(p);
        g_zoneBytes += (size > 0 ? static_cast<size_t>(size) : 16);
    }
    return static_cast<unsigned int*>(p);
}

void __cdecl Z_Free(char*, int) {}
void* __cdecl Com_LiveAllocate(unsigned int size) { return std::malloc(size); }
unsigned __int8* __cdecl Com_LiveRealloc(unsigned __int8* ptr, unsigned int size) {
    return static_cast<unsigned __int8*>(std::realloc(ptr, size));
}
unsigned __int8* __cdecl Com_LiveCalloc(unsigned int num, unsigned int size) {
    return static_cast<unsigned __int8*>(std::calloc(num, size));
}
void __cdecl Com_LiveDeallocate(void* ptr) { std::free(ptr); }

// SL_GetString / SL_AddUser vienen de clientscript/cscr_stringlist.cpp.
// XAnimTreeSize() ahora viene directamente de engine/xanim/xanim.cpp!

void __cdecl Load_VertexBuffer(IDirect3DVertexBuffer9** vb, unsigned __int8*, int) {
    if (vb) *vb = nullptr;
}
void __cdecl Load_Texture(GfxTexture* loadDefTex, GfxImage* image) {
    if (!loadDefTex || !loadDefTex->loadDef || !image || !image->name || !image->name[0]) return;
    const GfxImageLoadDef* ld = loadDefTex->loadDef;
    if (ld->resourceSize > 0 && ld->resourceSize <= 16 * 1024 * 1024 &&
        (ld->format == 23 || ld->format == 34 || image->mapType == 5 ||
         std::strstr(image->name, "lightmap") != nullptr ||
         std::strstr(image->name, "reflection_probe") != nullptr)) {
        SavedEmbeddedTexture blob{};
        blob.format       = ld->format;
        blob.resourceSize = ld->resourceSize;
        blob.width        = image->width;
        blob.height       = image->height;
        blob.mapType      = image->mapType;
        blob.levelCount   = ld->levelCount;
        blob.flags        = ld->flags;
        blob.data.assign(ld->data, ld->data + ld->resourceSize);
        g_savedEmbeddedTextures[image->name] = std::move(blob);
    }
}
void __cdecl Load_CreateMaterialVertexShader(GfxVertexShaderLoadDef*, MaterialVertexShader*) {}
void __cdecl Load_CreateMaterialPixelShader(GfxPixelShaderLoadDef*, MaterialPixelShader*) {}
void __cdecl Load_BuildVertexDecl(MaterialVertexDeclaration** mtlVertDecl) {
    if (mtlVertDecl && *mtlVertDecl) {
        std::memset((*mtlVertDecl)->routing.decl, 0, sizeof((*mtlVertDecl)->routing.decl));
    }
}
void __cdecl Load_PicmipWater(water_t**) {}
void __cdecl DB_MarkAssetTypeUsageDirty() {}
void __cdecl DB_LoadDelayedImages() {}
void* __cdecl DB_ModLinkDeferredAlias(void* ptr) { return ptr; }

void __cdecl Load_FxEffectDefFromName(const char** name) {
    if (name && *name) {
        *reinterpret_cast<XAssetHeader*>(name) = FindRegisteredAsset(ASSET_TYPE_FX, *name);
    }
}

#define DEFINE_ASSET_HOOKS(FnName, AssetEnum, MarkType)                                 \
    void __cdecl Load_##FnName##Asset(XAssetHeader* h) {                                \
        if (h) *h = RegisterDeserializedAsset(AssetEnum, *h);                           \
    }                                                                                   \
    void __cdecl Mark_##FnName##Asset(MarkType*) {}

DEFINE_ASSET_HOOKS(PhysPreset,            ASSET_TYPE_PHYSPRESET,       PhysPreset)
DEFINE_ASSET_HOOKS(PhysConstraints,       ASSET_TYPE_PHYSCONSTRAINTS,  PhysConstraints)
DEFINE_ASSET_HOOKS(DestructibleDef,       ASSET_TYPE_DESTRUCTIBLEDEF,  DestructibleDef)
DEFINE_ASSET_HOOKS(XAnimParts,            ASSET_TYPE_XANIMPARTS,       XAnimParts)
DEFINE_ASSET_HOOKS(XModel,                ASSET_TYPE_XMODEL,           XModel)
DEFINE_ASSET_HOOKS(MaterialTechniqueSet,  ASSET_TYPE_TECHNIQUE_SET,    MaterialTechniqueSet)
DEFINE_ASSET_HOOKS(GfxImage,              ASSET_TYPE_IMAGE,            GfxImage)
DEFINE_ASSET_HOOKS(SndBank,               ASSET_TYPE_SOUND,            SndBank)
DEFINE_ASSET_HOOKS(SndPatch,              ASSET_TYPE_SOUND_PATCH,      SndPatch)
DEFINE_ASSET_HOOKS(ClipMap,               ASSET_TYPE_CLIPMAP,          clipMap_t)
DEFINE_ASSET_HOOKS(ComWorld,              ASSET_TYPE_COMWORLD,         ComWorld)
DEFINE_ASSET_HOOKS(GameWorldSp,           ASSET_TYPE_GAMEWORLD_SP,     GameWorldSp)
DEFINE_ASSET_HOOKS(GameWorldMp,           ASSET_TYPE_GAMEWORLD_MP,     GameWorldMp)
DEFINE_ASSET_HOOKS(MapEnts,               ASSET_TYPE_MAP_ENTS,         MapEnts)
DEFINE_ASSET_HOOKS(GfxWorld,              ASSET_TYPE_GFXWORLD,         GfxWorld)
DEFINE_ASSET_HOOKS(LightDef,              ASSET_TYPE_LIGHT_DEF,        GfxLightDef)
DEFINE_ASSET_HOOKS(Font,                  ASSET_TYPE_FONT,             Font_s)
DEFINE_ASSET_HOOKS(MenuList,              ASSET_TYPE_MENULIST,         MenuList)
DEFINE_ASSET_HOOKS(Menu,                  ASSET_TYPE_MENU,             menuDef_t)
DEFINE_ASSET_HOOKS(LocalizeEntry,         ASSET_TYPE_LOCALIZE_ENTRY,   LocalizeEntry)
DEFINE_ASSET_HOOKS(WeaponVariantDef,      ASSET_TYPE_WEAPON,           WeaponVariantDef)
DEFINE_ASSET_HOOKS(FxEffectDef,           ASSET_TYPE_FX,               FxEffectDef)
DEFINE_ASSET_HOOKS(FxImpactTable,         ASSET_TYPE_IMPACT_FX,        FxImpactTable)
DEFINE_ASSET_HOOKS(RawFile,               ASSET_TYPE_RAWFILE,          RawFile)
DEFINE_ASSET_HOOKS(StringTable,           ASSET_TYPE_STRINGTABLE,      StringTable)
DEFINE_ASSET_HOOKS(PackIndex,             ASSET_TYPE_PACK_INDEX,       PackIndex)
DEFINE_ASSET_HOOKS(XGlobals,              ASSET_TYPE_XGLOBALS,         XGlobals)
DEFINE_ASSET_HOOKS(DDL,                   ASSET_TYPE_DDL,              ddlRoot_t)
DEFINE_ASSET_HOOKS(Glasses,               ASSET_TYPE_GLASSES,          Glasses)
DEFINE_ASSET_HOOKS(EmblemSet,             ASSET_TYPE_EMBLEMSET,        EmblemSet)

void __cdecl Load_MaterialAsset(Material** mat) {
    if (mat) {
        XAssetHeader h(*mat);
        h = RegisterDeserializedAsset(ASSET_TYPE_MATERIAL, h);
        *mat = h.material;
    }
}
void __cdecl Mark_MaterialAsset(Material*) {}

void __cdecl Load_SndDriverGlobalsAsset(SndDriverGlobals** globals) {
    if (globals) {
        XAssetHeader h(*globals);
        h = RegisterDeserializedAsset(ASSET_TYPE_SNDDRIVER_GLOBALS, h);
        *globals = h.sndDriverGlobals;
    }
}
void __cdecl Mark_SndDriverGlobalsAsset(SndDriverGlobals*) {}

namespace bo1 {

LoadedWorldMesh LoadMapWorldMesh(const std::string& ffPath,
                                 const std::string& zoneName,
                                 const std::string& mapSlug,
                                 const std::string& bo1DataRoot) {
    LoadedWorldMesh out{};
    out.zoneName = zoneName;
    engine::ResetLocalServerBeforeReload();
    ResetZoneState();
    g_activeDataRoot = bo1DataRoot;
    g_activeMapSlug  = mapSlug;
    audit.begin(bo1DataRoot, zoneName);
    g_loadedZoneNames = "code_post_gfx patch common_zombie common_zombie_patch " + zoneName + " " + zoneName + "_patch";

    const int t0 = Sys_Milliseconds();

    // 1. Indexar archivos .iwd del juego base y del mapa (prioridad al mapa)
    IwdTextureStore texStore;
    std::vector<std::string> iwdDirs = {
        bo1DataRoot + "/game/main",
        bo1DataRoot + "/maps/" + mapSlug + "/main"
    };
    texStore.ScanDirectories(iwdDirs);

    // 2. Cargar zonas compartidas (common_zombie.ff + common_zombie_patch.ff) ANTES del mapa
    //    Esto resuelve todos los stubs ',' (maquinas de perks, caja misteriosa, armas, materiales compartidos!)
    std::string dummyErr;
    const std::string mapZoneDir  = bo1DataRoot + "/maps/" + mapSlug + "/zone/Common/";
    const std::string gameZoneDir = bo1DataRoot + "/game/zone/Common/";

    // SP code zones contain codescripts/struct, codescripts/delete and the callback table.
    const auto loadExtraZone = [&](const std::string& name) {
        const auto leaf = name + ".ff";
        const auto path = FileExists(mapZoneDir + leaf) ? mapZoneDir + leaf : gameZoneDir + leaf;
        if (!FileExists(path)) { DB_LOGW("Missing optional zone %s", leaf.c_str()); return true; }
        if (LoadSingleZoneFile(path, name, out.error)) return true;
        if (out.error.empty()) out.error = "No se pudo cargar " + leaf;
        ResetZoneState();
        return false;
    };
    // Load MP base code zones FIRST for shared playeranimtypes.txt / playeranim.script,
    // then SP code zones (code_post_gfx + patch) override SP scripts & callbacks,
    // then common_zombie + map zones override level assets.
    if (!loadExtraZone("code_post_gfx_mp") || !loadExtraZone("patch_mp")) return out;
    if (!loadExtraZone("code_post_gfx") || !loadExtraZone("patch")) return out;

    const std::string commonZombiePath =
        FileExists(mapZoneDir + "common_zombie.ff") ? (mapZoneDir + "common_zombie.ff")
                                                    : (gameZoneDir + "common_zombie.ff");
    if (FileExists(commonZombiePath)) {
        if (!LoadSingleZoneFile(commonZombiePath, "common_zombie", dummyErr)) {
            DB_LOGW("Aviso cargando common_zombie.ff: %s", dummyErr.c_str());
        }
    }

    const std::string commonPatchPath =
        FileExists(mapZoneDir + "common_zombie_patch.ff") ? (mapZoneDir + "common_zombie_patch.ff")
                                                          : (gameZoneDir + "common_zombie_patch.ff");
    if (FileExists(commonPatchPath)) {
        LoadSingleZoneFile(commonPatchPath, "common_zombie_patch", dummyErr);
    }

    // 3. Cargar la zona principal del mapa
    std::string mapErr;
    const bool loaded = LoadSingleZoneFile(ffPath, zoneName, mapErr);
    if (!loaded) {
        out.error = mapErr.empty() ? ("No se pudo abrir " + ffPath) : mapErr;
        DB_LOGE("%s", out.error.c_str());
        ResetZoneState();
        return out;
    }

    if (!loadExtraZone(zoneName + "_patch")) return out;

    // 3b. Cargar zonas localizadas (en_common_zombie.ff + en_<mapa>.ff) para SndBanks de voces de personajes y locutor
    const auto loadLocalizedZone = [&](const std::string& name) {
        const std::string leaf = name + ".ff";
        const std::string mapEnPath  = bo1DataRoot + "/maps/" + mapSlug + "/zone/english/" + leaf;
        const std::string gameEnPath = bo1DataRoot + "/game/zone/english/" + leaf;
        const std::string path = FileExists(mapEnPath) ? mapEnPath : gameEnPath;
        if (FileExists(path)) {
            std::string locErr;
            if (!LoadSingleZoneFile(path, name, locErr)) {
                DB_LOGW("Aviso cargando zona localizada %s: %s", leaf.c_str(), locErr.c_str());
            }
        }
    };
    loadLocalizedZone("en_code_post_gfx_mp");
    loadLocalizedZone("en_code_post_gfx");
    loadLocalizedZone("en_patch_mp");
    loadLocalizedZone("en_patch");
    loadLocalizedZone("en_common_zombie");
    loadLocalizedZone("en_" + zoneName);

    if (g_hasClipMap && g_hasMapEnts) {
        cm.mapEnts = &g_loadedMapEntsCopy;
    }
    // Fase 4: Registrar todos los SndBanks reales deserializados e iniciar AAudio
    bo1::audio::InitAudioEngine();
    for (const auto& bank : g_sndBankPool) {
        bo1::audio::RegisterSoundBank(&bank);
    }
    bo1::audio::LogSoundBankStats();
    CheckMapScripts(zoneName);
    if (g_hasGfxWorld && g_hasClipMap) {
        engine::StartLocalServerAndSpawnMap(zoneName);
    }
    if (g_hasGfxWorld) {
        out.xmodelCount   = g_assets[ASSET_TYPE_XMODEL].count;
        out.materialCount = g_assets[ASSET_TYPE_MATERIAL].count;
        out.imageCount    = g_assets[ASSET_TYPE_IMAGE].count;

        ExtractGfxWorldGeometry(&g_loadedGfxWorldCopy, g_hasMapEnts ? &g_loadedMapEntsCopy : nullptr, texStore, out);
        if (g_hasMapEnts) {
            ParseGameplayEntitiesFromMapEnts(&g_loadedMapEntsCopy, out);
        }
        if (g_hasClipMap) {
            ExtractClipMapGeometry(&g_loadedClipMapCopy, g_hasMapEnts ? &g_loadedMapEntsCopy : nullptr, out.collision);
        }

        if (!g_hasMapEnts || !ParseSpawnFromMapEnts(&g_loadedMapEntsCopy, out.spawnPos, out.spawnYawRad)) {
            out.spawnPos[0] = 0.5f * (out.boundsMin[0] + out.boundsMax[0]);
            out.spawnPos[1] = 0.5f * (out.boundsMin[1] + out.boundsMax[1]);
            out.spawnPos[2] = 0.5f * (out.boundsMin[2] + out.boundsMax[2]);
            out.spawnYawRad = 0.0f;
        }
        out.elapsedMs = Sys_Milliseconds() - t0;
        out.ok = !out.vertices.empty() && !out.indices.empty();
        audit.record(out.ok ? "complete" : "failed", std::to_string(out.decodedTextures).c_str(),
                     std::to_string(out.missingTextures).c_str());
        DB_LOGI("[MULTI-ZONE OK] %s en %d ms | verts=%zu | tris=%zu | smodels=%d | entModels=%d | stubsResueltos=%d | tex=%d (falt=%d) | ::cm.brushes=%u",
                out.worldName.c_str(), out.elapsedMs,
                out.vertices.size(), out.indices.size() / 3,
                out.staticModelInstances, out.entityModelInstances,
                g_resolvedStubCount, out.decodedTextures, out.missingTextures,
                static_cast<unsigned>(cm.numBrushes));
        // Entregar el indice .iwd al motor de audio para streams .wav (musica + voces)
        bo1::audio::SetAudioIwdStore(std::move(texStore));

        // CRITICO FASE 1: Mantener residentes los bloques del FastFile en memoria para que ::cm (cm_trace.cpp),
        // XModel, XAnimParts y WeaponVariantDef reales sigan apuntando a memoria valida!
        return out;
    } else {
        out.error = "El FastFile no contiene GfxWorld";
    }

    ResetZoneState();
    return out;
}

uint32_t ResolveMaterialTextureIndex(const void* materialPtr) {
    const Material* mat = static_cast<const Material*>(materialPtr);
    if (!mat) return 0;
    auto it = g_materialToTexIdx.find(mat);
    if (it != g_materialToTexIdx.end()) return it->second;
    if (mat->info.name && mat->info.name[0]) {
        const char* n = (mat->info.name[0] == ',') ? (mat->info.name + 1) : mat->info.name;
        auto nit = g_materialNameToTexIdx.find(n);
        if (nit != g_materialNameToTexIdx.end()) return nit->second;
    }
    return 0;
}

const void* ResolveRealXModel(const void* xmodelPtr) {
    const XModel* m = static_cast<const XModel*>(xmodelPtr);
    if (!m) return nullptr;
    if (m->name && m->name[0] == ',') {
        XAssetHeader h = FindRegisteredAsset(ASSET_TYPE_XMODEL, m->name + 1);
        if (h.model) return h.model;
    }
    return m;
}

bool ShouldSkipMaterialName(const char* matName) {
    return ShouldSkipMaterial(matName);
}

const std::vector<BrushModelGeom>& GetBrushModelGeometry() {
    return g_brushModels;
}

std::string ResolveMaterialDiffuseImageName(const char* matName) {
    if (!matName || !matName[0]) return {};
    const char* clean = (matName[0] == ',') ? (matName + 1) : matName;
    XAssetHeader h = FindRegisteredAsset(ASSET_TYPE_MATERIAL, clean);
    if (!h.material) return {};
    const GfxImage* img = PickDiffuseImage(h.material);
    if (img && img->name && img->name[0]) {
        const char* iname = (img->name[0] == '*' || img->name[0] == ',') ? (img->name + 1) : img->name;
        return std::string(iname);
    }
    return {};
}

void UnpackBo1NormalAndUv(uint32_t packedNormal, uint32_t packedTexCoord, float outNormal[3], float outUv[2]) {
    PackedUnitVec pv{};
    pv.packed = packedNormal;
    UnpackBo1UnitVec(pv, outNormal);
    UnpackBo1TexCoords(packedTexCoord, outUv);
}

void UnpackBo1Tangent(uint32_t packedTangent, float binormalSign, float outTangent[4]) {
    PackedUnitVec pv{};
    pv.packed = packedTangent;
    UnpackBo1UnitVec(pv, outTangent);
    const float len = std::sqrt(outTangent[0]*outTangent[0] + outTangent[1]*outTangent[1] + outTangent[2]*outTangent[2]);
    if (len > 1e-4f) {
        outTangent[0] /= len; outTangent[1] /= len; outTangent[2] /= len;
    } else {
        outTangent[0] = 1.0f; outTangent[1] = 0.0f; outTangent[2] = 0.0f;
    }
    outTangent[3] = (binormalSign < 0.0f) ? -1.0f : 1.0f;
}

uint8_t FindNearestReflectionProbe(const float pos[3]) {
    if (!pos || g_probeOrigins.size() <= 1u) return 0u;
    uint8_t bestIdx = 1u;
    float bestDistSq = 1e30f;
    for (size_t i = 1u; i < g_probeOrigins.size() && i < 255u; ++i) {
        const float dx = pos[0] - g_probeOrigins[i][0];
        const float dy = pos[1] - g_probeOrigins[i][1];
        const float dz = pos[2] - g_probeOrigins[i][2];
        const float d2 = dx*dx + dy*dy + dz*dz;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            bestIdx = static_cast<uint8_t>(i);
        }
    }
    return bestIdx;
}

// Authentic BO1 LightGrid sampler (ported from engine/gfx_d3d/rb_light.cpp: R_GetLightGridSampleEntryQuad + R_DecodeLightGridColors)
void SampleWorldLightGrid(const float pos[3], float outLinearRgb[3]) {
    outLinearRgb[0] = 0.16f;
    outLinearRgb[1] = 0.16f;
    outLinearRgb[2] = 0.18f;
    if (!g_loadedGfxWorld || !pos) return;
    const GfxLightGrid& lg = g_loadedGfxWorld->lightGrid;
    if (!lg.rowDataStart || !lg.rawRowData || !lg.entries || !lg.colors || lg.entryCount == 0 || lg.colorCount == 0) {
        return;
    }

    const int gx = (static_cast<int>(std::floor(pos[0])) + 0x20000) >> 5;
    const int gy = (static_cast<int>(std::floor(pos[1])) + 0x20000) >> 5;
    const int gz = (static_cast<int>(std::floor(pos[2])) + 0x20000) >> 6;
    if (gx < 0 || gy < 0 || gz < 0) return;
    auto lookup = [&](const unsigned gpos[3], uint16_t& colorIdx) {
        const unsigned int rowAxis = (lg.rowAxis == 1) ? 1u : 0u;
        const unsigned int colAxis = 1u - rowAxis;
        if (gpos[rowAxis] < lg.mins[rowAxis] || gpos[rowAxis] > lg.maxs[rowAxis]) return false;
    
        const unsigned int rowIndex = gpos[rowAxis] - lg.mins[rowAxis];
        const uint16_t rowOff = lg.rowDataStart[rowIndex];
        if (rowOff == 0xFFFFu || static_cast<unsigned int>(rowOff) * 4u >= lg.rawRowDataSize) return false;
    
        const auto* row = reinterpret_cast<const GfxLightGridRow*>(&lg.rawRowData[static_cast<unsigned int>(rowOff) * 4u]);
        if (lg.rawRowDataSize - rowOff * 4u < sizeof(*row)) return false;
        if (row->firstEntry >= lg.entryCount) return false;
        if (gpos[colAxis] < row->colStart || gpos[colAxis] >= row->colStart + row->colCount) return false;
        if (gpos[2] < row->zStart || gpos[2] >= row->zStart + row->zCount) return false;
    
        unsigned int colIndex = gpos[colAxis] - row->colStart;
        const unsigned int z = gpos[2] - row->zStart;
        unsigned int firstBlockEntry = row->firstEntry;
        const uint8_t* rle = reinterpret_cast<const uint8_t*>(&row[1]);
        const uint8_t* rleEnd = lg.rawRowData + lg.rawRowDataSize;
        const unsigned int rleStepFull = (row->zCount > 0xFFu) ? 4u : 3u;
    
        while (rleEnd - rle >= 2 && colIndex >= rle[0]) {
            if (!rle[0] || (rle[1] && rleEnd - rle < rleStepFull)) return false;
            colIndex -= rle[0];
            firstBlockEntry += static_cast<unsigned int>(rle[1]) * static_cast<unsigned int>(rle[0]);
            rle += (rle[1] != 0) ? rleStepFull : 2u;
        }
        if (rleEnd - rle < rleStepFull || rle[1] == 0) return false;
    
        unsigned int baseZ = rle[2];
        if (row->zCount > 0xFFu) baseZ += static_cast<unsigned int>(rle[3]) << 8;
        if (z < baseZ || (z - baseZ) >= rle[1]) return false;
    
        const unsigned int entryIdx = firstBlockEntry + colIndex * static_cast<unsigned int>(rle[1]) + (z - baseZ);
        if (entryIdx >= lg.entryCount) return false;
    
        colorIdx = lg.entries[entryIdx].colorsIndex;
        if (colorIdx >= lg.colorCount) return false;
    
        return true;
    };

    // R_GetLightGridSampleEntryQuad: 32 x 32 x 64 cells. At a sparse edge,
    // normalize over available corners instead of fading to black.
    const float fx = pos[0] / 32.0f - (gx - 4096);
    const float fy = pos[1] / 32.0f - (gy - 4096);
    const float fz = pos[2] / 64.0f - (gz - 2048);
    float total = 0.0f, rgb[3]{};
    for (unsigned corner = 0; corner < 8; ++corner) {
        const unsigned x = corner & 1, y = (corner >> 1) & 1, z = corner >> 2;
        const unsigned gpos[3] = {gx + x, gy + y, gz + z};
        const float weight = (x ? fx : 1-fx) * (y ? fy : 1-fy) * (z ? fz : 1-fz);
        uint16_t colorIdx;
        if (weight <= 0 || !lookup(gpos, colorIdx)) continue;
        // Decode GfxCompressedLightGridColors (rb_light.cpp:395-425): average directional probes into linear RGB
        const GfxCompressedLightGridColors& cc = lg.colors[colorIdx];
        float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f;
        for (int i = 0; i < 56; ++i) {
            const uint32_t x = cc.rgb[i][0];
            const uint32_t packed = (static_cast<uint32_t>(cc.rgb[i][2]) << 16) |
                                    (static_cast<uint32_t>(cc.rgb[i][1]) << 8) | x;
            const float yNorm = static_cast<float>((packed >> 12) & 0xFFFu) * (1.0f / 4095.0f);
            const float Ya = (yNorm * yNorm) * 31.875f;
            const float ua = static_cast<float>((packed >> 6) & 0x3Fu) * (1.0f / 63.0f);
            const float wa = static_cast<float>(x & 0x3Fu) * (1.0f / 63.0f);
            const float r = (ua * Ya) * 4.0f;
            const float b = (wa * Ya) * 4.0f;
            const float g = std::max(0.0f, (Ya - r * 0.25f - b * 0.25f) * 2.0f);
            sumR += r;
            sumG += g;
            sumB += b;
        }
        rgb[0] += weight * sumR;
        rgb[1] += weight * sumG;
        rgb[2] += weight * sumB;
        total += weight;
    }
    if (total > 0.0f) {
        for (int c = 0; c < 3; ++c)
            outLinearRgb[c] = std::max(0.002f, std::min(4.0f, rgb[c] / (56.0f * total)));
    }
}

float MaterialEffectScale(const void* materialPtr) {
    const auto* mat = ResolveRealMaterial(static_cast<const Material*>(materialPtr));
    if (g_waterMaterials.count(mat)) return 4.0f;
    if (g_scrollMaterials.count(mat)) return 3.0f;
    return g_materialHasEmissiveMap.count(mat) ? 2.0f : 1.0f;
}

void GatherNearestPrimaryLights(const float camPos[3], GpuLightBlock& inoutLights) {
    if (!camPos || !comWorld.isInUse || !comWorld.primaryLights || comWorld.primaryLightCount == 0) return;
    if (inoutLights.lightCount >= kMaxGpuLights) return;

    struct Cand { uint32_t idx; float score; };
    std::vector<Cand> cands;
    cands.reserve(64);
    for (uint32_t i = 0; i < comWorld.primaryLightCount; ++i) {
        const ComPrimaryLight& pl = comWorld.primaryLights[i];
        if (pl.type != 2 && pl.type != 3) continue; // Only SPOT (2) and OMNI (3)
        if (pl.radius <= 8.0f) continue;
        const float colMax = std::max({ pl.color[0], pl.color[1], pl.color[2] });
        if (colMax < 0.02f) continue;
        const float dx = pl.origin[0] - camPos[0];
        const float dy = pl.origin[1] - camPos[1];
        const float dz = pl.origin[2] - camPos[2];
        const float dist = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (dist > pl.radius + 900.0f) continue;
        // Prioritize lights whose influence sphere is closest to camera
        const float score = dist - pl.radius * 0.55f;
        cands.push_back({ i, score });
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score < b.score; });

    for (const auto& c : cands) {
        if (inoutLights.lightCount >= kMaxGpuLights) break;
        const ComPrimaryLight& pl = comWorld.primaryLights[c.idx];
        GpuLight& gl = inoutLights.lights[inoutLights.lightCount++];
        gl.posRadius[0] = pl.origin[0];
        gl.posRadius[1] = pl.origin[1];
        gl.posRadius[2] = pl.origin[2];
        gl.posRadius[3] = pl.radius;
        gl.colorInt[0]  = std::max(0.0f, pl.color[0]);
        gl.colorInt[1]  = std::max(0.0f, pl.color[1]);
        gl.colorInt[2]  = std::max(0.0f, pl.color[2]);
        gl.colorInt[3]  = 1.15f;
        if (pl.type == 2) {
            // SPOT light: BO1 ComPrimaryLight::dir points FROM light toward target (negated in some tools, check dot)
            gl.dirCosOuter[0] = -pl.dir[0];
            gl.dirCosOuter[1] = -pl.dir[1];
            gl.dirCosOuter[2] = -pl.dir[2];
            gl.dirCosOuter[3] = pl.cosHalfFovOuter;
            gl.spotParams[0]  = std::max(pl.cosHalfFovOuter + 0.02f, pl.cosHalfFovInner);
            gl.spotParams[1]  = std::max(1.0f, static_cast<float>(pl.exponent));
        } else {
            gl.dirCosOuter[0] = 0.0f; gl.dirCosOuter[1] = 0.0f; gl.dirCosOuter[2] = -1.0f;
            gl.dirCosOuter[3] = -2.0f; // OMNI marker
            gl.spotParams[0]  = -2.0f;
            gl.spotParams[1]  = 1.0f;
        }
    }
}

bool IsMaterialEmissive(const void* materialPtr) {
    const auto* mat = ResolveRealMaterial(static_cast<const Material*>(materialPtr));
    if (!mat) return false;
    // Authentic BO1 CAMERA_REGION_EMISSIVE (r_material_load_obj.cpp:6049)
    if (mat->cameraRegion == 2) {
        return true;
    }
    if (mat->techniqueSet && mat->techniqueSet->name) {
        const char* ts = mat->techniqueSet->name;
        if (std::strstr(ts, "lmap") == nullptr && std::strstr(ts, "lit_") == nullptr) {
            if (std::strstr(ts, "unlit") || std::strstr(ts, "sky") ||
                std::strstr(ts, "additive") || std::strstr(ts, "flare")) {
                return true;
            }
        }
    }
    if (mat->info.name) {
        const char* mn = mat->info.name;
        // Powered sign and vent use a color map without a separate emissive mask.
        if (std::strstr(mn, "vending_revsign_on") || std::strstr(mn, "vending_vent_power_on"))
            return true;
        if (std::strstr(mn, "bulb") || std::strstr(mn, "neon") ||
            std::strstr(mn, "lamp_on") || std::strstr(mn, "light_on") ||
            std::strstr(mn, "candle") || std::strstr(mn, "zombie_eye")) {
            return true;
        }
    }
    return false;
}

// Authentic BO1 GfxStateBits classification (r_material_load_obj.cpp:668-892, r_state.cpp:1120-1528)
MaterialRenderMode ClassifyMaterialRenderMode(const void* materialPtr, uint8_t* outSortKey, uint32_t* cullBits) {
    if (cullBits) *cullBits = 0;
    if (outSortKey) *outSortKey = 0;
    const auto* mat = ResolveRealMaterial(static_cast<const Material*>(materialPtr));
    if (!mat) return MaterialRenderMode::Opaque;
    if (outSortKey) *outSortKey = mat->info.sortKey;

    if (!mat->stateBitsTable || mat->stateBitsCount == 0) {
        return MaterialRenderMode::Opaque;
    }

    // Pick authentic technique slot: TECHNIQUE_EMISSIVE (5) for cameraRegion==2, else TECHNIQUE_LIT (10), fallback UNLIT (4)
    const int preferredTechs[4] = {
        (mat->cameraRegion == 2) ? 5 : 10,
        (mat->cameraRegion == 2) ? 4 : 5,
        4,
        0
    };
    uint8_t sbIdx = 0xFFu;
    for (int t : preferredTechs) {
        const uint8_t idx = mat->stateBitsEntry[t];
        if (idx != 0xFFu && idx < mat->stateBitsCount) {
            sbIdx = idx;
            break;
        }
    }
    if (sbIdx == 0xFFu) return MaterialRenderMode::Opaque;

    const GfxStateBits& sb = mat->stateBitsTable[sbIdx];
    const uint32_t lb0 = sb.loadBits[0];
    if (cullBits) *cullBits = lb0 & 0xC000u;
    const uint32_t lb1 = sb.loadBits[1];

    const uint32_t srcBlend    = (lb0 >> 0) & 0xFu;
    const uint32_t dstBlend    = (lb0 >> 4) & 0xFu;
    const uint32_t blendOp     = (lb0 >> 8) & 0x7u;
    const bool     atestOff    = (lb0 & 0x0800u) != 0;
    const bool     isDecal     = ((mat->stateFlags & 0x04u) != 0) || ((lb1 & 0x30u) != 0);

    if (blendOp == 0u) {
        return atestOff ? MaterialRenderMode::Opaque : MaterialRenderMode::AlphaTest;
    }

    // Blend enabled: classify Additive, Multiply, DecalAlpha, or AlphaBlend (glass/translucent)
    if (blendOp == 1u && dstBlend == 2u /* One */) {
        return MaterialRenderMode::Additive;
    }
    if (blendOp == 1u && ((srcBlend == 9u && dstBlend == 1u) || (srcBlend == 1u && dstBlend == 3u))) {
        return MaterialRenderMode::Multiply;
    }
    if (isDecal) {
        return MaterialRenderMode::DecalAlpha;
    }
    return MaterialRenderMode::AlphaBlend;
}

} // namespace bo1
