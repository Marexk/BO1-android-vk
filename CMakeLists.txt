cmake_minimum_required(VERSION 3.22)
project(bo1_android_vk VERSION 0.1.0 LANGUAGES C CXX)

# ==============================================================================
# Opciones de configuracion
# ==============================================================================
set(BO1_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../bo1 decompiled engine" CACHE PATH
    "Ruta al arbol decompilado del motor Black Ops 1")
option(BO1_REQUIRE_32BIT
    "Exigir punteros de 32 bits (sizeof(void*) == 4) para compatibilidad directa con FastFiles .ff" ON)
option(BO1_ENABLE_VK_VALIDATION
    "Habilitar Vulkan validation layers en Debug si estan presentes en el dispositivo" ON)
option(BO1_BUILD_ENGINE_CORE
    "Compilar de forma progresiva los modulos recortados de bo1 decompiled engine" OFF)
set(BO1_TARGET_VULKAN_API "1.1" CACHE STRING "Version objetivo de Vulkan API (1.1)")

if(ANDROID AND CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options("-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=."
                        "-ffile-prefix-map=${BO1_ENGINE_DIR}=engine-src")
    add_link_options("-Wl,--strip-all")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ==============================================================================
# Verificacion estricta de entorno: Android + 32-bit + BO1 engine
# ==============================================================================
if(NOT EXISTS "${BO1_ENGINE_DIR}/engine/database/db_file_load.cpp")
    message(FATAL_ERROR
        "No se encontro BO1_ENGINE_DIR valido en: ${BO1_ENGINE_DIR}\n"
        "Asegurate de apuntar a la carpeta 'bo1 decompiled engine'.")
endif()

if(BO1_REQUIRE_32BIT AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "BO1_REQUIRE_32BIT=ON exige compilacion de 32 bits (armeabi-v7a), "
        "pero sizeof(void*) = ${CMAKE_SIZEOF_VOID_P}. "
        "Usa -DANDROID_ABI=armeabi-v7a o el preset android-armv7a-debug.")
endif()

if(ANDROID)
    message(STATUS "[BO1-VK] Android ABI      : ${ANDROID_ABI} (ptr=${CMAKE_SIZEOF_VOID_P} bytes)")
    message(STATUS "[BO1-VK] Android Platform : ${ANDROID_PLATFORM}")
    message(STATUS "[BO1-VK] Android NDK      : ${ANDROID_NDK}")
    message(STATUS "[BO1-VK] Vulkan target    : ${BO1_TARGET_VULKAN_API}")
    message(STATUS "[BO1-VK] BO1_ENGINE_DIR   : ${BO1_ENGINE_DIR}")
endif()

# ==============================================================================
# 1. Librerias originales reutilizadas directamente de bo1 decompiled engine
# ==============================================================================
set(BO1_ZLIB_DIR "${BO1_ENGINE_DIR}/engine/zlib")
add_library(bo1_zlib STATIC
    "${BO1_ZLIB_DIR}/adler32.c"
    "${BO1_ZLIB_DIR}/compress.c"
    "${BO1_ZLIB_DIR}/crc32.c"
    "${BO1_ZLIB_DIR}/deflate.c"
    "${BO1_ZLIB_DIR}/inffast.c"
    "${BO1_ZLIB_DIR}/inflate.c"
    "${BO1_ZLIB_DIR}/inftrees.c"
    "${BO1_ZLIB_DIR}/trees.c"
    "${BO1_ZLIB_DIR}/uncompr.c"
    "${BO1_ZLIB_DIR}/zutil.c"
)
target_include_directories(bo1_zlib PUBLIC "${BO1_ZLIB_DIR}")
target_compile_options(bo1_zlib PRIVATE -Wno-deprecated-non-prototype -Wno-implicit-function-declaration -Wno-shift-negative-value)

# ==============================================================================
# 1b. Capa real database/ de BO1 (deserializador binario FastFile 32-bit)
#     Reutiliza intactos los archivos originales de bo1 decompiled engine/engine/database/
#     y sustituye solo db_file_load.cpp por nuestro port POSIX + IWffr100/IWffu100.
# ==============================================================================
set(BO1_DB_DIR "${BO1_ENGINE_DIR}/engine/database")
add_library(bo1_database STATIC
    "${BO1_DB_DIR}/db_auth.cpp"
    "${BO1_DB_DIR}/db_memory.cpp"
    "${BO1_DB_DIR}/db_stream.cpp"
    "${BO1_DB_DIR}/db_stream_load.cpp"
    "${BO1_DB_DIR}/db_stringtable_load.cpp"
    "${BO1_DB_DIR}/db_assetnames.cpp"
    "${BO1_DB_DIR}/db_load.cpp"
    src/platform/bo1_db_file_load.cpp
    src/platform/bo1_db_bridge.cpp
    src/platform/bo1_textures.cpp
)
target_include_directories(bo1_database PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
    "${BO1_ZLIB_DIR}"
)
target_compile_definitions(bo1_database PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_database PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-everything
)
target_link_libraries(bo1_database PUBLIC bo1_zlib)

# ==============================================================================
# 1c. Fase 1 del motor real: universal/ + xanim/ (matematicas, dvars, DObj/XAnim reales)
# ==============================================================================
set(BO1_UNIV_DIR  "${BO1_ENGINE_DIR}/engine/universal")
set(BO1_XANIM_DIR "${BO1_ENGINE_DIR}/engine/xanim")

add_library(bo1_universal STATIC
    "${BO1_UNIV_DIR}/com_math.cpp"
    "${BO1_UNIV_DIR}/com_math_anglevectors.cpp"
    "${BO1_UNIV_DIR}/com_pack.cpp"
    "${BO1_UNIV_DIR}/com_shared.cpp"
    "${BO1_UNIV_DIR}/q_shared.cpp"
    "${BO1_UNIV_DIR}/q_parse.cpp"
    "${BO1_UNIV_DIR}/surfaceflags.cpp"
    "${BO1_UNIV_DIR}/com_vector4_const.cpp"
    "${BO1_UNIV_DIR}/aabbtree.cpp"
    "${BO1_UNIV_DIR}/com_convexhull.cpp"
    "${BO1_UNIV_DIR}/dvar.cpp"
)
target_include_directories(bo1_universal PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
)
target_compile_definitions(bo1_universal PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_universal PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-everything
)

add_library(bo1_xanim STATIC
    "${BO1_XANIM_DIR}/dobj.cpp"
    "${BO1_XANIM_DIR}/dobj_skel.cpp"
    "${BO1_XANIM_DIR}/dobj_utils.cpp"
    "${BO1_XANIM_DIR}/xanim.cpp"
    "${BO1_XANIM_DIR}/xanim_calc.cpp"
    "${BO1_XANIM_DIR}/xanim_clientnotify.cpp"
    "${BO1_XANIM_DIR}/xmodel.cpp"
    "${BO1_XANIM_DIR}/xmodel_utils.cpp"
)
target_include_directories(bo1_xanim PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
)
target_compile_definitions(bo1_xanim PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_xanim PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-everything
)

# ==============================================================================
# 1d. Fase 1 del motor real: qcommon/cm_* (CM_Trace real) + bgame/ (Pmove real)
# ==============================================================================
set(BO1_QCOMMON_DIR "${BO1_ENGINE_DIR}/engine/qcommon")
set(BO1_BGAME_DIR   "${BO1_ENGINE_DIR}/engine/bgame")

add_library(bo1_cm STATIC
    "${BO1_QCOMMON_DIR}/cm_load.cpp"
    "${BO1_QCOMMON_DIR}/cm_mesh.cpp"
    "${BO1_QCOMMON_DIR}/cm_staticmodel.cpp"
    "${BO1_QCOMMON_DIR}/cm_test.cpp"
    "${BO1_QCOMMON_DIR}/cm_trace.cpp"
    "${BO1_QCOMMON_DIR}/cm_tracebox.cpp"
    "${BO1_QCOMMON_DIR}/cm_world.cpp"
    "${BO1_QCOMMON_DIR}/dobj_management.cpp"
)
target_include_directories(bo1_cm PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
)
target_compile_definitions(bo1_cm PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_cm PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-everything
)

# Build-only adaptation of bg_slidemove.cpp: skip GJK prolog/epilog while CM_BoxTrace mode (0) is active
set(BO1_BG_SLIDEMOVE_OUT "${CMAKE_CURRENT_BINARY_DIR}/android_bgame/bg_slidemove.cpp")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/android_bgame")
file(READ "${BO1_BGAME_DIR}/bg_slidemove.cpp" _bg_sm_code)
string(REPLACE "if (gjkcc_in->is_server_thread)"
               "extern const dvar_s *phys_player_collision_mode; extern const dvar_s *phys_ai_collision_mode;\n    if ((!phys_player_collision_mode || phys_player_collision_mode->current.integer != 1) && (!phys_ai_collision_mode || phys_ai_collision_mode->current.integer != 1)) return;\n    if (gjkcc_in->is_server_thread)"
               _bg_sm_code "${_bg_sm_code}")
string(REPLACE "gcci = find_gjkcc_info(gjkcc_in->gjkcc_id, gjkcc_in->is_server_thread);"
               "extern const dvar_s *phys_player_collision_mode; extern const dvar_s *phys_ai_collision_mode;\n    if ((!phys_player_collision_mode || phys_player_collision_mode->current.integer != 1) && (!phys_ai_collision_mode || phys_ai_collision_mode->current.integer != 1)) return;\n    gcci = find_gjkcc_info(gjkcc_in->gjkcc_id, gjkcc_in->is_server_thread);"
               _bg_sm_code "${_bg_sm_code}")
file(WRITE "${BO1_BG_SLIDEMOVE_OUT}" "${_bg_sm_code}")

add_library(bo1_bgame STATIC
    "${BO1_BGAME_DIR}/bg_dtp.cpp"
    "${BO1_BGAME_DIR}/bg_jump.cpp"
    "${BO1_BGAME_DIR}/bg_mantle.cpp"
    "${BO1_BGAME_DIR}/bg_misc.cpp"
    "${BO1_BGAME_DIR}/bg_misctables.cpp"
    "${BO1_BGAME_DIR}/bg_perks.cpp"
    "${BO1_BGAME_DIR}/bg_pmove.cpp"
    "${BO1_BG_SLIDEMOVE_OUT}"
    "${BO1_BGAME_DIR}/bg_weapons.cpp"
    "${BO1_BGAME_DIR}/bg_weapons_ammo.cpp"
    "${BO1_BGAME_DIR}/bg_weapons_def.cpp"
    "${BO1_BGAME_DIR}/bg_weapons_util.cpp"
    "${BO1_BGAME_DIR}/bg_weapons_view.cpp"
)
target_include_directories(bo1_bgame PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
)
target_include_directories(bo1_bgame PRIVATE "${BO1_BGAME_DIR}")
target_compile_definitions(bo1_bgame PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_bgame PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-everything
)

# ==============================================================================
# 2. Compilacion de shaders GLSL -> SPIR-V (Vulkan 1.1) + headers C embebidos
# ==============================================================================
find_program(GLSLC_EXECUTABLE
    NAMES glslc
    HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{ANDROID_NDK_HOME}/shader-tools/windows-x86_64"
)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders_spv")
file(MAKE_DIRECTORY "${SHADER_OUT_DIR}")

function(add_spv_shader SHADER_NAME SYM_NAME OUT_HDR_VAR)
    set(SRC "${SHADER_SRC_DIR}/${SHADER_NAME}")
    set(SPV "${SHADER_OUT_DIR}/${SHADER_NAME}.spv")
    string(REPLACE "." "_" HDR_BASE "${SHADER_NAME}")
    set(HDR "${SHADER_OUT_DIR}/${HDR_BASE}_spv.h")
    add_custom_command(
        OUTPUT "${SPV}" "${HDR}"
        COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.1 -O "${SRC}" -o "${SPV}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/spv_to_header.py" "${SPV}" "${HDR}" "${SYM_NAME}"
        DEPENDS "${SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/spv_to_header.py"
        COMMENT "[SPIR-V 1.1] Compilando ${SHADER_NAME} -> ${HDR_BASE}_spv.h"
        VERBATIM
    )
    set(${OUT_HDR_VAR} "${HDR}" PARENT_SCOPE)
endfunction()

if(NOT GLSLC_EXECUTABLE)
    message(FATAL_ERROR "[BO1-VK] glslc es obligatorio para compilar los shaders Vulkan 1.1.")
endif()
message(STATUS "[BO1-VK] glslc encontrado : ${GLSLC_EXECUTABLE}")

add_spv_shader("bsp_world.vert" "kBspWorldVertSpv" BSP_VERT_HDR)
add_spv_shader("bsp_world.frag" "kBspWorldFragSpv" BSP_FRAG_HDR)
add_spv_shader("post.vert" "kPostVert" POST_V)
add_spv_shader("post.frag" "kPostFrag" POST_F)
add_custom_target(bo1_shaders ALL DEPENDS "${POST_V}" "${POST_F}" "${BSP_VERT_HDR}" "${BSP_FRAG_HDR}")

# ==============================================================================
# 2b. Decodificador nativo WMAv2 / xWMA (Rockbox libwma, LGPL, pure C)
# ==============================================================================
add_library(bo1_libwma STATIC
    third_party/libwma/wmadeci.c
    third_party/libwma/wmafixed.c
    third_party/libwma/ffmpeg_bitstream.c
    third_party/libwma/mdct.c
    third_party/libwma/mdct_lookup.c
    third_party/libwma/fft-ffmpeg.c
)
target_include_directories(bo1_libwma PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libwma"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libwma/compat"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libwma/compat/codecs/lib"
)
target_compile_options(bo1_libwma PRIVATE
    -O2
    -Wno-everything
    -include "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libwma/compat/codecs.h"
)

# ==============================================================================
# 3. Target principal: JNI + BO1 database/ + Vulkan 1.1 3D BSP Renderer
# ==============================================================================
add_library(bo1_android_vk SHARED
    src/platform/bo1_jni.cpp
    src/platform/bo1_engine_runtime.cpp
    src/platform/bo1_skinned_scene.cpp
    src/platform/bo1_visionset.cpp
    src/platform/bo1_audio_android.cpp
    src/platform/bo1_sys_android.cpp
    src/platform/bo1_phase1_stubs.cpp
    src/renderer_vk/vk_context.cpp
    "${BSP_VERT_HDR}"
    "${BSP_FRAG_HDR}"
)

target_include_directories(bo1_android_vk PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
    "${SHADER_OUT_DIR}"
    "${BO1_ENGINE_DIR}/engine"
    "${BO1_ENGINE_DIR}"
)

target_compile_definitions(bo1_android_vk PRIVATE
    VK_USE_PLATFORM_ANDROID_KHR=1
    BO1_ANDROID_PORT=1
    BO1_ZOMBIES_ONLY=1
    BO1_ENGINE_COMPAT=1
    $<$<BOOL:${BO1_ENABLE_VK_VALIDATION}>:BO1_ENABLE_VK_VALIDATION=1>
)

# Keep per-frame visibility checks optimized in the Android debug APK.
set_source_files_properties(src/renderer_vk/vk_context.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
target_compile_options(bo1_android_vk PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
    -fms-extensions
    -fsigned-char
    -fpermissive
    -Wno-c++11-narrowing
    -Wno-macro-redefined
)

target_link_libraries(bo1_android_vk PRIVATE
    bo1_database
    bo1_bgame
    bo1_cm
    bo1_xanim
    bo1_universal
    bo1_zlib
    bo1_libwma
)

if(ANDROID)
    target_link_libraries(bo1_android_vk PRIVATE
        vulkan
        android
        aaudio
        log
    )
endif()

add_dependencies(bo1_android_vk bo1_shaders)

# ==============================================================================
# 5. Integracion progresiva del motor recortado (Zombies-only, sin D3D9/Steam/DW)
#    Activar con: cmake --preset android-armv7a-engine-port
# ==============================================================================
if(BO1_BUILD_ENGINE_CORE)
    message(STATUS "[BO1-VK] Habilitando target progresivo bo1_engine_core (Zombies recortado)...")

    # Fase A: Nucleo minimo para FastFile + utilidades (database + universal + qcommon)
    file(GLOB BO1_DATABASE_SRCS   CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/database/*.cpp")
    file(GLOB BO1_UNIVERSAL_SRCS  CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/universal/*.cpp")
    file(GLOB BO1_QCOMMON_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/qcommon/*.cpp")
    file(GLOB BO1_STRINGED_SRCS   CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/stringed/*.cpp")
    file(GLOB BO1_DDL_SRCS        CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/ddl/*.cpp")
    file(GLOB BO1_COMMON_SRCS     CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/common/*.cpp")

    # Fase B: Logica Zombies (bgame, game, game_mp, game_sp, cgame, cgame_mp, clientscript, server, client)
    file(GLOB BO1_BGAME_SRCS      CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/bgame/*.cpp")
    file(GLOB BO1_GAME_SRCS       CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/game/*.cpp")
    file(GLOB BO1_GAME_MP_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/game_mp/*.cpp")
    file(GLOB BO1_GAME_SP_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/game_sp/*.cpp")
    file(GLOB BO1_CGAME_SRCS      CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/cgame/*.cpp")
    file(GLOB BO1_CGAME_MP_SRCS   CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/cgame_mp/*.cpp")
    file(GLOB BO1_CSCR_SRCS       CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/clientscript/*.cpp")
    file(GLOB BO1_XANIM_SRCS      CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/xanim/*.cpp")
    file(GLOB BO1_PHYSICS_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/physics/*.cpp")
    file(GLOB BO1_FX_SRCS         CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/EffectsCore/*.cpp")
    file(GLOB BO1_GLASS_SRCS      CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/glass/*.cpp")
    file(GLOB BO1_IK_SRCS         CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/ik/*.cpp")
    file(GLOB BO1_DYNENT_SRCS     CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/DynEntity/*.cpp")
    file(GLOB BO1_RAGDOLL_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/ragdoll/*.cpp")
    file(GLOB BO1_VEHICLE_SRCS    CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/vehicle/*.cpp")
    file(GLOB BO1_FLAME_SRCS      CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/flame/*.cpp")
    file(GLOB BO1_TURRET_SRCS     CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/turret/*.cpp")
    file(GLOB BO1_AIM_SRCS        CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/aim_assist/*.cpp")
    file(GLOB BO1_UI_SRCS         CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/ui/*.cpp" "${BO1_ENGINE_DIR}/engine/ui_mp/*.cpp")
    file(GLOB BO1_SERVER_SRCS     CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/server/*.cpp" "${BO1_ENGINE_DIR}/engine/server_mp/*.cpp")
    file(GLOB BO1_CLIENT_SRCS     CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/client/*.cpp" "${BO1_ENGINE_DIR}/engine/client_mp/*.cpp")

    # Modulos recortados deliberadamente (como vel.gg / bo1-zombies-coop):
    #   steam, DW, DemonWare, live, nvapi, binklib, vpx, mjpeg,
    #   groupvoice, speex, demo, devgui, CubeMapGenLib, win32,
    #   gfx_d3d (se reemplaza por renderer_vk), snd_driver_xaudio2 (se reemplaza por audio_oboe)

    # Target inicial de port progresivo: arrancamos con database/db_auth.cpp + minilzo
    # y vamos incorporando cada bloque conforme abstraemos win32/ y gfx_d3d/.
    add_library(bo1_engine_core STATIC
        "${BO1_ENGINE_DIR}/engine/minilzo/minilzo.cpp"
        "${BO1_ENGINE_DIR}/engine/database/db_auth.cpp"
    )
    target_include_directories(bo1_engine_core PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src/compat"
        "${BO1_ENGINE_DIR}/engine"
        "${BO1_ENGINE_DIR}"
        "${BO1_ZLIB_DIR}"
    )
    target_compile_options(bo1_engine_core PRIVATE
        -include "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/bo1_android_compat.h"
        -fpermissive
        -Wno-everything
    )
    target_link_libraries(bo1_engine_core PUBLIC bo1_zlib)
    target_link_libraries(bo1_android_vk PRIVATE bo1_engine_core)

    message(STATUS "[BO1-VK] Fuentes inventariadas listas para incorporar por etapas:")
    list(LENGTH BO1_DATABASE_SRCS _n_db)
    list(LENGTH BO1_UNIVERSAL_SRCS _n_uni)
    list(LENGTH BO1_QCOMMON_SRCS _n_qc)
    list(LENGTH BO1_GAME_SRCS _n_g)
    list(LENGTH BO1_CGAME_SRCS _n_cg)
    message(STATUS "  database=${_n_db}, universal=${_n_uni}, qcommon=${_n_qc}, game=${_n_g}, cgame=${_n_cg}")
endif()

# Fase 2. Validar las unidades originales sin enlazar símbolos duplicados con los stubs.
# MSVC uses int[16] for jmp_buf. Keep the declaration and storage ABI-compatible
# with Bionic in a build-only copy, including quoted local includes.
set(gsc_dir "${BO1_ENGINE_DIR}/engine/clientscript")
set(gsc_out "${CMAKE_CURRENT_BINARY_DIR}/android_vm/clientscript")
file(GLOB gsc_files CONFIGURE_DEPENDS "${gsc_dir}/*.cpp" "${gsc_dir}/*.h")
set(BO1_GSC_SOURCES)
foreach(source IN LISTS gsc_files)
    get_filename_component(name "${source}" NAME)
    configure_file("${source}" "${gsc_out}/${name}" COPYONLY)
    if(name MATCHES "^cscr_evaluate[.](cpp|h)$")
        file(READ "${source}" code)
        string(REPLACE "int g_script_error[2][33][16]" "jmp_buf g_script_error[2][33]" code "${code}")
        string(REPLACE "_setjmp(" "setjmp(" code "${code}")
        file(WRITE "${gsc_out}/${name}" "${code}")
    endif()
    # The original reader ignores zlib failures. Reject partial output before parsing it.
    if(name STREQUAL "cscr_parser.cpp")
        file(READ "${source}" code)
        # FastFile script headers are byte-aligned. Typed loads can become ARMv7 LDRD.
        string(REPLACE "len = *(unsigned int *)rawfile->buffer;"
                       "unsigned int sizes[2]; __builtin_memcpy(sizes, rawfile->buffer, sizeof sizes); len = sizes[0];" code "${code}")
        string(REPLACE "inlen = *((unsigned int *)rawfile->buffer + 1);"
                       "inlen = sizes[1];" code "${code}")
        set(inflate_call "uncompress((unsigned __int8 *)sourceBuf, &outlen, (unsigned __int8 *)rawfile->buffer + 8, inlen);")
        string(FIND "${code}" "${inflate_call}" call_offset)
        if(call_offset EQUAL -1)
            message(FATAL_ERROR "Review Android FastFile decompression checks after parser change")
        endif()
        string(REPLACE "${inflate_call}" "if (!sourceBuf) return nullptr;
            if (uncompress((unsigned __int8 *)sourceBuf, &outlen, (unsigned __int8 *)rawfile->buffer + 8, inlen) != 0 || outlen != (uLongf)len) {
                extern void AndroidFreeTempHigh(char*); AndroidFreeTempHigh(sourceBuf);
                return nullptr;
            }" code "${code}")
        file(WRITE "${gsc_out}/${name}" "${code}")
    endif()
    # ARMv7 VFP vldr/vstr requires 4-byte alignment; GSC bytecode streams are 1-byte aligned.
    if(name STREQUAL "cscr_compiler.cpp")
        file(READ "${source}" code)
        string(REPLACE "*(float *)gScrCompileGlob[inst].codePos = value;"
                       "std::memcpy(gScrCompileGlob[inst].codePos, &value, sizeof(float));" code "${code}")
        file(WRITE "${gsc_out}/${name}" "${code}")
    endif()
    if(name STREQUAL "cscr_vm.cpp")
        file(READ "${source}" code)
        string(REPLACE "v2 = *(_WORD *)*pos;"
                       "std::memcpy(&v2, *pos, sizeof(v2));" code "${code}")
        string(REPLACE "uintptr_t value = *(reinterpret_cast<const uintptr_t *>(*pos));"
                       "uintptr_t value; std::memcpy(&value, *pos, sizeof(value));" code "${code}")
        string(REPLACE "float value = *(reinterpret_cast<const float *>(*pos));"
                       "float value; std::memcpy(&value, *pos, sizeof(value));" code "${code}")
        string(REPLACE "int value = *(int *)*pos;"
                       "int value; std::memcpy(&value, *pos, sizeof(value));" code "${code}")
        string(REPLACE "v3 = *(unsigned int *)*pos;"
                       "std::memcpy(&v3, *pos, sizeof(v3));" code "${code}")
        string(REPLACE "localFs.top[1].u.vectorValue = Scr_ReadVector(&localFs.pos);"
                       "{ float _vec[3]; std::memcpy(_vec, localFs.pos, sizeof(_vec)); localFs.pos += sizeof(_vec); localFs.top[1].u.vectorValue = Scr_AllocVector(inst, _vec); }" code "${code}")
        file(WRITE "${gsc_out}/${name}" "${code}")
    endif()
    if(name MATCHES "[.]cpp$")
        list(APPEND BO1_GSC_SOURCES "${gsc_out}/${name}")
    endif()
endforeach()
add_library(bo1_gsc STATIC EXCLUDE_FROM_ALL ${BO1_GSC_SOURCES})
target_include_directories(bo1_gsc BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/android_vm")
target_compile_options(bo1_gsc PRIVATE "SHELL:-include bo1_android_compat.h -include bo1_gsc_android.h")
add_library(bo1_registry STATIC EXCLUDE_FROM_ALL "${BO1_ENGINE_DIR}/engine/database/db_registry.cpp")
foreach(module IN ITEMS bo1_gsc bo1_registry)
    target_include_directories(${module} PRIVATE $<TARGET_PROPERTY:bo1_bgame,INCLUDE_DIRECTORIES>)
    target_compile_definitions(${module} PRIVATE BO1_ENGINE_COMPAT=1)
    target_compile_options(${module} PRIVATE $<TARGET_PROPERTY:bo1_bgame,COMPILE_OPTIONS>)
endforeach()
target_compile_options(bo1_registry PRIVATE "SHELL:-include bo1_registry_android.h")
target_link_options(bo1_android_vk PRIVATE -Wl,--gc-sections)
target_link_libraries(bo1_android_vk PRIVATE bo1_gsc)

target_sources(bo1_android_vk PRIVATE src/platform/bo1_vm_check.cpp)
target_compile_options(bo1_gsc PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden)
# XAnim now fires real GSC script notifies directly through bo1_gsc + bo1_server_entry.
set_source_files_properties("${gsc_out}/cscr_stringlist.cpp" "${gsc_out}/cscr_memorytree.cpp"
    PROPERTIES COMPILE_DEFINITIONS "Scr_DumpScriptThreads=Android_Scr_DumpScriptThreads;Scr_DumpScriptVariablesDefault=Android_Scr_DumpScriptVariablesDefault;Scr_TerminalError=Android_Scr_TerminalError")
target_sources(bo1_universal PRIVATE "${BO1_ENGINE_DIR}/engine/universal/mem_userhunk.cpp")
target_sources(bo1_universal PRIVATE
    "${BO1_ENGINE_DIR}/engine/universal/mem_firstfit.cpp"
    "${BO1_ENGINE_DIR}/engine/universal/mem_fixed.cpp")
target_compile_definitions(bo1_database PRIVATE $<$<CONFIG:Debug>:BO1_CHECK_ALL_SCRIPTS>)

# Phase 2 full local server replaces the isolated bo1_alias_test diagnostic.

# Compile the actual local server and script binding units independently of the VM test.
include(scripts/server-entry.cmake)
target_include_directories(bo1_server_entry PRIVATE $<TARGET_PROPERTY:bo1_bgame,INCLUDE_DIRECTORIES>)
target_compile_definitions(bo1_server_entry PRIVATE BO1_ENGINE_COMPAT=1)
target_compile_options(bo1_server_entry PRIVATE $<TARGET_PROPERTY:bo1_bgame,COMPILE_OPTIONS>
    -ffunction-sections -fdata-sections -fvisibility=hidden -ferror-limit=100)
foreach(domain IN ITEMS game game_sp game_mp server server_mp)
    file(GLOB domain_units CONFIGURE_DEPENDS "${BO1_ENGINE_DIR}/engine/${domain}/*.cpp")
    list(FILTER domain_units EXCLUDE REGEX "/(g_main_mp|g_spawn_mp|g_scr_main_mp|g_scr_sp_entity|sv_init_mp)[.]cpp$")
    list(APPEND local_game_sources ${domain_units})
endforeach()
include(scripts/local-game.cmake)
add_library(bo1_local_game STATIC EXCLUDE_FROM_ALL ${local_game_sources})
target_include_directories(bo1_local_game PRIVATE $<TARGET_PROPERTY:bo1_bgame,INCLUDE_DIRECTORIES>)
target_compile_options(bo1_local_game PRIVATE $<TARGET_PROPERTY:bo1_server_entry,COMPILE_OPTIONS>)
target_compile_definitions(bo1_local_game PRIVATE BO1_ENGINE_COMPAT=1)
set(server_support_units
    bgame/bg_actor_prone bgame/bg_animation bgame/bg_animconditions
    bgame/bg_dog bgame/bg_dog_animations_mp bgame/bg_unlockable_items
    bgame/bg_vehicles_mp bgame/bg_vehicle_anim bgame/bg_weapons_attachment
    client_mp/g_client_mp client_mp/sv_client_mp
    qcommon/cm_showcollision qcommon/com_bsp
    qcommon/com_clients qcommon/com_gamemodes qcommon/msg_anim_commands
    qcommon/msg_mp qcommon/sv_msg_write qcommon/sv_msg_write_mp
    universal/com_constantconfigstrings universal/com_stringtable minilzo/minilzo
    glass/glass_server glass/glass_allocator glass/glass_shard
    DynEntity/DynEntity_server DynEntity/DynEntity_coll DynEntity/DynEntity_gamestate
    physics/destructible cgame/cg_hudelem
    DynEntity/DynEntity_load_obj qcommon/dvar_cmds qcommon/md4
    qcommon/cmd qcommon/huffman qcommon/legacyhacks
    ddl/ddl_buffer ddl/ddl_converter ddl/ddl_lookup
    bgame/bg_weapons_load_obj bgame/bg_fire cgame/cg_spawn
    universal/com_buildinfo universal/com_loadutils universal/com_encode
    universal/com_stringtable_obj universal/reliablemsg universal/UserInfo
    universal/mem_largelocal universal/curve universal/CurveManager
    qcommon/graph qcommon/cm_load_obj glass/glass_load_obj
    stringed/stringed_hooks stringed/stringed_ingame
    xanim/xmodel_load_obj flame/flame_system)
foreach(unit IN LISTS server_support_units)
    target_sources(bo1_local_game PRIVATE "${BO1_ENGINE_DIR}/engine/${unit}.cpp")
endforeach()
target_sources(bo1_local_game PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/bo1_fs_android.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/bo1_server_platform.cpp"
)

# Full authentic game bindings now come from bo1_server_entry + bo1_local_game.
include(scripts/android-hunk.cmake)
target_compile_options(bo1_xanim PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden)

# Phase 2: Link the complete authentic local listen server & Zombies game logic into libbo1_android_vk.so.
target_sources(bo1_android_vk PRIVATE src/platform/bo1_server_boot.cpp)
target_link_libraries(bo1_android_vk PRIVATE bo1_server_entry bo1_local_game bo1_gsc bo1_database bo1_bgame bo1_cm bo1_xanim bo1_universal bo1_zlib)
target_compile_options(bo1_cm PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden)
target_compile_options(bo1_bgame PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden)
