# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-mesher STATIC
    src/mesher_extras.hpp
    src/mesher_extras.cpp
    src/world_mesher.cpp
)
add_library(mmep::mesher ALIAS mmep-mesher)

target_include_directories(mmep-mesher
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-mesher
    PUBLIC
        mmep::world
        mmep::assets
        mmep::mod-codecs
    PRIVATE
        mmep-warnings
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
