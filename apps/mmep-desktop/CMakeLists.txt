# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

include(FetchContent)
find_package(glm CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

FetchContent_Declare(
    dear_imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz
    URL_HASH SHA256=746c265540bd3aa109570f29492ef4d8f5b421dd9fd0049c35ca35f21496f1a5
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(dear_imgui)

add_library(mmep-imgui STATIC
    "${dear_imgui_SOURCE_DIR}/imgui.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${dear_imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${dear_imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
    "${dear_imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp"
)

target_include_directories(mmep-imgui
    PUBLIC
        "${dear_imgui_SOURCE_DIR}"
        "${dear_imgui_SOURCE_DIR}/backends"
)

target_link_libraries(mmep-imgui
    PUBLIC
        SDL3::SDL3-static
)

add_executable(mmep-desktop
    src/main.cpp
    src/app_logging.hpp
    src/app_logging.cpp
    src/app_crash_handler.hpp
    src/app_crash_handler.cpp
    src/app_bug_report.hpp
    src/app_bug_report.cpp
    src/app_settings.hpp
    src/app_settings.cpp
    src/block_catalog.hpp
    src/block_catalog.cpp
    src/mod_metadata.hpp
    src/mod_metadata.cpp
    src/ui_theme.hpp
    src/ui_theme.cpp
    src/ui_thumbnails.hpp
    src/ui_thumbnails.cpp
    src/ui_icons.hpp
    src/ui_icons.cpp
    src/workspace_interfaces.hpp
    src/app_state.hpp
    src/app_state_internal.hpp
    src/app_state_core.cpp
    src/app_state_assets.cpp
    src/app_state_editing.cpp
    src/app_state_streaming.cpp
    src/app_state_autosave.cpp
    src/app_state_export.cpp
    src/app_state_net.cpp
    src/ui_layout.hpp
    src/ui_layout_internal.hpp
    src/ui_layout.cpp
    src/ui_start_screen.cpp
    src/ui_export_studio.hpp
    src/ui_export_studio.cpp
    src/ui_preferences.cpp
    src/ui_mods_manager.hpp
    src/ui_mods_manager.cpp
    src/ui_viewport.hpp
    src/ui_viewport.cpp
    src/ui_viewport_2d.cpp
    src/ui_panels.hpp
    src/ui_panels.cpp
)

target_link_libraries(mmep-desktop
    PRIVATE
        mmep-warnings
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        mmep::mod-codecs
        mmep::mesher
        mmep::export
        mmep::net
        mmep::render
        mmep-imgui
        SDL3::SDL3-static
        glm::glm
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)

if(WIN32)
    target_link_libraries(mmep-desktop PRIVATE psapi dbghelp)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(mmep-desktop PRIVATE ${CMAKE_DL_LIBS})
endif()

# Embed up-to-date short git commit hash at build time (only rewrites header when HEAD changes)
set(MMEP_VERSION_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(MMEP_VERSION_GEN_HDR "${MMEP_VERSION_GEN_DIR}/mmep_version_gen.hpp")
add_custom_target(mmep-version-header ALL
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
        "-DOUTPUT_HEADER=${MMEP_VERSION_GEN_HDR}"
        -P "${CMAKE_SOURCE_DIR}/cmake/GenerateVersionHeader.cmake"
    BYPRODUCTS "${MMEP_VERSION_GEN_HDR}"
    COMMENT "Updating build-time MMEP_GIT_COMMIT_HASH header"
    VERBATIM
)
# Ensure header exists at configure time too for first-pass dependency scanning
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
        "-DOUTPUT_HEADER=${MMEP_VERSION_GEN_HDR}"
        -P "${CMAKE_SOURCE_DIR}/cmake/GenerateVersionHeader.cmake"
)
add_dependencies(mmep-desktop mmep-version-header)

# Embed docs/MMEP_LUA_SKILL.md and docs/MODDING_API.md directly into mmep-desktop
# so standalone portable builds always provide built-in AI skill & API v2 docs (copy/save/open).
set(MMEP_EMBED_DOCS_HDR "${MMEP_VERSION_GEN_DIR}/mmep_embedded_docs_gen.hpp")
set(MMEP_LUA_SKILL_MD "${CMAKE_SOURCE_DIR}/docs/MMEP_LUA_SKILL.md")
set(MMEP_MODDING_API_MD "${CMAKE_SOURCE_DIR}/docs/MODDING_API.md")
add_custom_command(
    OUTPUT "${MMEP_EMBED_DOCS_HDR}"
    COMMAND "${CMAKE_COMMAND}"
        "-DLUA_SKILL_DOC=${MMEP_LUA_SKILL_MD}"
        "-DMODDING_API_DOC=${MMEP_MODDING_API_MD}"
        "-DOUTPUT_HEADER=${MMEP_EMBED_DOCS_HDR}"
        -P "${CMAKE_SOURCE_DIR}/cmake/GenerateEmbeddedDocsHeader.cmake"
    DEPENDS
        "${CMAKE_SOURCE_DIR}/cmake/GenerateEmbeddedDocsHeader.cmake"
        "${MMEP_LUA_SKILL_MD}"
        "${MMEP_MODDING_API_MD}"
    COMMENT "Generating embedded MMEP_LUA_SKILL.md and MODDING_API.md header"
    VERBATIM
)
add_custom_target(mmep-embedded-docs-header DEPENDS "${MMEP_EMBED_DOCS_HDR}")
if(NOT EXISTS "${MMEP_EMBED_DOCS_HDR}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DLUA_SKILL_DOC=${MMEP_LUA_SKILL_MD}"
            "-DMODDING_API_DOC=${MMEP_MODDING_API_MD}"
            "-DOUTPUT_HEADER=${MMEP_EMBED_DOCS_HDR}"
            -P "${CMAKE_SOURCE_DIR}/cmake/GenerateEmbeddedDocsHeader.cmake"
    )
endif()
add_dependencies(mmep-desktop mmep-embedded-docs-header)
target_include_directories(mmep-desktop PRIVATE "${MMEP_VERSION_GEN_DIR}")

if(MSVC)
    target_sources(mmep-desktop PRIVATE "${CMAKE_SOURCE_DIR}/cmake/mmep-win-utf8.manifest")
    # В Release-сборке запускаем mmep-desktop.exe как чистое GUI-приложение без консольного окна,
    # сохраняя стандартную точку входа main(argc, argv) для CLI-флагов (--backend, --world и т.д.).
    target_compile_options(mmep-desktop PRIVATE $<$<CONFIG:Release>:/Zi>)
    target_link_options(mmep-desktop PRIVATE
        $<$<CONFIG:Release>:/SUBSYSTEM:WINDOWS>
        $<$<CONFIG:Release>:/ENTRY:mainCRTStartup>
        $<$<CONFIG:Release>:/DEBUG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

if(WIN32)
    # Lightweight double-click Windows helper launchers (~15 KB each, no console window flash)
    # so users can switch GPU backends or enable Safe Mode / GPU Debug without typing CLI flags.
    function(mmep_add_win_launcher target_name launch_flag)
        add_executable(${target_name} WIN32
            src/win_launcher_stub.cpp
            "${CMAKE_SOURCE_DIR}/cmake/mmep-win-utf8.manifest"
        )
        target_compile_definitions(${target_name} PRIVATE
            UNICODE
            _UNICODE
            "MMEP_LAUNCH_FLAG=L\"${launch_flag}\""
        )
        target_link_libraries(${target_name} PRIVATE mmep-warnings user32)
        if(MSVC)
            target_link_options(${target_name} PRIVATE
                $<$<CONFIG:Release>:/OPT:REF>
                $<$<CONFIG:Release>:/OPT:ICF>
            )
        endif()
    endfunction()

    mmep_add_win_launcher(mmep-desktop-vulkan    "--backend=vulkan")
    mmep_add_win_launcher(mmep-desktop-d3d12     "--backend=d3d12")
    mmep_add_win_launcher(mmep-desktop-safe-mode "--safe-mode")
    mmep_add_win_launcher(mmep-desktop-gpu-debug "--gpu-debug")
endif()
