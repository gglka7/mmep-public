# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-assets STATIC
    src/asset_vfs.cpp
    src/instance_scanner.cpp
    src/obj_loader.cpp
    src/block_model.cpp
)
add_library(mmep::assets ALIAS mmep-assets)

target_include_directories(mmep-assets
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-assets
    PUBLIC
        mmep::io
    PRIVATE
        mmep-warnings
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
