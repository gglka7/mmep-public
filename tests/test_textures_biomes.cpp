// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> make_png(int w, int h, const std::vector<std::uint8_t>& rgba) {
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    const int ok = stbi_write_png_to_func(cb, &out, w, h, 4, rgba.data(), w * 4);
    REQUIRE(ok != 0);
    return out;
}

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

} // namespace

TEST_CASE("TextureRegistry classifies Opaque/Cutout/Translucent and crops .mcmeta animations", "[assets][texture]") {
    using namespace mmep::assets;

    // 1. Opaque 2x2 solid red
    std::vector<std::uint8_t> opaque_px = {
        200, 100, 50, 255,  200, 100, 50, 255,
        200, 100, 50, 255,  200, 100, 50, 255
    };
    // 2. Cutout 2x2 (alpha 0 + 255)
    std::vector<std::uint8_t> cutout_px = {
        0, 255, 0, 255,  0, 0, 0, 0,
        0, 0, 0, 0,      0, 255, 0, 255
    };
    // 3. Translucent 2x2 (alpha 128)
    std::vector<std::uint8_t> trans_px = {
        30, 144, 255, 128,  30, 144, 255, 128,
        30, 144, 255, 128,  30, 144, 255, 128
    };
    // 4. Animated strip 4x16 (4 frames of 4x4)
    std::vector<std::uint8_t> anim_px(4 * 16 * 4, 255);

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/brick.png", make_png(2, 2, opaque_px)},
        {"assets/minecraft/textures/block/leaves.png", make_png(2, 2, cutout_px)},
        {"assets/minecraft/textures/block/water.png", make_png(2, 2, trans_px)},
        {"assets/yuushya/textures/block/neon.png", make_png(4, 16, anim_px)},
        {"assets/yuushya/textures/block/neon.png.mcmeta", to_bytes(R"({"animation":{"frametime":3,"interpolate":true}})")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"pack", "Pack", SourceLayer::Mod, {}, true, 0}, zip.value()).ok());
    TextureRegistry reg(vfs);

    auto t_opaque = reg.load_texture("minecraft:block/brick");
    REQUIRE(t_opaque.ok());
    REQUIRE(t_opaque.value()->alpha_class == AlphaClass::Opaque);
    REQUIRE(t_opaque.value()->average_rgba[0] == 200);

    auto t_cutout = reg.load_texture("minecraft:block/leaves");
    REQUIRE(t_cutout.ok());
    REQUIRE(t_cutout.value()->alpha_class == AlphaClass::Cutout);

    auto t_trans = reg.load_texture("minecraft:block/water");
    REQUIRE(t_trans.ok());
    REQUIRE(t_trans.value()->alpha_class == AlphaClass::Translucent);

    auto t_anim = reg.load_texture("yuushya:block/neon");
    REQUIRE(t_anim.ok());
    REQUIRE(t_anim.value()->animation.animated);
    REQUIRE(t_anim.value()->animation.frame_count == 4);
    REQUIRE(t_anim.value()->animation.frame_time == 3);
    REQUIRE(t_anim.value()->frame_width == 4);
    REQUIRE(t_anim.value()->frame_height == 4);
    REQUIRE(t_anim.value()->rgba_first_frame.size() == 4 * 4 * 4);
}

TEST_CASE("BiomeColorRegistry samples colormaps and parses modded biome JSON", "[assets][biome]") {
    using namespace mmep::assets;

    // 4x4 uniform grass colormap filled with RGB(100, 200, 60)
    std::vector<std::uint8_t> cmap_px;
    for (int i = 0; i < 16; ++i) {
        cmap_px.insert(cmap_px.end(), {100, 200, 60, 255});
    }

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/colormap/grass.png", make_png(4, 4, cmap_px)},
        {"assets/minecraft/textures/colormap/foliage.png", make_png(4, 4, cmap_px)},
        {"data/examplemod/worldgen/biome/neon_grove.json", to_bytes(R"({
            "temperature": 0.5,
            "downfall": 0.5,
            "effects": {
                "grass_color": "#12AB34",
                "foliage_color": 1118481,
                "water_color": 2236962
            }
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"pack", "Pack", SourceLayer::Mod, {}, true, 0}, zip.value()).ok());
    BiomeColorRegistry biomes(vfs);

    const auto plains = biomes.get_colors("minecraft:plains");
    REQUIRE(plains.grass == RgbColor{100, 200, 60});

    const auto dark = biomes.get_colors("minecraft:dark_forest");
    REQUIRE(dark.grass != plains.grass); // dark_forest modifier applied

    const auto modded = biomes.get_colors("examplemod:neon_grove");
    REQUIRE(modded.grass == RgbColor{0x12, 0xAB, 0x34});
    REQUIRE(modded.foliage == RgbColor{0x11, 0x11, 0x11});
    REQUIRE(modded.water == RgbColor{0x22, 0x22, 0x22});
}

TEST_CASE("Unicode / Cyrillic paths work cleanly across ZipArchive, AssetVfs, and AssetProfile", "[io][assets][unicode]") {
    using namespace mmep::assets;

    const auto tmp_dir = std::filesystem::temp_directory_path() /
                         mmep::io::path_from_utf8("mmep_тест_карта_№1");
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    const auto jar_path = tmp_dir / mmep::io::path_from_utf8("Мод_Город_2026.jar");
    auto zip_bytes = mmep::io::create_zip_in_memory({
        {"assets/mod/lang/ru_ru.json", to_bytes(R"({"block.mod.brick":"Кирпич города"})")}
    });
    REQUIRE(zip_bytes.ok());

    {
        std::ofstream out(jar_path, std::ios::binary | std::ios::trunc);
        out.write(
            reinterpret_cast<const char*>(zip_bytes.value().data()),
            static_cast<std::streamsize>(zip_bytes.value().size()));
    }

    AssetProfile prof;
    prof.minecraft_version = "1.20.1";
    prof.mods.push_back(SourceDescriptor{"mod_ru", "Мод Город", SourceLayer::Mod, jar_path, true, 0});

    auto json_res = serialize_asset_profile(prof);
    REQUIRE(json_res.ok());
    auto parsed_res = parse_asset_profile(json_res.value());
    REQUIRE(parsed_res.ok());

    AssetVfs vfs;
    REQUIRE(apply_profile_to_vfs(parsed_res.value(), vfs).ok());
    auto lang = vfs.read_string("assets/mod/lang/ru_ru.json");
    REQUIRE(lang.ok());
    REQUIRE(lang.value().find("Кирпич города") != std::string::npos);

    std::filesystem::remove_all(tmp_dir, ec);
}
