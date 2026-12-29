# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-mod-codecs STATIC
    src/codec_geom_helpers.hpp
    src/ctm_helpers.hpp
    src/mod_codec_registry.cpp
    src/little_tiles_codec.cpp
    src/chisels_and_bits_codec.cpp
    src/yuushya_modelling_codec.cpp
    src/create_codec.cpp
    src/framed_blocks_codec.cpp
    src/domum_ornamentum_codec.cpp
    src/parametric_adapter_codec.cpp
    src/athena_ctm_codec.cpp
    src/connected_textures_codec.cpp
    src/lua_plugin_codec.cpp
)
add_library(mmep::mod-codecs ALIAS mmep-mod-codecs)

target_include_directories(mmep-mod-codecs
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-mod-codecs
    PUBLIC
        mmep::world
        mmep::assets
        mmep::nbt
    PRIVATE
        mmep-warnings
        mmep::lua54
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
