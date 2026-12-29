# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

cmake_minimum_required(VERSION 3.25)

project(MMEP
    VERSION 0.0.1
    DESCRIPTION "Standalone 3D world editor and mod-aware exporter for Minecraft: Java Edition"
    LANGUAGES C CXX
)

option(MMEP_BUILD_TESTS   "Build MMEP unit tests" ON)
option(MMEP_BUILD_DESKTOP "Build SDL3 + Dear ImGui desktop application" ON)
set(MMEP_LINK_JOBS "2" CACHE STRING "Max concurrent link jobs (Ninja job pool)")

if(CMAKE_GENERATOR MATCHES "Ninja")
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS
        mmep_link_pool=${MMEP_LINK_JOBS}
    )
    set(CMAKE_JOB_POOL_LINK mmep_link_pool)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(mmep-warnings INTERFACE)
if(MSVC)
    target_compile_options(mmep-warnings INTERFACE /W4 /permissive- /utf-8)
    target_compile_definitions(mmep-warnings INTERFACE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
else()
    target_compile_options(mmep-warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()

find_package(libdeflate CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

include(cmake/FetchLua.cmake)

add_subdirectory(libs/mmep-io)
add_subdirectory(libs/mmep-nbt)
add_subdirectory(libs/mmep-world)
add_subdirectory(libs/mmep-assets)
add_subdirectory(libs/mmep-mod-codecs)
add_subdirectory(libs/mmep-mesher)
add_subdirectory(libs/mmep-export)
add_subdirectory(libs/mmep-net)
add_subdirectory(apps/mmep-cli)

if(MMEP_BUILD_DESKTOP)
    include(cmake/FetchSdl3.cmake)
endif()

add_subdirectory(libs/mmep-render)

if(MMEP_BUILD_DESKTOP)
    add_subdirectory(apps/mmep-desktop)
endif()

if(MMEP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
