// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/block_visuals.hpp"

#include <algorithm>
#include <cmath>

namespace mmep::assets {
namespace {

std::string_view strip_namespace(std::string_view id) noexcept {
    if (const auto colon = id.find(':'); colon != std::string_view::npos) {
        return id.substr(colon + 1);
    }
    return id;
}

bool path_has_token(std::string_view path, std::string_view token) noexcept {
    if (path == token) return true;
    std::size_t pos = 0;
    while ((pos = path.find(token, pos)) != std::string_view::npos) {
        const bool left_ok = (pos == 0 || path[pos - 1] == '_' || path[pos - 1] == '/');
        const std::size_t end = pos + token.size();
        const bool right_ok = (end == path.size() || path[end] == '_' || path[end] == '/');
        if (left_ok && right_ok) {
            return true;
        }
        pos += 1;
    }
    return false;
}

} // namespace

BlockTintKind classify_block_tint(std::string_view block_id) noexcept {
    if (block_id == "minecraft:redstone_wire") {
        return BlockTintKind::RedstoneWire;
    }
    if (block_id == "minecraft:melon_stem" || block_id == "minecraft:pumpkin_stem") {
        return BlockTintKind::Stem;
    }
    if (block_id == "minecraft:attached_melon_stem" || block_id == "minecraft:attached_pumpkin_stem") {
        return BlockTintKind::AttachedStem;
    }
    if (block_id == "minecraft:spruce_leaves") {
        return BlockTintKind::SpruceFixed;
    }
    if (block_id == "minecraft:birch_leaves") {
        return BlockTintKind::BirchFixed;
    }
    if (block_id == "minecraft:lily_pad") {
        return BlockTintKind::LilyPadFixed;
    }
    if (block_id == "minecraft:leaf_litter") {
        return BlockTintKind::DryFoliage;
    }
    if (block_id == "minecraft:pink_petals" || block_id == "minecraft:wildflowers") {
        return BlockTintKind::FlowerbedStemOnly;
    }
    if (block_id == "minecraft:water" ||
        block_id == "minecraft:water_cauldron" ||
        block_id == "minecraft:bubble_column") {
        return BlockTintKind::Water;
    }
    if (block_id == "minecraft:oak_leaves" ||
        block_id == "minecraft:jungle_leaves" ||
        block_id == "minecraft:acacia_leaves" ||
        block_id == "minecraft:dark_oak_leaves" ||
        block_id == "minecraft:mangrove_leaves" ||
        block_id == "minecraft:vine") {
        return BlockTintKind::Foliage;
    }
    if (block_id == "minecraft:grass_block" ||
        block_id == "minecraft:grass" ||
        block_id == "minecraft:short_grass" ||
        block_id == "minecraft:tall_grass" ||
        block_id == "minecraft:fern" ||
        block_id == "minecraft:large_fern" ||
        block_id == "minecraft:potted_fern" ||
        block_id == "minecraft:sugar_cane" ||
        block_id == "minecraft:bush") {
        return BlockTintKind::Grass;
    }
    // Untinted vanilla blocks that still carry tintindex in JSON (stonecutter saw, cherry_leaves,
    // pale_oak_leaves, bamboo, cauldrons) stay white (untinted), matching Minecraft BlockColors.
    if (block_id.starts_with("minecraft:")) {
        return BlockTintKind::None;
    }
    // Heuristic for modded blocks that define tintindex in their JSON models.
    // Always inspect only the path component after `:` so mod namespaces like `vinery:*` or `waterframes:*`
    // do not falsely classify unrelated blocks.
    const std::string_view path = strip_namespace(block_id);
    if (path.find("spruce_hedge") != std::string_view::npos) {
        return BlockTintKind::SpruceFixed;
    }
    if (path.find("birch_hedge") != std::string_view::npos) {
        return BlockTintKind::BirchFixed;
    }
    if (path.find("lily_pad") != std::string_view::npos) {
        return BlockTintKind::LilyPadFixed;
    }
    if (path.find("leaves") != std::string_view::npos ||
        path_has_token(path, "vine") || path_has_token(path, "vines") ||
        path.find("hedge") != std::string_view::npos ||
        path.find("shrub") != std::string_view::npos ||
        path_has_token(path, "bush") ||
        path_has_token(path, "ivy") ||
        path.find("foliage") != std::string_view::npos ||
        path.find("leaf_litter") != std::string_view::npos) {
        return BlockTintKind::Foliage;
    }
    if (path.find("grass") != std::string_view::npos ||
        path.find("fern") != std::string_view::npos ||
        path.find("clover") != std::string_view::npos ||
        path.find("lawn") != std::string_view::npos ||
        path.find("moss") != std::string_view::npos ||
        path.find("duckweed") != std::string_view::npos ||
        path_has_token(path, "reed") || path_has_token(path, "reeds") ||
        path.find("cattail") != std::string_view::npos ||
        path.find("turf") != std::string_view::npos) {
        return BlockTintKind::Grass;
    }
    if (path_has_token(path, "water") || path.ends_with("_water") || path.starts_with("water_")) {
        return BlockTintKind::Water;
    }
    return BlockTintKind::None;
}

std::array<std::uint8_t, 4> redstone_power_tint(int power) noexcept {
    const int p = std::clamp(power, 0, 15);
    const float f = static_cast<float>(p) / 15.0f;
    const float r = f * 0.6f + ((p > 0) ? 0.4f : 0.3f);
    const float g = std::clamp(f * f * 0.7f - 0.5f, 0.0f, 1.0f);
    const float b = std::clamp(f * f * 0.6f - 0.7f, 0.0f, 1.0f);
    return {
        static_cast<std::uint8_t>(std::clamp(std::lround(r * 255.0f), 0L, 255L)),
        static_cast<std::uint8_t>(std::clamp(std::lround(g * 255.0f), 0L, 255L)),
        static_cast<std::uint8_t>(std::clamp(std::lround(b * 255.0f), 0L, 255L)),
        255
    };
}

std::array<std::uint8_t, 4> stem_age_tint(int age) noexcept {
    const int a = std::clamp(age, 0, 7);
    return {
        static_cast<std::uint8_t>(std::clamp(a * 32, 0, 255)),
        static_cast<std::uint8_t>(std::clamp(255 - a * 8, 0, 255)),
        static_cast<std::uint8_t>(std::clamp(a * 4, 0, 255)),
        255
    };
}

bool is_invisible_technical_block(std::string_view id) noexcept {
    return id == "minecraft:light" ||
           id == "minecraft:structure_void" ||
           id == "minecraft:barrier" ||
           id == "minecraft:moving_piston";
}

bool is_leaves_block_id(std::string_view id) noexcept {
    return strip_namespace(id).find("leaves") != std::string_view::npos;
}

bool is_plant_or_foliage_block(std::string_view id) noexcept {
    const std::string_view path = strip_namespace(id);
    if (path.find("leaves") != std::string_view::npos ||
        path.find("flower") != std::string_view::npos ||
        path.find("tulip") != std::string_view::npos ||
        path.find("sapling") != std::string_view::npos ||
        path.find("mushroom") != std::string_view::npos ||
        path.find("fern") != std::string_view::npos ||
        path_has_token(path, "vines") ||
        path.find("coral") != std::string_view::npos) {
        return true;
    }
    return id == "minecraft:grass" ||
           id == "minecraft:short_grass" ||
           id == "minecraft:tall_grass" ||
           id == "minecraft:vine" ||
           id == "minecraft:lily_pad" ||
           id == "minecraft:sugar_cane" ||
           id == "minecraft:dead_bush" ||
           id == "minecraft:dandelion" ||
           id == "minecraft:poppy" ||
           id == "minecraft:blue_orchid" ||
           id == "minecraft:allium" ||
           id == "minecraft:azure_bluet" ||
           id == "minecraft:oxeye_daisy" ||
           id == "minecraft:cornflower" ||
           id == "minecraft:lily_of_the_valley" ||
           id == "minecraft:sunflower" ||
           id == "minecraft:lilac" ||
           id == "minecraft:rose_bush" ||
           id == "minecraft:peony" ||
           id == "minecraft:seagrass" ||
           id == "minecraft:tall_seagrass" ||
           id == "minecraft:kelp" ||
           id == "minecraft:kelp_plant" ||
           id == "minecraft:bamboo" ||
           id == "minecraft:wheat" ||
           id == "minecraft:carrots" ||
           id == "minecraft:potatoes" ||
           id == "minecraft:beetroots" ||
           id == "minecraft:sweet_berry_bush" ||
           id == "minecraft:pink_petals" ||
           id == "minecraft:leaf_litter" ||
           id == "minecraft:wildflowers";
}

bool is_known_non_opaque_fallback(std::string_view id) noexcept {
    if (is_invisible_technical_block(id) || is_plant_or_foliage_block(id)) {
        return true;
    }
    const std::string_view path = strip_namespace(id);
    if (path.find("glass") != std::string_view::npos ||
        path_has_token(path, "ice") ||
        path.find("slab") != std::string_view::npos ||
        path.find("stairs") != std::string_view::npos ||
        path.find("fence") != std::string_view::npos ||
        path_has_token(path, "wall") ||
        path.find("door") != std::string_view::npos ||
        path_has_token(path, "gate") ||
        path_has_token(path, "bars") ||
        path_has_token(path, "rail") ||
        path.find("carpet") != std::string_view::npos ||
        path.find("torch") != std::string_view::npos ||
        path.find("lantern") != std::string_view::npos ||
        path_has_token(path, "sign") ||
        path.find("banner") != std::string_view::npos ||
        path.find("button") != std::string_view::npos ||
        path.find("pressure_plate") != std::string_view::npos ||
        path_has_token(path, "bed") ||
        path.find("chest") != std::string_view::npos ||
        path.find("golem_statue") != std::string_view::npos ||
        path.find("lightning_rod") != std::string_view::npos ||
        path.find("skull") != std::string_view::npos ||
        path_has_token(path, "head") ||
        path.find("candle") != std::string_view::npos ||
        path_has_token(path, "chain") ||
        path.find("anvil") != std::string_view::npos ||
        path.find("piston") != std::string_view::npos) {
        return true;
    }
    return id == "minecraft:water" ||
           id == "minecraft:snow" ||
           id == "minecraft:cobweb" ||
           id == "minecraft:ladder" ||
           id == "minecraft:lever" ||
           id == "minecraft:redstone_wire" ||
           id == "minecraft:repeater" ||
           id == "minecraft:comparator" ||
           id == "minecraft:hopper" ||
           id == "minecraft:cauldron" ||
           id == "minecraft:brewing_stand" ||
           id == "minecraft:enchanting_table" ||
           id == "minecraft:end_rod" ||
           id == "minecraft:fire" ||
           id == "minecraft:soul_fire" ||
           id == "minecraft:campfire" ||
           id == "minecraft:soul_campfire" ||
           id == "minecraft:spawner" ||
           id == "minecraft:slime_block" ||
           id == "minecraft:honey_block";
}

std::array<std::uint8_t, 4> procedural_fallback_block_color(
    std::string_view id,
    bool snowy,
    bool& out_use_biome_tint,
    BlockTintKind& out_tint) noexcept {
    out_use_biome_tint = false;
    out_tint = BlockTintKind::None;

    if (id == "minecraft:grass_block") {
        if (snowy) {
            return {236, 242, 246, 255};
        }
        out_use_biome_tint = true;
        out_tint = BlockTintKind::Grass;
        return {196, 196, 196, 255};
    }
    if (id == "minecraft:cherry_leaves") {
        return {224, 156, 178, 255};
    }
    if (id == "minecraft:pale_oak_leaves") {
        return {172, 176, 178, 255};
    }
    if (id.find("leaves") != std::string_view::npos) {
        const auto tk = classify_block_tint(id);
        if (tk != BlockTintKind::None) {
            out_use_biome_tint = true;
            out_tint = tk;
            return {172, 172, 172, 255};
        }
        return {104, 146, 72, 255};
    }
    if (id == "minecraft:grass" || id == "minecraft:short_grass" ||
        id == "minecraft:tall_grass" || id == "minecraft:fern") {
        out_use_biome_tint = true;
        out_tint = BlockTintKind::Grass;
        return {162, 162, 162, 255};
    }
    if (id == "minecraft:vine") {
        out_use_biome_tint = true;
        out_tint = BlockTintKind::Foliage;
        return {162, 162, 162, 255};
    }
    if (id == "minecraft:moss_block" || id == "minecraft:moss_carpet") return {92, 134, 58, 255};
    if (id.find("snow") != std::string_view::npos || id.find("quartz") != std::string_view::npos ||
        id.find("white_") != std::string_view::npos || id.find("calcite") != std::string_view::npos) {
        return {232, 236, 240, 255};
    }
    if (id.find("ice") != std::string_view::npos) return {146, 188, 236, 220};
    if (id.find("glass") != std::string_view::npos) return {198, 220, 238, 175};
    if (id.find("red_sand") != std::string_view::npos) return {190, 102, 46, 255};
    if (id.find("sandstone") != std::string_view::npos) return {214, 200, 152, 255};
    if (id.find("sand") != std::string_view::npos) return {218, 206, 156, 255};
    if (id.find("dirt") != std::string_view::npos || id.find("mud") != std::string_view::npos ||
        id.find("podzol") != std::string_view::npos || id.find("farmland") != std::string_view::npos ||
        id.find("mycelium") != std::string_view::npos) {
        return {136, 98, 68, 255};
    }
    if (id.find("deepslate") != std::string_view::npos || id.find("blackstone") != std::string_view::npos ||
        id.find("basalt") != std::string_view::npos) {
        return {78, 80, 88, 255};
    }
    if (id.find("bedrock") != std::string_view::npos || id.find("obsidian") != std::string_view::npos) {
        return {48, 46, 56, 255};
    }
    if (id.find("iron_ore") != std::string_view::npos || id.find("raw_iron") != std::string_view::npos) return {176, 154, 134, 255};
    if (id.find("gold_ore") != std::string_view::npos || id.find("gold_block") != std::string_view::npos) return {228, 192, 68, 255};
    if (id.find("diamond_") != std::string_view::npos) return {86, 212, 218, 255};
    if (id.find("emerald_") != std::string_view::npos) return {56, 198, 108, 255};
    if (id.find("lapis_") != std::string_view::npos) return {54, 96, 192, 255};
    if (id.find("redstone_") != std::string_view::npos) return {182, 48, 44, 255};
    if (id.find("copper") != std::string_view::npos) return {184, 114, 86, 255};
    if (id.find("coal_") != std::string_view::npos) return {64, 64, 68, 255};
    if (id.find("glowstone") != std::string_view::npos || id.find("shroomlight") != std::string_view::npos ||
        id.find("lantern") != std::string_view::npos || id.find("torch") != std::string_view::npos) {
        return {238, 206, 116, 255};
    }
    if (id.find("sea_lantern") != std::string_view::npos || id.find("prismarine") != std::string_view::npos) {
        return {114, 178, 166, 255};
    }
    if (id.find("birch") != std::string_view::npos) return {204, 194, 154, 255};
    if (id.find("spruce") != std::string_view::npos || id.find("dark_oak") != std::string_view::npos) return {102, 74, 48, 255};
    if (id.find("cherry") != std::string_view::npos) return {224, 156, 178, 255};
    if (id.find("mangrove") != std::string_view::npos || id.find("crimson") != std::string_view::npos) return {136, 62, 66, 255};
    if (id.find("warped") != std::string_view::npos) return {54, 134, 130, 255};
    if (id.find("oak") != std::string_view::npos || id.find("acacia") != std::string_view::npos ||
        id.find("jungle") != std::string_view::npos || id.find("planks") != std::string_view::npos ||
        id.find("log") != std::string_view::npos || id.find("wood") != std::string_view::npos ||
        id.find("bamboo") != std::string_view::npos) {
        return {154, 122, 82, 255};
    }
    if (id.find("netherrack") != std::string_view::npos || id.find("nether_brick") != std::string_view::npos) {
        return {116, 52, 52, 255};
    }
    if (id.find("stone_brick") != std::string_view::npos) {
        return {130, 132, 136, 255};
    }
    if (id.find("brick") != std::string_view::npos || id.find("terracotta") != std::string_view::npos ||
        id.find("granite") != std::string_view::npos) {
        return {156, 98, 82, 255};
    }
    if (id.find("end_stone") != std::string_view::npos) return {214, 212, 164, 255};
    if (id.find("clay") != std::string_view::npos) return {158, 166, 180, 255};
    if (id.find("stone") != std::string_view::npos || id.find("andesite") != std::string_view::npos ||
        id.find("diorite") != std::string_view::npos || id.find("cobble") != std::string_view::npos ||
        id.find("gravel") != std::string_view::npos || id.find("tuff") != std::string_view::npos) {
        return {130, 132, 136, 255};
    }
    if (id.find("red_") != std::string_view::npos) return {176, 62, 58, 255};
    if (id.find("blue_") != std::string_view::npos) return {66, 96, 178, 255};
    if (id.find("green_") != std::string_view::npos) return {86, 134, 64, 255};
    if (id.find("yellow_") != std::string_view::npos) return {218, 192, 68, 255};
    if (id.find("black_") != std::string_view::npos) return {46, 48, 54, 255};

    // Deterministic muted color for modded / unknown blocks
    std::uint32_t h = 2166136261U;
    for (unsigned char c : id) {
        h ^= c;
        h *= 16777619U;
    }
    return {
        static_cast<std::uint8_t>(110U + (h & 0x5FU)),
        static_cast<std::uint8_t>(110U + ((h >> 8) & 0x5FU)),
        static_cast<std::uint8_t>(110U + ((h >> 16) & 0x5FU)),
        255,
    };
}

} // namespace mmep::assets
