# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_path(MMEP_STB_INCLUDE_DIR "stb_image.h" REQUIRED)
find_package(WebP CONFIG REQUIRED)

add_library(mmep-assets STATIC
    src/asset_vfs.cpp
    src/instance_scanner.cpp
    src/obj_loader.cpp
    src/block_model.cpp
    src/block_visuals.cpp
    src/mod_adapter.cpp
    src/texture_registry.cpp
    src/biome_colors.cpp
)
add_library(mmep::assets ALIAS mmep-assets)

target_include_directories(mmep-assets
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${MMEP_STB_INCLUDE_DIR}"
)

target_link_libraries(mmep-assets
    PUBLIC
        mmep::io
    PRIVATE
        mmep-warnings
        nlohmann_json::nlohmann_json
        spdlog::spdlog
        WebP::webpdecoder
)
