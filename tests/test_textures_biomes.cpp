// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_visuals.hpp"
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

TEST_CASE("block_visuals single source of truth classifies tints, redstone, stems, and fallback colors", "[assets][visuals]") {
    using namespace mmep::assets;

    // 1. Vanilla tint classification (including 1.21.5+ dry foliage and untinted default guard)
    REQUIRE(classify_block_tint("minecraft:grass_block") == BlockTintKind::Grass);
    REQUIRE(classify_block_tint("minecraft:short_grass") == BlockTintKind::Grass);
    REQUIRE(classify_block_tint("minecraft:bush") == BlockTintKind::Grass);
    REQUIRE(classify_block_tint("minecraft:oak_leaves") == BlockTintKind::Foliage);
    REQUIRE(classify_block_tint("minecraft:spruce_leaves") == BlockTintKind::SpruceFixed);
    REQUIRE(classify_block_tint("minecraft:birch_leaves") == BlockTintKind::BirchFixed);
    REQUIRE(classify_block_tint("minecraft:cherry_leaves") == BlockTintKind::None);
    REQUIRE(classify_block_tint("minecraft:pale_oak_leaves") == BlockTintKind::None);
    REQUIRE(classify_block_tint("minecraft:azalea_leaves") == BlockTintKind::None);
    REQUIRE(classify_block_tint("minecraft:lily_pad") == BlockTintKind::LilyPadFixed);
    REQUIRE(classify_block_tint("minecraft:leaf_litter") == BlockTintKind::DryFoliage);
    REQUIRE(classify_block_tint("minecraft:pink_petals") == BlockTintKind::FlowerbedStemOnly);
    REQUIRE(classify_block_tint("minecraft:wildflowers") == BlockTintKind::FlowerbedStemOnly);
    REQUIRE(classify_block_tint("minecraft:water") == BlockTintKind::Water);
    REQUIRE(classify_block_tint("minecraft:water_cauldron") == BlockTintKind::Water);
    REQUIRE(classify_block_tint("minecraft:redstone_wire") == BlockTintKind::RedstoneWire);
    REQUIRE(classify_block_tint("minecraft:melon_stem") == BlockTintKind::Stem);
    REQUIRE(classify_block_tint("minecraft:attached_pumpkin_stem") == BlockTintKind::AttachedStem);
    REQUIRE(classify_block_tint("minecraft:stonecutter") == BlockTintKind::None);
    REQUIRE(classify_block_tint("minecraft:lightning_rod") == BlockTintKind::None);
    REQUIRE(classify_block_tint("examplemod:custom_block") == BlockTintKind::None);

    // 2. Redstone power 0..15 tint (authentic dark crimson -> bright red, never green!)
    const auto rs0 = redstone_power_tint(0);
    const auto rs15 = redstone_power_tint(15);
    REQUIRE(rs0[0] > rs0[1]);
    REQUIRE(rs0[1] == 0);
    REQUIRE(rs15[0] == 255);
    REQUIRE(rs15[1] < 64);
    REQUIRE(rs15[0] > rs0[0]);
    // Out-of-range clamp safety
    REQUIRE(redstone_power_tint(-5) == rs0);
    REQUIRE(redstone_power_tint(99) == rs15);

    // 3. Stem age tint 0..7 (green -> yellowish-orange)
    const auto st0 = stem_age_tint(0);
    const auto st7 = stem_age_tint(7);
    REQUIRE(st0[1] > st0[0]);
    REQUIRE(st7[0] > st7[1]);
    REQUIRE(stem_age_tint(-1) == st0);
    REQUIRE(stem_age_tint(20) == st7);

    // 4. Shared classification helpers
    REQUIRE(is_invisible_technical_block("minecraft:barrier"));
    REQUIRE(is_invisible_technical_block("minecraft:light"));
    REQUIRE_FALSE(is_invisible_technical_block("minecraft:stone"));
    REQUIRE(is_leaves_block_id("minecraft:oak_leaves"));
    REQUIRE(is_leaves_block_id("biomesoplenty:maple_leaves"));
    REQUIRE_FALSE(is_leaves_block_id("minecraft:leaf_litter"));
    REQUIRE(is_plant_or_foliage_block("minecraft:oak_leaves"));
    REQUIRE(is_plant_or_foliage_block("minecraft:poppy"));
    REQUIRE(is_known_non_opaque_fallback("minecraft:water"));
    REQUIRE(is_known_non_opaque_fallback("minecraft:glass"));
    REQUIRE(is_known_non_opaque_fallback("minecraft:oak_slab"));
    REQUIRE(is_known_non_opaque_fallback("minecraft:oak_fence"));
    REQUIRE(is_known_non_opaque_fallback("minecraft:cobweb"));
    REQUIRE_FALSE(is_known_non_opaque_fallback("minecraft:stone"));

    // 5. Procedural fallback colors (snowy grass, cherry leaves, deterministic modded block)
    bool use_biome = false;
    BlockTintKind tint = BlockTintKind::None;
    const auto grass_c = procedural_fallback_block_color("minecraft:grass_block", false, use_biome, tint);
    REQUIRE(use_biome);
    REQUIRE(tint == BlockTintKind::Grass);
    REQUIRE(grass_c[3] == 255);

    const auto snowy_c = procedural_fallback_block_color("minecraft:grass_block", true, use_biome, tint);
    REQUIRE_FALSE(use_biome);
    REQUIRE(tint == BlockTintKind::None);
    REQUIRE(snowy_c[0] >= 230);
    REQUIRE(snowy_c[1] >= 230);
    REQUIRE(snowy_c[2] >= 230);

    const auto cherry_c = procedural_fallback_block_color("minecraft:cherry_leaves", false, use_biome, tint);
    REQUIRE_FALSE(use_biome);
    REQUIRE(cherry_c[0] > cherry_c[1]); // pink petals, not green

    const auto mod_c1 = procedural_fallback_block_color("examplemod:custom_brick", false, use_biome, tint);
    const auto mod_c2 = procedural_fallback_block_color("examplemod:custom_brick", false, use_biome, tint);
    REQUIRE(mod_c1 == mod_c2);
    REQUIRE(mod_c1[3] == 255);
}
