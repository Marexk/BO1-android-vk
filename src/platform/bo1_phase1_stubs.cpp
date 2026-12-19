// Minimal Phase 1 + GJK compatibility definitions that are NOT provided by Phase 2 server/game units.
// All previously-stubbed bgame/qcommon/FS/CM/DynEnt/Weapon/Anim/Server symbols have been removed
// so ld.lld extracts the 100% authentic Treyarch implementations from libbo1_local_game.a and libbo1_server_entry.a.

#include <universal/dvar.h>
#include <universal/profile.h>
#include <qcommon/cm_load.h>
#include <qcommon/cm_trace.h>
#include <qcommon/common.h>
#include <database/db_registry.h>
#include <bgame/bg_local.h>
#include <bgame/bg_public.h>
#include <bgame/bg_pmove.h>
#include <bgame/bg_weapons.h>
#include <cgame_mp/cg_predict_mp.h>
#include <physics/phys_gjk.h>
#include <physics/phys_colgeom.h>
#include <physics/phys_local.h>
#include <gfx_d3d/r_water_sim.h>
#include <tl/tl_system.h>

#include <cstring>
#include <cstdlib>

// =============================================================================
// Global dvars referenced by bgame/ and qcommon/cm_* (registered in InitPhase1Core)
// =============================================================================
const dvar_s* zombiemode                 = nullptr;
const dvar_s* zombietron                 = nullptr;
const dvar_s* phys_player_collision_mode = nullptr;
const dvar_s* phys_debugExpensivePushout = nullptr;
const dvar_s* render_player_collision    = nullptr;
const dvar_s* ui_gv_reloadSpeedModifier  = nullptr;
const dvar_s* com_developer              = nullptr;
const dvar_s* com_sv_running             = nullptr;
const dvar_s* com_maxclients             = nullptr;
const dvar_s* dedicated                  = nullptr;
const dvar_s* useFastFile                = nullptr;
const dvar_s* r_smp_worker_threads       = nullptr;
const dvar_s* doublesided_raycasts       = nullptr;
const dvar_s* enable_new_prone_check     = nullptr;

void Bo1_RegisterPhase1ExternalDvars() {
    zombiemode                 = _Dvar_RegisterBool("zombiemode", true, 0, "Zombies mode");
    zombietron                 = _Dvar_RegisterBool("zombietron", false, 0, "DOA mode");
    phys_player_collision_mode = _Dvar_RegisterInt("phys_player_collision_mode", 0, 0, 2, 0, "0=CM_BoxTrace");
    phys_debugExpensivePushout = _Dvar_RegisterBool("phys_debugExpensivePushout", false, 0, "");
    render_player_collision    = _Dvar_RegisterInt("render_player_collision", 0, 0, 2, 0, "");
    ui_gv_reloadSpeedModifier  = _Dvar_RegisterFloat("ui_gv_reloadSpeedModifier", 1.0f, 0.1f, 5.0f, 0, "");
    com_developer              = _Dvar_RegisterInt("developer", 0, 0, 2, 0, "");
    com_sv_running             = _Dvar_RegisterBool("sv_running", false, 0x40u, "Server is running");
    com_maxclients             = _Dvar_RegisterInt("com_maxclients", 4, 1, 18, 0, "");
    dedicated                  = _Dvar_RegisterInt("dedicated", 0, 0, 2, 0, "");
    useFastFile                = _Dvar_RegisterBool("useFastFile", true, 0, "");
    r_smp_worker_threads       = _Dvar_RegisterInt("r_smp_worker_threads", 0, 0, 4, 0, "");
    doublesided_raycasts       = _Dvar_RegisterBool("doublesided_raycasts", false, 0, "");
    enable_new_prone_check     = _Dvar_RegisterBool("enable_new_prone_check", false, 0, "");
}

// =============================================================================
// Constructor de pmove_t (de engine/cgame_mp/cg_predict_mp.cpp:1092)
// =============================================================================
pmove_t::pmove_t() {
    // NO hacer memset(this, 0, sizeof(pmove_t)) porque borraria la vtable de proximity_data!
    this->ps = nullptr;
    std::memset(&this->cmd, 0, sizeof(this->cmd));
    std::memset(&this->oldcmd, 0, sizeof(this->oldcmd));
    this->tracemask = 0;
    this->numtouch = 0;
    this->numGlassTouch = 0;
    std::memset(this->mins, 0, sizeof(this->mins));
    std::memset(this->maxs, 0, sizeof(this->maxs));
    this->xyspeed = 0.0f;
    this->currentPitch = 0.0f;
    this->averagePitch = 0.0f;
    this->nextPitch = 0;
    std::memset(this->pitchHistory, 0, sizeof(this->pitchHistory));
    this->proneChange = 0;
    this->viewChange = 0.0f;
    this->viewChangeTime = 0;
    this->handler = 0;
    this->m_gjkcc_input = nullptr;
    this->proximity_data.reset();
    this->spDisabledStances = 0;
}

