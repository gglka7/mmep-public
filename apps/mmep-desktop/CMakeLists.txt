# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

include(FetchContent)
find_package(glm CONFIG REQUIRED)

# Pure zlib SDL3 (video + Vulkan/D3D12/Metal GPU + native dialogs; no audio/gamepad bloat)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
set(SDL_JOYSTICK OFF CACHE BOOL "" FORCE)
set(SDL_HAPTIC OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
set(SDL_POWER OFF CACHE BOOL "" FORCE)
set(SDL_VULKAN ON CACHE BOOL "" FORCE)
set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)
set(SDL_X11_XSCRNSAVER OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    sdl3
    URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_Declare(
    dear_imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0-docking.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(sdl3 dear_imgui)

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
    src/ui_theme.hpp
    src/ui_theme.cpp
    src/app_state.hpp
    src/app_state.cpp
    src/ui_layout.hpp
    src/ui_layout.cpp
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
        mmep::mesher
        mmep::export
        mmep::net
        mmep-imgui
        SDL3::SDL3-static
        glm::glm
        spdlog::spdlog
)
