# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_executable(mmep-cli
    src/main.cpp
    src/cmd_bench.cpp
    src/cmd_export.cpp
    src/cmd_gen_world.cpp
    src/cmd_map.cpp
    src/cmd_schem.cpp
    src/cmd_modrinth.cpp
    src/cmd_versions.cpp
)

target_link_libraries(mmep-cli
    PRIVATE
        mmep-warnings
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        mmep::mesher
        mmep::export
        mmep::net
        mmep::render-math
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)

if(MSVC)
    target_sources(mmep-cli PRIVATE "${CMAKE_SOURCE_DIR}/cmake/mmep-win-utf8.manifest")
endif()
