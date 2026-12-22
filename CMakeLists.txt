cmake_minimum_required(VERSION 3.20)
project(FastC LANGUAGES C)
enable_language(ASM)

file(GLOB FC_SHARED_UI CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/host/ui/*.c")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# ---- Platform detection ----
if(NOT DEFINED FASTC_TARGET_PLATFORM OR FASTC_TARGET_PLATFORM STREQUAL "")
    if(WIN32)
        set(FASTC_TARGET_PLATFORM "win-x64" CACHE STRING "FastC target platform")
    else()
        set(FASTC_TARGET_PLATFORM "linux-x64" CACHE STRING "FastC target platform")
    endif()
endif()

# ---- Standalone export / updater cache options ----
set(FASTC_APP_VERSION         "" CACHE STRING "Override app.conf version for standalone export")
set(FASTC_UPDATE_URL          "" CACHE STRING "Baked primary update manifest URL")
set(FASTC_UPDATE_FALLBACK_URL "" CACHE STRING "Baked fallback update manifest URL")
set(FASTC_UPDATE_TOKEN        "" CACHE STRING "Baked per-user revocable update token")
set(FASTC_UPDATE_PUBKEY       "" CACHE STRING "Baked Ed25519 signing public key (64 hex)")
option(FASTC_EXPORT_MEDIA   "Force-link MediaAPI into standalone exports" OFF)
option(FASTC_EXPORT_UPDATER "Force-link UpdaterAPI into standalone exports" OFF)
option(FASTC_EXPORT_TREEMAP "Force-link treemap services into standalone exports" OFF)

set(FC_TREEMAP_SRCS
    host/fs_index.c
    host/line_count.c
    host/app_store.c
    host/file_ops.c
    host/preview.c
    host/image_decode.c
    host/binary_info.c
    host/treemap_services.c
    host/treemap_ctl.c
)

# ---- Common source lists (single source of truth across host, exports, and tests) ----
set(FC_EXPORT_SRCS
    export/main.c
    export/instance.c
    export/guest_adapter.c
)

set(FC_AUDIO_CODEC_SRCS
    third_party/audio/codecs_impl.c
    third_party/audio/midi_decoder.c
    third_party/audio/container_codecs.c
)

set(FC_UPDATER_3P_SRCS
    third_party/updater/monocypher.c
    third_party/updater/monocypher-ed25519.c
    third_party/updater/zstddeclib.c
    third_party/updater/updater_crypto.c
)

set(FC_MEDIA_SRCS
    host/media_queries.c
    host/media.c
    host/media_state.c
    host/media_scan.c
    host/media_playback.c
    host/media_soundfont.c
)
if(NOT FASTC_TARGET_PLATFORM STREQUAL "win-x64")
    list(APPEND FC_MEDIA_SRCS host/mpris_linux.c)
endif()

# Aggregate target for building all standalone apps supported by this preset.
add_custom_target(all_apps)

# ============================================================================
# Branch 1: Freestanding WASM32 runtime
# ============================================================================
if(FASTC_TARGET_PLATFORM STREQUAL "wasm")
    add_library(fc_wasm_runtime OBJECT
        export/wasm_main.c
        export/guest_adapter.c
        export/backend_wasm.c
        export/freestanding.c
        export/wasm-shim.c
        ${FC_SHARED_UI}
        host/text_ops.c
        host/treemap_ops.c
    )
    target_include_directories(fc_wasm_runtime PUBLIC
        export/wasm-shim
        include
        host
        third_party/stb
    )
    target_compile_options(fc_wasm_runtime PRIVATE
        --target=wasm32 -nostdlib -ffreestanding -fno-builtin -O2 -Wall
    )

    include(FastCApp)
    file(GLOB _app_confs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/apps/*/app.conf")
    foreach(_conf IN LISTS _app_confs)
        get_filename_component(_app_dir "${_conf}" DIRECTORY)
        get_filename_component(_app_name "${_app_dir}" NAME)
        fastc_add_standalone_app("${_app_name}")
    endforeach()
    return()
endif()

# ============================================================================
# Branch 2: Windows x64 standalone cross-build (MinGW-w64)
# ============================================================================
if(FASTC_TARGET_PLATFORM STREQUAL "win-x64")
    set(FASTC_WIN_INCLUDES
        "${CMAKE_SOURCE_DIR}/third_party"
        "${CMAKE_SOURCE_DIR}/third_party/stb"
        "${CMAKE_SOURCE_DIR}/third_party/updater"
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/host"
    )
    set(FASTC_WIN_EXPORT_FLAGS
        -Os -flto=auto -D_WIN32_WINNT=0x0601 -DFASTC_STANDALONE
        -ffunction-sections -fdata-sections
        -Wall -Wextra -Werror=format -Wno-format-zero-length
    )

    include(OpusSources)
    add_library(fc_opus STATIC ${FC_OPUS_SRCS})
    target_include_directories(fc_opus PRIVATE ${FC_OPUS_INCLUDES})
    target_compile_definitions(fc_opus PRIVATE ${FC_OPUS_DEFS})
    target_compile_options(fc_opus PRIVATE
        -Os -flto=auto -D_WIN32_WINNT=0x0601 -w -ffunction-sections -fdata-sections
    )
    set_target_properties(fc_opus PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE 16
    )
    set_source_files_properties(third_party/opus/celt/celt_decoder.c PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON
    )

    add_library(fc_thirdparty_codecs STATIC ${FC_AUDIO_CODEC_SRCS})
    target_include_directories(fc_thirdparty_codecs PRIVATE include third_party/audio third_party/opus/include)
    target_compile_definitions(fc_thirdparty_codecs PRIVATE FASTC_HAS_BUILTIN_OPUS=1)
    target_compile_options(fc_thirdparty_codecs PRIVATE
        -Os -flto=auto -D_WIN32_WINNT=0x0601 -w -ffunction-sections -fdata-sections
    )
    target_link_libraries(fc_thirdparty_codecs PUBLIC fc_opus)

    add_library(fc_thirdparty_updater STATIC ${FC_UPDATER_3P_SRCS})
    target_include_directories(fc_thirdparty_updater PRIVATE include third_party/updater)
    target_compile_options(fc_thirdparty_updater PRIVATE
        -Os -flto=auto -w -ffunction-sections -fdata-sections
    )
    set_source_files_properties(third_party/updater/zstddeclib.c PROPERTIES
        COMPILE_DEFINITIONS "ZSTD_LEGACY_SUPPORT=0;ZSTD_NO_UNUSED_FUNCTIONS=1;ZSTD_STRIP_ERROR_STRINGS=1"
    )

    add_library(fc_export_host STATIC
        ${FC_EXPORT_SRCS}
        host/os_win32.c
        host/input.c
        host/window_state.c
        ${FC_SHARED_UI}
        host/text_ops.c
        host/audio.c
        host/backend_win32_d3d11.c
    )
    target_include_directories(fc_export_host PUBLIC ${FASTC_WIN_INCLUDES})
    target_compile_options(fc_export_host PRIVATE ${FASTC_WIN_EXPORT_FLAGS})
    target_link_libraries(fc_export_host PUBLIC gdi32 user32 shell32 ole32 m)

    add_library(fc_media_opt STATIC ${FC_MEDIA_SRCS})
    target_include_directories(fc_media_opt PRIVATE ${FASTC_WIN_INCLUDES})
    target_compile_options(fc_media_opt PRIVATE ${FASTC_WIN_EXPORT_FLAGS})
    target_link_libraries(fc_media_opt PUBLIC fc_thirdparty_codecs)

    add_library(fc_updater_opt STATIC host/updater.c)
    target_include_directories(fc_updater_opt PRIVATE ${FASTC_WIN_INCLUDES})
    target_compile_options(fc_updater_opt PRIVATE ${FASTC_WIN_EXPORT_FLAGS})
    target_link_libraries(fc_updater_opt PUBLIC fc_thirdparty_updater)

    add_library(fc_treemap_opt STATIC ${FC_TREEMAP_SRCS})
    target_include_directories(fc_treemap_opt PRIVATE ${FASTC_WIN_INCLUDES})
    target_compile_options(fc_treemap_opt PRIVATE ${FASTC_WIN_EXPORT_FLAGS})

    include(FastCApp)
    file(GLOB _app_confs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/apps/*/app.conf")
    foreach(_conf IN LISTS _app_confs)
        get_filename_component(_app_dir "${_conf}" DIRECTORY)
        get_filename_component(_app_name "${_app_dir}" NAME)
        fastc_add_standalone_app("${_app_name}")
    endforeach()
    return()
endif()

# ============================================================================
# Branch 3: Native Linux / FreeBSD (Host + CLI Tools + Standalone Exports + Tests)
# ============================================================================
set(FASTC_BACKEND_SRC "host/backend_x11_gl.c" CACHE STRING "Host/export window backend source")

# FreeBSD vs Linux link details
if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(FASTC_OS_LOCAL_INC "/usr/local/include")
    set(FASTC_OS_LOCAL_LIB "-L/usr/local/lib")
    set(FASTC_OS_DL_LIB "")
    set(FASTC_OS_ATOMIC_LINK "")
else()
    set(FASTC_OS_LOCAL_INC "")
    set(FASTC_OS_LOCAL_LIB "")
    set(FASTC_OS_DL_LIB "dl")
    set(FASTC_OS_ATOMIC_LINK -Wl,--no-as-needed -latomic -Wl,--as-needed)
endif()

# Optional extra header root (e.g. read-only X11/GL/freetype2 mounts in manylinux2014 container)
set(FASTC_EXTRA_INC "" CACHE PATH "Extra header include root for container builds")

# Optional FreeType2 headers (loaded dynamically at runtime via dlopen)
find_package(PkgConfig QUIET)
set(FASTC_FT_CFLAGS "")
if(PkgConfig_FOUND)
    pkg_check_modules(FREETYPE2 QUIET freetype2)
    if(FREETYPE2_FOUND)
        list(APPEND FASTC_FT_CFLAGS -DUSE_FREETYPE ${FREETYPE2_CFLAGS_OTHER})
        set(FASTC_FT_INC "${FREETYPE2_INCLUDE_DIRS}")
    endif()
endif()
if(NOT FASTC_FT_INC AND FASTC_EXTRA_INC AND EXISTS "${FASTC_EXTRA_INC}/freetype2/ft2build.h")
    list(APPEND FASTC_FT_CFLAGS -DUSE_FREETYPE)
    set(FASTC_FT_INC "${FASTC_EXTRA_INC}/freetype2")
endif()

# libtcc discovery: prefers $HOME/.local, falls back to system libtcc-dev paths.
set(FASTC_TCC_PREFIX "$ENV{HOME}/.local" CACHE PATH "Prefix where libtcc is installed")
set(FASTC_TCC_INC_DIR "${FASTC_TCC_PREFIX}/include" CACHE PATH "libtcc include directory")
set(FASTC_TCC_LIB_DIR "${FASTC_TCC_PREFIX}/lib" CACHE PATH "libtcc lib directory")
if(EXISTS "${FASTC_TCC_LIB_DIR}/tcc")
    set(_default_tcc_dir "${FASTC_TCC_LIB_DIR}/tcc")
elseif(EXISTS "/usr/lib/x86_64-linux-gnu/tcc")
    set(_default_tcc_dir "/usr/lib/x86_64-linux-gnu/tcc")
elseif(EXISTS "/usr/lib/tcc")
    set(_default_tcc_dir "/usr/lib/tcc")
else()
    set(_default_tcc_dir "${FASTC_TCC_LIB_DIR}/tcc")
endif()
set(FASTC_TCC_DIR "${_default_tcc_dir}" CACHE PATH "TCC runtime directory (bcheck.o, bt-exe.o)")
if(EXISTS "${FASTC_TCC_LIB_DIR}/libtcc.a")
    set(FASTC_TCC_LIB "${FASTC_TCC_LIB_DIR}/libtcc.a" CACHE STRING "libtcc library")
else()
    set(FASTC_TCC_LIB "tcc" CACHE STRING "libtcc library")
endif()

set(FASTC_HOST_INCLUDES
    "${CMAKE_SOURCE_DIR}/third_party"
    "${CMAKE_SOURCE_DIR}/third_party/stb"
    "${CMAKE_SOURCE_DIR}/third_party/updater"
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/host"
    "${FASTC_TCC_INC_DIR}"
)
if(FASTC_OS_LOCAL_INC)
    list(APPEND FASTC_HOST_INCLUDES "${FASTC_OS_LOCAL_INC}")
endif()
if(FASTC_EXTRA_INC)
    list(APPEND FASTC_HOST_INCLUDES "${FASTC_EXTRA_INC}")
endif()
if(FASTC_FT_INC)
    list(APPEND FASTC_HOST_INCLUDES ${FASTC_FT_INC})
endif()

set(FASTC_BASE_FLAGS
    -O2 -Wall -Wextra -Werror=format -Wno-format-zero-length ${FASTC_FT_CFLAGS}
)
set(FASTC_EXPORT_FLAGS
    -Os -DFASTC_STANDALONE -ffunction-sections -fdata-sections
    -fno-asynchronous-unwind-tables -fno-unwind-tables
    -Wall -Wextra -Werror=format -Wno-format-zero-length ${FASTC_FT_CFLAGS}
)

if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    set(FASTC_KERNEL_SAN_FLAGS -fsanitize=array-bounds,object-size -fsanitize-trap=array-bounds,object-size)
else()
    set(FASTC_KERNEL_SAN_FLAGS -fsanitize=bounds -fsanitize-undefined-trap-on-error)
endif()

# X11, GL/GLX, and FreeType2 are loaded at runtime via dlopen().
set(FASTC_X11_LIBS ${FASTC_OS_LOCAL_LIB} -Wl,--as-needed -lm -lpthread)

# Optional LLD linker on native Linux/FreeBSD (falls back cleanly to default ld).
find_program(FASTC_LLD_EXECUTABLE ld.lld)
if(FASTC_LLD_EXECUTABLE)
    add_link_options(-fuse-ld=lld)
endif()

# ---- Shared static libraries ----

# 1. Bounds-sanitized kernel ops (OBJECT so -rdynamic exports them to JIT plugins)
# Omit -ffunction-sections/-fdata-sections so --gc-sections on fastc keeps all
# plugin-callable kernel symbols alive.
add_library(fc_kernels OBJECT host/text_ops.c host/treemap_ops.c)
target_include_directories(fc_kernels PRIVATE include)
target_compile_options(fc_kernels PRIVATE
    -O2 ${FASTC_KERNEL_SAN_FLAGS} -Wall -Wextra -Werror=format
)

# 3. Audio codecs (single size-optimized library shared across host & standalone exports)
include(OpusSources)
add_library(fc_opus STATIC ${FC_OPUS_SRCS})
target_include_directories(fc_opus PRIVATE ${FC_OPUS_INCLUDES})
target_compile_definitions(fc_opus PRIVATE ${FC_OPUS_DEFS})
target_compile_options(fc_opus PRIVATE
    -Os -w -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables
)
set_target_properties(fc_opus PROPERTIES
    UNITY_BUILD ON
    UNITY_BUILD_BATCH_SIZE 16
)
set_source_files_properties(third_party/opus/celt/celt_decoder.c PROPERTIES
    SKIP_UNITY_BUILD_INCLUSION ON
)

add_library(fc_thirdparty_codecs STATIC ${FC_AUDIO_CODEC_SRCS})
target_include_directories(fc_thirdparty_codecs PRIVATE include third_party/audio third_party/opus/include)
target_compile_definitions(fc_thirdparty_codecs PRIVATE FASTC_HAS_BUILTIN_OPUS=1)
target_compile_options(fc_thirdparty_codecs PRIVATE
    -Os -w -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables
)
target_link_libraries(fc_thirdparty_codecs PUBLIC fc_opus)

# 4. Updater crypto + zstd decoder (shared across host, CLI tools, exports, and tests)
add_library(fc_thirdparty_updater STATIC ${FC_UPDATER_3P_SRCS})
target_include_directories(fc_thirdparty_updater PRIVATE include third_party/updater)
target_compile_options(fc_thirdparty_updater PRIVATE
    -Os -w -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables
)
set_source_files_properties(third_party/updater/zstddeclib.c PROPERTIES
    COMPILE_DEFINITIONS "ZSTD_LEGACY_SUPPORT=0;ZSTD_NO_UNUSED_FUNCTIONS=1;ZSTD_STRIP_ERROR_STRINGS=1"
)

# 5. Shared host core, UI, audio, media, and updater libraries
add_library(fc_host_core STATIC
    host/os_linux.c
    host/prof.c
    host/scratch.c
    host/window_state.c
    host/config_ini.c
    host/decisions.c
    host/schema.c
)
target_include_directories(fc_host_core PUBLIC ${FASTC_HOST_INCLUDES})
target_compile_options(fc_host_core PRIVATE ${FASTC_BASE_FLAGS} -ffunction-sections -fdata-sections)
target_link_libraries(fc_host_core PUBLIC ${FASTC_OS_DL_LIB} pthread)

# Omit -ffunction-sections/-fdata-sections so --gc-sections on fastc keeps every
# plugin-callable ui_* / widget symbol alive for runtime-loaded JIT plugins.
add_library(fc_host_ui STATIC
    ${FC_SHARED_UI}
    host/input.c
)
target_include_directories(fc_host_ui PUBLIC ${FASTC_HOST_INCLUDES})
target_compile_options(fc_host_ui PRIVATE ${FASTC_BASE_FLAGS})
target_link_libraries(fc_host_ui PUBLIC fc_host_core)

add_library(fc_host_audio STATIC host/audio.c)
target_include_directories(fc_host_audio PUBLIC ${FASTC_HOST_INCLUDES})
target_compile_options(fc_host_audio PRIVATE ${FASTC_BASE_FLAGS} -ffunction-sections -fdata-sections)
target_link_libraries(fc_host_audio PUBLIC fc_host_core)

add_library(fc_media_opt STATIC ${FC_MEDIA_SRCS})
target_include_directories(fc_media_opt PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(fc_media_opt PRIVATE ${FASTC_EXPORT_FLAGS})
target_link_libraries(fc_media_opt PUBLIC fc_thirdparty_codecs fc_host_core)

add_library(fc_updater_opt STATIC host/updater.c host/update_server.c)
target_include_directories(fc_updater_opt PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(fc_updater_opt PRIVATE ${FASTC_EXPORT_FLAGS})
target_link_libraries(fc_updater_opt PUBLIC fc_thirdparty_updater fc_host_core)

add_library(fc_treemap_opt STATIC ${FC_TREEMAP_SRCS})
target_include_directories(fc_treemap_opt PRIVATE ${FASTC_HOST_INCLUDES} "${CMAKE_SOURCE_DIR}/third_party/stb")
target_compile_options(fc_treemap_opt PRIVATE ${FASTC_EXPORT_FLAGS})
target_link_libraries(fc_treemap_opt PUBLIC fc_host_core)

# 6. Standalone export runtime (export/main.c & export/guest_adapter.c compiled ONCE)
add_library(fc_export_host STATIC
    ${FC_EXPORT_SRCS}
    ${FASTC_BACKEND_SRC}
)
target_include_directories(fc_export_host PUBLIC ${FASTC_HOST_INCLUDES})
target_compile_options(fc_export_host PRIVATE ${FASTC_EXPORT_FLAGS})
target_link_libraries(fc_export_host PUBLIC
    fc_host_core fc_host_ui fc_host_audio ${FASTC_X11_LIBS} ${FASTC_OS_DL_LIB}
)

# ---- Primary Host binary: bin/fastc ----
add_executable(fastc
    host/main.c host/jit_host.c host/cmd_core.c host/probes.c host/recorder.c
    host/guest.c host/fault_report.c host/handoff.c host/stdio_transport.c
    ${FASTC_BACKEND_SRC} host/modules.c host/plugins.c host/launcher.c
    host/project.c host/project_store.c host/git.c host/lanes.c
)
target_include_directories(fastc PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_definitions(fastc PRIVATE
    USE_LIBTCC_JIT=1
    "FASTC_TCC_DIR=\"${FASTC_TCC_DIR}\""
)
target_compile_options(fastc PRIVATE ${FASTC_BASE_FLAGS} -ffunction-sections -fdata-sections)
target_link_options(fastc PRIVATE -rdynamic -Wl,--gc-sections ${FASTC_OS_ATOMIC_LINK})
target_link_libraries(fastc PRIVATE
    fc_kernels fc_host_core -Wl,--whole-archive fc_host_ui -Wl,--no-whole-archive
    fc_host_audio fc_media_opt fc_updater_opt
    ${FASTC_TCC_LIB} ${FASTC_X11_LIBS} ${FASTC_OS_DL_LIB}
)
set_target_properties(fastc PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

# ---- CLI tools: bin/prof_dump, bin/fc_release, bin/fc_update_server ----
add_executable(prof_dump tools/prof_dump.c)
target_include_directories(prof_dump PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(prof_dump PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(prof_dump PRIVATE -Wl,--gc-sections)
target_link_libraries(prof_dump PRIVATE fc_host_core)
set_target_properties(prof_dump PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(style_check tools/style_check.c)
target_include_directories(style_check PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(style_check PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(style_check PRIVATE -Wl,--gc-sections)
target_link_libraries(style_check PRIVATE fc_host_core)
set_target_properties(style_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_custom_target(style_lint
    COMMAND $<TARGET_FILE:style_check>
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Checking C style and platform boundaries"
    USES_TERMINAL
    VERBATIM
)
add_dependencies(style_lint style_check)
add_dependencies(fastc style_lint)

add_executable(fc_gates tools/fc_gates.c)
target_include_directories(fc_gates PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(fc_gates PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(fc_gates PRIVATE -Wl,--gc-sections)
target_link_libraries(fc_gates PRIVATE fc_host_core)
set_target_properties(fc_gates PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(gen_i18n tools/gen_i18n.c)
target_include_directories(gen_i18n PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(gen_i18n PRIVATE -O2 -Wall -Wextra -Werror=format)
target_link_libraries(gen_i18n PRIVATE fc_host_core)
set_target_properties(gen_i18n PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(gen_musicplayer_icon tools/gen_musicplayer_icon.c)
target_include_directories(gen_musicplayer_icon PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(gen_musicplayer_icon PRIVATE -O2 -Wall -Wextra -Werror=format)
target_link_libraries(gen_musicplayer_icon PRIVATE fc_host_core m)
set_target_properties(gen_musicplayer_icon PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(repetition tools/repetition.c)
target_include_directories(repetition PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(repetition PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(repetition PRIVATE -Wl,--gc-sections)
target_link_libraries(repetition PRIVATE fc_host_core)
set_target_properties(repetition PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(reuse tools/reuse.c)
target_include_directories(reuse PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(reuse PRIVATE -O2 -Wall -Wextra -Werror=format)
target_link_libraries(reuse PRIVATE fc_host_core)
set_target_properties(reuse PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
add_dependencies(fastc reuse repetition)

add_executable(fc_release tools/fc_release.c)
target_include_directories(fc_release PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(fc_release PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(fc_release PRIVATE -Wl,--gc-sections)
target_link_libraries(fc_release PRIVATE fc_updater_opt fc_host_core)
set_target_properties(fc_release PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

add_executable(fc_update_server tools/fc_update_server.c)
target_include_directories(fc_update_server PRIVATE ${FASTC_HOST_INCLUDES})
target_compile_options(fc_update_server PRIVATE -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror=format)
target_link_options(fc_update_server PRIVATE -Wl,--gc-sections)
target_link_libraries(fc_update_server PRIVATE fc_updater_opt fc_host_core)
set_target_properties(fc_update_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")

# ---- Auto-discovered standalone apps (from apps/*/app.conf) ----
include(FastCApp)
file(GLOB _app_confs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/apps/*/app.conf")
foreach(_conf IN LISTS _app_confs)
    get_filename_component(_app_dir "${_conf}" DIRECTORY)
    get_filename_component(_app_name "${_app_dir}" NAME)
    fastc_add_standalone_app("${_app_name}")
endforeach()

# ---- CTest suites ----
include(CTest)
if(BUILD_TESTING)
    include(FastCTests)
endif()
