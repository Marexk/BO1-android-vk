# Pull the unchanged allocator and hunk file index from the PC memory unit.
set(mem_source "${BO1_ENGINE_DIR}/engine/universal/com_memory.cpp")
set(fs_source "${BO1_ENGINE_DIR}/engine/universal/com_files.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mem_source}" "${fs_source}")
file(READ "${mem_source}" original_mem)
file(READ "${fs_source}" original_fs)
function(append_engine_section source first last)
    string(FIND "${${source}}" "${first}" start)
    string(FIND "${${source}}" "${last}" stop)
    if(start LESS 0 OR stop LESS_EQUAL start)
        message(FATAL_ERROR "Recheck engine section: ${first}")
    endif()
    math(EXPR length "${stop} - ${start}")
    string(SUBSTRING "${${source}}" ${start} ${length} section)
    set(memory_code "${memory_code}\n${section}" PARENT_SCOPE)
endfunction()
set(memory_code "#include <universal/com_memory.h>
#include <universal/mem_userhunk.h>
#include <universal/com_files.h>
#include <universal/assertive.h>
#include <universal/q_shared.h>
#include <qcommon/threads.h>
#include <qcommon/common.h>
#include <xanim/xmodel.h>
#include <cctype>
#include <cstring>
")
append_engine_section(original_mem "hunkUsed_t hunk_low;" "struct AssetList //")
append_engine_section(original_mem "char Hunk_CheckTempMemoryClear()" "int __cdecl DB_GetAllXAssetOfType(")
append_engine_section(original_mem "int __cdecl Hunk_SetMark()" "void __cdecl Com_TempMeminfo_f()")
append_engine_section(original_fs "int __cdecl FS_HashFileName(" "int __cdecl FS_HandleForFile(")
# Memory profiling is not enabled. Strip only standalone tracker calls.
string(REGEX REPLACE "\n[ \t]+track_[A-Za-z0-9_]+[(][^;]*[)];" "" memory_code "${memory_code}")
string(APPEND memory_code "\nvoid AndroidInitHunk() {
    if (s_hunkData) return;
    s_hunkTotal = 0x4000000; // 64 MB virtual demand-paged via mmap
    s_origHunkData = s_hunkData = static_cast<unsigned char*>(Z_VirtualReserve(s_hunkTotal));
    Hunk_Clear();
    if (!g_DebugHunkUser) {
        g_DebugHunkUser = Hunk_UserCreate(0x400000, HU_SCHEME_DEFAULT, 0, nullptr, \"g_DebugHunkUser\", 0);
    }
}
")
file(CONFIGURE OUTPUT "${entry_dir}/android_hunk.cpp" CONTENT "@memory_code@" @ONLY)
target_sources(bo1_universal PRIVATE "${entry_dir}/android_hunk.cpp")
