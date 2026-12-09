cmake_minimum_required(VERSION 3.26)
cmake_policy(SET CMP0141 NEW)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")

project(IndieAssetOrganizerNative
    VERSION 2.6.2
    DESCRIPTION "PixelTrunk — Indie Asset Organizer"
    LANGUAGES C CXX
)
if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC OFF)

# 64-bit Windows (the main target) or 64-bit Linux (the Linux and handheld edition, H15).
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "PixelTrunk targets 64-bit Windows or 64-bit Linux.")
endif()

if(WIN32)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Svg Network Test)
else()
    # Linux builds use the distribution's Qt (6.4 on Ubuntu 24.04 / Debian 12) and bundle it.
    find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Svg Network Test DBus)
endif()

# ---------------------------------------------------------------------------
# Compiler & Linker Hardening + Optimization Flags
# ---------------------------------------------------------------------------
# Online backup app registrations (see docs/ONLINE_BACKUP_SETUP.md). Empty = that provider shows "not set up".
set(PIXELTRUNK_GOOGLE_CLIENT_ID "" CACHE STRING "Google OAuth desktop client id")
set(PIXELTRUNK_GOOGLE_CLIENT_SECRET "" CACHE STRING "Google OAuth desktop client secret (non-confidential)")
set(PIXELTRUNK_DROPBOX_APP_KEY "" CACHE STRING "Dropbox app key")
set(PIXELTRUNK_ONEDRIVE_CLIENT_ID "" CACHE STRING "Microsoft Entra application (client) id")
# Edition: FREE = organiser, previews, formats, import/export, backups; PRO adds engines, sync, mini browser and the
# advanced workflow tools.
set(PIXELTRUNK_EDITION "PRO" CACHE STRING "FREE or PRO")
set_property(CACHE PIXELTRUNK_EDITION PROPERTY STRINGS FREE PRO)

# Single source of truth for the version (window title, About, VERSIONINFO, packaging).
configure_file(resources/pixeltrunk_version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/pixeltrunk_version.h @ONLY)
# The Blender -> Unreal export script, embedded as bytes (no string-literal length limits).
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/blender/unreal_export.py)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/resources/blender/unreal_export.py PT_UNREAL_PY HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," PT_UNREAL_PY "${PT_UNREAL_PY}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/unreal_export_py.h.tmp
     "// Generated from resources/blender/unreal_export.py. Do not edit.\n#pragma once\nstatic const unsigned char kUnrealExportPy[] = {${PT_UNREAL_PY}};\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/generated/unreal_export_py.h.tmp ${CMAKE_CURRENT_BINARY_DIR}/generated/unreal_export_py.h COPYONLY)

