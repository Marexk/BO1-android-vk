# Use generated copies for compiler-specific casts and the Windows-only profiler.
set(entry_dir "${CMAKE_CURRENT_BINARY_DIR}/server_entry")
set(entry_sources)
foreach(unit IN ITEMS server_mp/sv_init_mp game_mp/g_main_mp game_mp/g_spawn_mp game_mp/g_scr_main_mp game_sp/g_scr_sp_entity)
    set(original "${BO1_ENGINE_DIR}/engine/${unit}.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    file(READ "${original}" content)
    if(unit STREQUAL "game_mp/g_main_mp")
        string(FIND "${content}" "// mod (L43): bo1_mod_svprof 1 - the capacity benchmark" profile_start)
        if(profile_start LESS 0)
            message(FATAL_ERROR "Recheck Windows profiler boundary in g_main_mp.cpp")
        endif()
        string(SUBSTRING "${content}" 0 ${profile_start} content)
        string(REPLACE "#include <dbghelp.h>" "" content "${content}")
        string(APPEND content "\nint g_modAiLod = 0;\nint g_modTeamMove = 0;\n")
        # Zombies maps have 112-372 placed one-shot effects plus up to 14 looped
        # effects. Keep actor and network limits unchanged while allowing script
        # handles for server-only FX entities on every Zombies map.
        string(PREPEND content "namespace bo1::engine { bool UseServerOnlyMapFx(); }\n")
        string(REPLACE "g_scrEntNumLimit = g_maxActors > MAX_ACTORS_RETAIL ?"
            "g_scrEntNumLimit = (bo1::engine::UseServerOnlyMapFx() || g_maxActors > MAX_ACTORS_RETAIL) ?"
            content "${content}")
        if(NOT content MATCHES "g_scrEntNumLimit = [(]bo1::engine::UseServerOnlyMapFx")
            message(FATAL_ERROR "Recheck script entity limit in g_main_mp.cpp")
        endif()
    elseif(unit STREQUAL "game_sp/g_scr_sp_entity")
        string(PREPEND content "namespace bo1::engine { bool UseServerOnlyMapFx(); }\n")
        string(REPLACE "gentity_s *ent = G_Spawn();\n    ent->s.eType = ET_FX;"
            "gentity_s *ent = bo1::engine::UseServerOnlyMapFx() ? G_SpawnHigh() : G_Spawn();\n    ent->s.eType = ET_FX;"
            content "${content}")
        if(NOT content MATCHES "UseServerOnlyMapFx[(][)] [?] G_SpawnHigh")
            message(FATAL_ERROR "Recheck SP SpawnFX allocation in g_scr_sp_entity.cpp")
        endif()
        string(REPLACE "gentity_s *ent = G_Spawn();\n    ent->s.eType = ET_LOOP_FX;"
            "gentity_s *ent = bo1::engine::UseServerOnlyMapFx() ? G_SpawnHigh() : G_Spawn();\n    ent->s.eType = ET_LOOP_FX;"
            content "${content}")
        string(FIND "${content}" "bo1::engine::UseServerOnlyMapFx() ? G_SpawnHigh() : G_Spawn();\n    ent->s.eType = ET_LOOP_FX" loop_fx_patch)
        if(loop_fx_patch LESS 0)
            message(FATAL_ERROR "Recheck SP PlayLoopedFX allocation in g_scr_sp_entity.cpp")
        endif()
    elseif(unit STREQUAL "server_mp/sv_init_mp")
        string(REPLACE "_InterlockedExchange(&sv_thread_owns_game" "AndroidExchange(&sv_thread_owns_game" content "${content}")
    endif()
    get_filename_component(subdir "${unit}" DIRECTORY)
    file(CONFIGURE OUTPUT "${entry_dir}/${unit}.cpp" CONTENT "@content@" @ONLY)
    list(APPEND entry_sources "${entry_dir}/${unit}.cpp")
    set_source_files_properties("${entry_dir}/${unit}.cpp" PROPERTIES INCLUDE_DIRECTORIES "${BO1_ENGINE_DIR}/engine/${subdir}")
endforeach()
add_library(bo1_server_entry STATIC EXCLUDE_FROM_ALL ${entry_sources})
target_compile_options(bo1_server_entry PRIVATE "SHELL:-include bo1_server_android.h")