pmove_t cg_pmove[1]{};
int g_mapRopeCount = 0;
int g_totalRopeCount = 0;

// =============================================================================
// Internal profiler globals (PC profiler disabled on Android)
// =============================================================================
bool g_bo1ProfOn = false;
unsigned long g_bo1ProfMainThread = 0;
void BO1_ProfRegister(BO1ProfZone*) {}
volatile int g_svProfOn = 0;
unsigned long g_svProfThread = 0;
int g_svProfDepth = 0;
unsigned long long g_svProfLast = 0;
int g_svProfStack[64]{};
unsigned long long g_svProfTicks[SVPROF_COUNT]{};
unsigned int g_svProfCalls[SVPROF_COUNT]{};
void __cdecl ProfLoad_Begin(const char*) {}
void __cdecl ProfLoad_End() {}

// =============================================================================
// Phase 3 client / renderer / optional mod boundaries
// =============================================================================
// Returns true only when the top-down Dead Ops / tactical map overlay is active (blocks PM_Weapon!).
bool __cdecl CG_IsShowingZombieMap() { return false; }
int  __cdecl CL_LocalClient_GetActiveCount() { return 1; }
void __cdecl Playlist_ParsePlaylists(const char*) {}
void __cdecl CM_NoPerks_Apply(const char*) {}
void __cdecl CM_LoadStaticModels() {}
void __cdecl BG_Wind_RegisterDvars() {}
const vehicle_info_t* __cdecl CG_GetVehicleInfo(int) { return nullptr; }
double __cdecl R_WaterSimulationGetHeight(const float*) { return -100000.0; }

// Real FastFile asset registration bridges
void __cdecl DB_LogMissingAsset(XAssetType, const char*) {}
FxEffectDef* __cdecl FX_Register(char* name) { return DB_FindXAssetHeader(ASSET_TYPE_FX, name, true, -1).fx; }
Material* __cdecl Material_RegisterHandle(char* name, int) { return DB_FindXAssetHeader(ASSET_TYPE_MATERIAL, name, true, -1).material; }
XModel* __cdecl R_RegisterModel(char* name) { return DB_FindXAssetHeader(ASSET_TYPE_XMODEL, name, true, -1).model; }
PhysPreset* __cdecl PhysPreset_Register(const char* name) { return DB_FindXAssetHeader(ASSET_TYPE_PHYSPRESET, const_cast<char*>(name), true, -1).physPreset; }
XAnimParts* __cdecl XAnimLoadFile(char* name, void* (__cdecl *)(int), bool) { return DB_FindXAssetHeader(ASSET_TYPE_XANIMPARTS, name, true, -1).parts; }

// Debug draw & TreyarchLib assert hooks (Phase 3 renderer debug)
void __cdecl CG_DebugBox(const float*, const float*, const float*, float, const float*, int, int) {}
void __cdecl CG_DebugLine(const float*, const float*, const float*, int, int) {}
void __cdecl render_line(const phys_vec3*, const phys_vec3*, const float*, int, int) {}
void __cdecl render_box(float*, float*, const float*, int) {}
void __cdecl clear_debug_brushes_and_patches() {}
char __cdecl _tlAssert(const char*, int, const char*, const char*) { return 1; }
void tlWarning(const char*, ...) {}

// =============================================================================
// Physics/GJK stubs (inactive while phys_player_collision_mode == 0 & phys_ai_collision_mode == 0)
// =============================================================================
create_gjk_geom_collision_visitor g_empty_collision_visitor{};
gjk_polygon_cylinder_t::poly_verts::poly_verts() { std::memset(this, 0, sizeof(*this)); }
gjk_polygon_cylinder_t::poly_verts gjk_polygon_cylinder_t::s_poly_verts{};

colgeom_visitor_t::colgeom_visitor_t() { std::memset(this, 0, sizeof(*this)); }
void colgeom_visitor_t::intersect_box(float*, float*, int) {}
void __cdecl StatMon_Warning(int, int, char*) {}

