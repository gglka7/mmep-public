# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-world STATIC
    src/palette_codec.cpp
    src/legacy_flattening.cpp
    src/block_state.cpp
    src/brush_ops.cpp
    src/clipboard.cpp
    src/chunk_section.cpp
    src/chunk.cpp
    src/edit_layers.cpp
    src/region_file.cpp
    src/session_lock.cpp
    src/world_generator.cpp
    src/world_metadata.cpp
    src/world_session.cpp
)
add_library(mmep::world ALIAS mmep-world)

target_include_directories(mmep-world
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-world
    PUBLIC
        mmep::io
        mmep::nbt
    PRIVATE
        mmep-warnings
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
