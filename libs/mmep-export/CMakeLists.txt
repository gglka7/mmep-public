# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_path(MMEP_STB_INCLUDE_DIR "stb_image_write.h" REQUIRED)

add_library(mmep-export STATIC
    src/png_encode.cpp
    src/texture_atlas_packer.cpp
    src/obj_exporter.cpp
    src/glb_exporter.cpp
    src/schem_exporter.cpp
    src/schem_importer.cpp
    src/structure_importer.cpp
)
add_library(mmep::export ALIAS mmep-export)

target_include_directories(mmep-export
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${MMEP_STB_INCLUDE_DIR}"
)

target_link_libraries(mmep-export
    PUBLIC
        mmep::mesher
        mmep::world
        mmep::assets
    PRIVATE
        mmep-warnings
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