const phys_mat44* gjk_base_t::get_xform() { return nullptr; }
void gjk_base_t::comp_aabb_loc() {}
bool gjk_base_t::is_foot(const phys_vec3*) const { return false; }
bool gjk_base_t::is_walkable(const phys_vec3*, const phys_vec3*) { return true; }
const cbrush_t* gjk_base_t::get_brush() const { return nullptr; }

void gjk_polygon_cylinder_t::support(const phys_vec3&, phys_vec3*, phys_vec3*) const {}
void gjk_polygon_cylinder_t::get_simplex(const cached_simplex_info*, int, phys_vec3*, phys_vec3*) const {}
float gjk_polygon_cylinder_t::get_geom_radius() const { return 15.0f; }
bool gjk_polygon_cylinder_t::is_foot(const phys_vec3*) const { return false; }
void gjk_polygon_cylinder_t::calc_aabb(const phys_mat44*, phys_vec3* mn, phys_vec3* mx) const {
    if (mn) std::memset(mn, 0, sizeof(*mn));
    if (mx) std::memset(mx, 0, sizeof(*mx));
}
gjk_polygon_cylinder_t* __cdecl gjk_polygon_cylinder_t::create(float (*)[3], float (*)[3], float, int, gjk_collision_visitor*) { return nullptr; }
void gjk_polygon_cylinder_t::destroy(gjk_polygon_cylinder_t*) {}
void setup_gjk_polygon_cylinder(float*, float*, float, gjk_polygon_cylinder_t*) {}
void setup_gjk_capsule(float*, float*, float, gjk_double_sphere_t*) {}
void setup_gjk_cylinder(float*, float*, float, gjk_cylinder_t*) {}

void* gjk_query_output::allocate(int size, int, bool) { return std::calloc(1, size > 0 ? static_cast<size_t>(size) : 16); }
void gjk_query_output::get_local_query_aabb(float*, float*) {}
bool gjk_query_output::query_create_prolog(const void*) { return false; }
bool gjk_query_output::query_create_prolog_1(const float*, const float*, const void*) { return false; }
void gjk_query_output::query_create_epilog(gjk_base_t*) {}
void gjk_query_output::query_create_epilog_1(gjk_base_t*) {}
void gjk_query_output::cached_query_prolog(bool, colgeom_visitor_inlined_t<200>*, int, const phys_vec3*) {}
void gjk_query_output::cached_query_epilog() {}
void gjk_query_output::query_prolog(const gjk_query_input*) {}
void gjk_query_output::query_epilog() {}
void gjk_query_output::reset_cache() {}
void gjk_query_output::accum_query_reset(const phys_vec3*) {}
void gjk_query_cached(const gjk_query_input&, gjk_query_output*) {}

void* phys_transient_allocator::allocate(int size, int, int, const char*) {
    return std::calloc(1, size > 0 ? static_cast<size_t>(size) : 16);
}
char phys_gjk_info::phys_collide_do_gjk_collide(const phys_gjk_input*) { return 0; }
phys_heap_gjk_cache_system_avl_tree::phys_gjk_cache_info_internal* get_gjk_cache_info(
    phys_heap_gjk_cache_system_avl_tree*, const gjk_base_t*, const gjk_base_t*) { return nullptr; }
bool is_walkable(const cbrush_t*, const phys_vec3*, const phys_vec3*) { return true; }
bool is_walkable(const CollisionPartition*, const phys_vec3*, const phys_vec3*) { return true; }
bool is_walkable(const gjk_trace_output_t*) { return true; }
void fill_results(const gjk_trace_output_t&, bool, trace_t*) {}
void fill_results_no_hit(trace_t* t) { if (t) t->fraction = 1.0f; }
void fill_results_type_and_id(const gjk_trace_output_t*, trace_t*) {}
void project(const phys_vec3*, phys_static_array<geom_plane, 128>*, phys_vec3*) {}
char* __cdecl PMM_ALLOC(unsigned int size, unsigned int) { return static_cast<char*>(std::calloc(1, size > 0 ? size : 16)); }
void PMM_FREE(unsigned __int8* p, unsigned int, unsigned int) { std::free(p); }
void PMM_VALIDATE(char*, unsigned int, unsigned int) {}
generic_avl_map_node_t* __cdecl generic_avl_map_add(
    phys_inplace_avl_tree<unsigned int, generic_avl_map_node_t, generic_avl_map_node_t>*, void*, unsigned int) { return nullptr; }
void* __cdecl generic_avl_map_destroy(
    phys_inplace_avl_tree<unsigned int, generic_avl_map_node_t, generic_avl_map_node_t>*, unsigned int) { return nullptr; }