add_library(iao_build_flags INTERFACE)
target_include_directories(iao_build_flags INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_definitions(iao_build_flags INTERFACE
    PIXELTRUNK_GOOGLE_CLIENT_ID="${PIXELTRUNK_GOOGLE_CLIENT_ID}"
    PIXELTRUNK_GOOGLE_CLIENT_SECRET="${PIXELTRUNK_GOOGLE_CLIENT_SECRET}"
    PIXELTRUNK_DROPBOX_APP_KEY="${PIXELTRUNK_DROPBOX_APP_KEY}"
    PIXELTRUNK_ONEDRIVE_CLIENT_ID="${PIXELTRUNK_ONEDRIVE_CLIENT_ID}"
    $<$<STREQUAL:${PIXELTRUNK_EDITION},FREE>:PIXELTRUNK_EDITION_FREE=1>
    $<$<BOOL:${WIN32}>:UNICODE>
    $<$<BOOL:${WIN32}>:_UNICODE>
    $<$<BOOL:${WIN32}>:NOMINMAX>
    $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN>
    _CRT_SECURE_NO_WARNINGS
    QT_NO_CAST_FROM_BYTEARRAY
    QT_USE_QSTRINGBUILDER
)

if(MSVC)
    target_compile_options(iao_build_flags INTERFACE
        /W4
        /permissive-
        /utf-8
        /Zc:__cplusplus
        /Zc:inline
        /EHsc
        /MP
        /sdl
        /guard:cf
        $<$<CONFIG:Release>:/O2 /Oi /Ot /GL /Gw>
    )
    target_link_options(iao_build_flags INTERFACE
        /DYNAMICBASE
        /HIGHENTROPYVA
        /NXCOMPAT
        /CETCOMPAT
        /guard:cf
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
elseif(MINGW)
    # MinGW-w64 is supported for CI and cross-compiled test builds (release builds use MSVC).
    target_compile_options(iao_build_flags INTERFACE
        -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers
        $<$<CONFIG:Release>:-O2>
    )
    target_compile_definitions(iao_build_flags INTERFACE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
else()
    target_compile_options(iao_build_flags INTERFACE
        -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers -fPIC
        $<$<CONFIG:Release>:-O2>
    )
    target_link_options(iao_build_flags INTERFACE -Wl,-z,relro,-z,now)
endif()

# ---------------------------------------------------------------------------
# 3D model loaders (v2.0): ufbx for FBX / OBJ, cgltf (header-only, built in model_loader.cpp) for glTF / GLB
# ---------------------------------------------------------------------------
add_library(iao_ufbx STATIC third_party/ufbx/ufbx.c)
target_include_directories(iao_ufbx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ufbx ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf)
target_compile_definitions(iao_ufbx PRIVATE UFBX_NO_SUBDIVISION UFBX_NO_TESSELLATION UFBX_NO_GEOMETRY_CACHE UFBX_NO_SCENE_EVALUATION UFBX_NO_SKINNING_EVALUATION UFBX_NO_ANIMATION_BAKING)
if(MSVC)
    target_compile_options(iao_ufbx PRIVATE /W0)
else()
    target_compile_options(iao_ufbx PRIVATE -w -O2)
endif()

# ONNX Runtime for smart search (H11) is loaded at run time, never linked. Point this at a folder holding
# onnxruntime.dll (Windows) or libonnxruntime.so.1 (Linux) — e.g. the official build inside the npm package
# onnxruntime-node@1.20.1 (bin/napi-v3/<os>/x64) — and it is copied next to the program and the tests.
set(PIXELTRUNK_ONNXRUNTIME_DIR "" CACHE PATH "Folder with the ONNX Runtime shared library (optional)")
if(PIXELTRUNK_ONNXRUNTIME_DIR)
    file(GLOB _ort_libs "${PIXELTRUNK_ONNXRUNTIME_DIR}/onnxruntime.dll" "${PIXELTRUNK_ONNXRUNTIME_DIR}/libonnxruntime.so*")
    file(COPY ${_ort_libs} DESTINATION ${CMAKE_BINARY_DIR})
endif()

# Audio decoders (WAV / OGG / MP3 / FLAC) and ZIP reading (v2.0 wave 2)
add_library(iao_media STATIC
    third_party/miniz/miniz.c third_party/miniz/miniz_tdef.c third_party/miniz/miniz_tinfl.c third_party/miniz/miniz_zip.c
    src/core/audio_decode_impl.c
    third_party/zstd/zstddeclib.c)
target_include_directories(iao_media PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz ${CMAKE_CURRENT_SOURCE_DIR}/third_party/audio
                           ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd)
target_compile_definitions(iao_media PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
if(NOT MSVC)
    # -fwrapv: the decoders do signed arithmetic on values from the file; with corrupt input that overflows, which is
    # undefined behaviour unless wrap-around is defined (found by fuzzing, dr_flac).
    target_compile_options(iao_media PRIVATE -w -O2 -fwrapv)
endif()

# ---------------------------------------------------------------------------
# Embedded SQLite 3.54.1 Amalgamation (Static C Target, Zero External .dll)
# ---------------------------------------------------------------------------
add_library(iao_sqlite STATIC
    third_party/sqlite3/sqlite3.c
)
target_include_directories(iao_sqlite PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite3
)
target_compile_definitions(iao_sqlite PRIVATE
    SQLITE_THREADSAFE=2
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    SQLITE_LIKE_DOESNT_MATCH_BLOBS=1
    SQLITE_MAX_EXPR_DEPTH=0
    SQLITE_OMIT_DEPRECATED=1
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_OMIT_SHARED_CACHE=1
    SQLITE_USE_ALLOCA=1
    SQLITE_ENABLE_FTS5=1
    SQLITE_ENABLE_JSON1=1
)
if(MSVC)
    target_compile_options(iao_sqlite PRIVATE /W0 $<$<CONFIG:Release>:/O2 /GL>)
endif()

# ---------------------------------------------------------------------------
# Core & Platform Library (iao_core)
# ---------------------------------------------------------------------------
if(WIN32)
    set(IAO_PLATFORM_SOURCE src/platform/windows_platform.cpp)
else()
    set(IAO_PLATFORM_SOURCE src/platform/posix_platform.cpp)
endif()
set(IAO_CORE_SOURCES
    ${IAO_PLATFORM_SOURCE}
    src/platform/single_instance.cpp
    src/platform/diagnostics_log.cpp
    src/platform/cloud_folders.cpp
    src/platform/diagnostics_log.hpp
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/project_registry.cpp")
    list(APPEND IAO_CORE_SOURCES
        src/core/project_registry.cpp
        src/core/preferences_store.cpp
        src/core/metadata_repository.cpp
        src/core/data_migrator.cpp
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/asset_index.cpp")
    list(APPEND IAO_CORE_SOURCES
        src/core/asset_index.cpp
        src/core/directory_scanner.cpp
        src/core/header_probe_service.cpp
        src/core/header_probe_service.hpp
        src/core/library_cache.cpp
        src/core/library_cache.hpp
        src/core/incremental_scan.cpp
        src/core/incremental_scan.hpp
        src/core/search_query.cpp
        src/core/search_query.hpp
        src/core/credits.cpp
        src/core/rename_pattern.cpp
        src/core/project_backup.cpp
        src/core/engine_link.cpp
        src/core/model_loader.cpp
        src/core/model_render.cpp
        src/core/asset_tools.cpp
        src/core/audio.cpp
        src/core/zip_pack.cpp
        src/core/font_preview.cpp
        src/core/library_ops.cpp
        src/core/release_tools.cpp
        src/core/extra_formats.cpp
        src/core/engine_sync.cpp
        src/core/edition.cpp
        src/core/blend_loader.cpp
        src/core/blender_bridge.cpp
        src/core/onnx_runtime.cpp
        src/core/smart_search.cpp
        src/core/smart_index.cpp
        src/core/export_profiles.cpp
        src/core/online_drive.cpp
        src/core/credits.hpp
        src/core/filesystem_watcher.cpp
        src/core/filesystem_watcher.hpp
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/thumbnail_pipeline.cpp")
    list(APPEND IAO_CORE_SOURCES
        src/core/thumbnail_pipeline.cpp
        src/core/thumbnail_pipeline.hpp
        src/core/tga_decoder.cpp
        src/core/tga_decoder.hpp
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/filesystem_engine.cpp")
    list(APPEND IAO_CORE_SOURCES
        src/core/recovery_journal.cpp
        src/core/filesystem_engine.cpp
        src/core/undo_manager.cpp
        src/core/operation_coordinator.cpp
        src/core/operation_coordinator.hpp
    )
endif()

add_library(iao_core STATIC
    ${IAO_CORE_SOURCES}
    src/platform/single_instance.hpp
)
target_include_directories(iao_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(iao_core PUBLIC
    iao_build_flags
    iao_sqlite
    iao_ufbx
    iao_media
    Qt6::Core
    Qt6::Gui
    Qt6::Network
)
if(WIN32)
    target_link_libraries(iao_core PUBLIC winmm crypt32 bcrypt ole32 shell32 shlwapi advapi32 user32 userenv uuid dbghelp)
else()
    target_link_libraries(iao_core PUBLIC Qt6::DBus ${CMAKE_DL_LIBS} pthread)
endif()

# ---------------------------------------------------------------------------
# Native Qt 6 Widgets Presentation Library (iao_ui) & Main Executable
# ---------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/main_window.cpp")
    add_library(iao_ui STATIC
        resources/resources.qrc
        src/ui/smart_search_ui.cpp
        src/ui/dialog_chrome.cpp
        src/ui/prompt_dialogs.cpp
        src/ui/blender_dialogs.cpp
        src/ui/blender_dialogs.hpp
        src/ui/prompt_dialogs.hpp
        src/ui/command_bar.cpp
        src/ui/dialog_chrome.hpp
        src/ui/command_bar.hpp
        src/ui/smart_search_ui.hpp
        src/ui/theme.cpp
        src/ui/theme.hpp
        src/ui/icons.cpp
        src/ui/icons.hpp
        src/ui/motion.cpp
        src/ui/motion.hpp
        src/ui/flow_layout.cpp
        src/ui/flow_layout.hpp
        src/ui/presentation_models.cpp
        src/ui/presentation_models.hpp
        src/ui/breadcrumbs.cpp
        src/ui/breadcrumbs.hpp
        src/ui/filter_bar.cpp
        src/ui/filter_bar.hpp
        src/ui/asset_grid.cpp
        src/ui/asset_grid.hpp
        src/ui/sidebar.cpp
        src/ui/sidebar.hpp
        src/ui/inspector.cpp
        src/ui/inspector.hpp
        src/ui/dialogs.cpp
        src/ui/dialogs.hpp
        src/ui/quick_look.cpp
        src/ui/selection_bar.cpp
        src/ui/tool_dialogs.cpp
        src/ui/media_dialogs.cpp
        src/ui/release_dialogs.cpp
        src/ui/drop_forwarder.cpp
        src/ui/floating_browser.cpp
        src/ui/export_dialog.cpp
        src/ui/online_backup_dialog.cpp
        src/ui/quick_look.hpp
        src/ui/feature_dialogs.cpp
        src/ui/feature_dialogs.hpp
        src/ui/main_window.cpp
        src/ui/main_window.hpp
    )
    target_link_libraries(iao_ui PUBLIC
        iao_core
        Qt6::Widgets
        Qt6::Svg
    )

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
        if(WIN32)
            add_executable(PixelTrunk WIN32 src/main.cpp resources/app.rc)
        else()
            add_executable(PixelTrunk src/main.cpp)
            # The portable Linux build looks for its bundled libraries in lib/ next to the program.
            set_target_properties(PixelTrunk PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
        endif()
        target_link_libraries(PixelTrunk PRIVATE iao_ui)
    endif()
    # Developer tool: renders the dialogs into PNGs for visual review (not shipped).
    add_executable(ui_gallery tools/ui_gallery.cpp)
    target_link_libraries(ui_gallery PRIVATE iao_ui)
    # Parser fuzzer (development only): cmake -DPIXELTRUNK_BUILD_FUZZ=ON, best with -fsanitize=address,undefined.
    option(PIXELTRUNK_BUILD_FUZZ "Build the pt_fuzz parser fuzzer" OFF)
    if(NOT WIN32)
        add_executable(pt_fuzz tools/fuzz_parsers.cpp)
        target_link_libraries(pt_fuzz PRIVATE iao_ui)
    endif()
    if(PIXELTRUNK_BUILD_FUZZ AND NOT WIN32)
        add_executable(perf_probe tools/perf_probe.cpp)
        target_link_libraries(perf_probe PRIVATE iao_ui Qt6::Test)
    endif()
    # Command-line tool for build pipelines (H10): console subsystem, core library only.
    add_executable(pixeltrunk-cli tools/cli_main.cpp)
    target_link_libraries(pixeltrunk-cli PRIVATE iao_core)
endif()

# ---------------------------------------------------------------------------
# Automated CTest Suites & Native Benchmark Harness
# ---------------------------------------------------------------------------
enable_testing()

macro(iao_add_test target_name src_file link_target)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${src_file}")
        add_executable(${target_name} ${src_file})
        target_link_libraries(${target_name} PRIVATE ${link_target} Qt6::Test)
        add_test(NAME ${target_name} COMMAND ${target_name} -o -,txt)
        set_tests_properties(${target_name} PROPERTIES
            TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1"
        )
    endif()
endmacro()

iao_add_test(test_data_layer      tests/test_data_layer.cpp      iao_core)
iao_add_test(test_scanner_index   tests/test_scanner_index.cpp   iao_core)
iao_add_test(test_thumbnails      tests/test_thumbnails.cpp      iao_core)
iao_add_test(test_fs_undo_journal tests/test_fs_undo_journal.cpp iao_core)

if(TARGET iao_ui)
    iao_add_test(test_ui_and_integration tests/test_ui_and_integration.cpp iao_ui)
    iao_add_test(test_security_hardening tests/test_security_hardening.cpp iao_ui)
    iao_add_test(test_regressions tests/test_regressions.cpp iao_ui)
    iao_add_test(test_features tests/test_features.cpp iao_ui)
    iao_add_test(test_golden tests/test_golden.cpp iao_ui)
set_tests_properties(test_golden PROPERTIES TIMEOUT 300)
if(TARGET pt_fuzz)
    # Damaged files that once crashed a parser (found by tools/fuzz_parsers.cpp): each must now load or fail cleanly.
    file(GLOB _fuzz_fixtures ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fuzz/*)
    add_test(NAME fuzz_regressions COMMAND pt_fuzz 0 1 ${CMAKE_BINARY_DIR}/fuzz_replay ${_fuzz_fixtures})
    set_tests_properties(fuzz_regressions PROPERTIES TIMEOUT 120 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
    iao_add_test(test_v2 tests/test_v2.cpp iao_ui)
    iao_add_test(test_v3 tests/test_v3.cpp iao_ui)
    iao_add_test(test_v4 tests/test_v4.cpp iao_ui)
    iao_add_test(test_blend tests/test_blend.cpp iao_ui)
    iao_add_test(test_smart tests/test_smart.cpp iao_ui)
    target_compile_definitions(test_smart PRIVATE PT_TEST_DATA_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    target_compile_definitions(test_blend PRIVATE PT_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/blend")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_main.cpp")
        add_executable(iao_bench bench/bench_main.cpp)
        target_link_libraries(iao_bench PRIVATE iao_ui)
    endif()
endif()
