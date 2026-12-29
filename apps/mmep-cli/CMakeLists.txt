# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-cli-lib STATIC
    src/cmd_bench.cpp
    src/cmd_check_mods.cpp
    src/cmd_export.cpp
    src/cmd_gen_world.cpp
    src/cmd_inspect_mod.cpp
    src/cmd_inspect_world.cpp
    src/cmd_map.cpp
    src/cmd_schem.cpp
    src/cmd_modrinth.cpp
    src/cmd_versions.cpp
)
add_library(mmep::cli-lib ALIAS mmep-cli-lib)

target_include_directories(mmep-cli-lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(mmep-cli-lib
    PUBLIC
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        mmep::mod-codecs
        mmep::mesher
        mmep::export
        mmep::net
        mmep::render-math
        nlohmann_json::nlohmann_json
        spdlog::spdlog
    PRIVATE
        mmep-warnings
)

add_executable(mmep-cli
    src/main.cpp
)

target_link_libraries(mmep-cli
    PRIVATE
        mmep-warnings
        mmep::cli-lib
)

if(MSVC)
    target_sources(mmep-cli PRIVATE "${CMAKE_SOURCE_DIR}/cmake/mmep-win-utf8.manifest")
elseif(WIN32)
    target_sources(mmep-cli PRIVATE "${CMAKE_SOURCE_DIR}/cmake/mmep-win-utf8.rc")
endif()
