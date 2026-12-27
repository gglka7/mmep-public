# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

if(TARGET SDL3::SDL3-static)
    return()
endif()

include(FetchContent)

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
if(UNIX AND NOT APPLE)
    # Portable Linux binary: load Wayland/X11/libdecor dynamically via dlopen (zero hard DT_NEEDED!)
    set(SDL_DEPS_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_WAYLAND ON CACHE BOOL "" FORCE)
    set(SDL_WAYLAND_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_WAYLAND_LIBDECOR ON CACHE BOOL "" FORCE)
    set(SDL_WAYLAND_LIBDECOR_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_X11 ON CACHE BOOL "" FORCE)
    set(SDL_X11_SHARED ON CACHE BOOL "" FORCE)
endif()

FetchContent_Declare(
    sdl3
    URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz
    URL_HASH SHA256=5cb56d4223a41283f3c2baf6f1263fba171692409ae405a50417a7c8e7e28deb
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(sdl3)
