// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/legacy_flattening.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <string>

namespace mmep::world {
namespace {

constexpr std::array<std::string_view, 16> kColorNames = {
    "white", "orange", "magenta", "light_blue",
    "yellow", "lime", "pink", "gray",
    "light_gray", "cyan", "purple", "blue",
    "brown", "green", "red", "black"
};

constexpr std::array<std::string_view, 6> kWoodNames = {
    "oak", "spruce", "birch", "jungle", "acacia", "dark_oak"
};

BlockState make_state(std::string id) {
    BlockState st;
    st.id = std::move(id);
    return st;
}

BlockState make_state(std::string id, std::string k1, std::string v1) {
    BlockState st;
    st.id = std::move(id);
    st.properties.emplace(std::move(k1), std::move(v1));
    return st;
}

BlockState make_state(std::string id, std::string k1, std::string v1, std::string k2, std::string v2) {
    BlockState st;
    st.id = std::move(id);
    st.properties.emplace(std::move(k1), std::move(v1));
    st.properties.emplace(std::move(k2), std::move(v2));
    return st;
}

BlockState make_colored(std::string_view suffix, std::uint8_t meta) {
    return make_state("minecraft:" + std::string(kColorNames[meta & 0x0FU]) + std::string(suffix));
}

std::string_view stairs_facing(std::uint8_t meta) noexcept {
    switch (meta & 0x03U) {
        case 0: return "east";
        case 1: return "west";
        case 2: return "south";
        default: return "north";
    }
}

std::uint8_t stairs_meta_from_state(const BlockState& st) noexcept {
    std::uint8_t m = 0;
    if (auto it = st.properties.find("facing"); it != st.properties.end()) {
        if (it->second == "west") m = 1;
        else if (it->second == "south") m = 2;
        else if (it->second == "north") m = 3;
    }
    if (auto it = st.properties.find("half"); it != st.properties.end() && it->second == "top") {
        m |= 4U;
    }
    return m;
}

BlockState make_stairs(std::string id, std::uint8_t meta) {
    return make_state(
        std::move(id),
        "facing", std::string(stairs_facing(meta)),
        "half", (meta & 0x04U) ? "top" : "bottom");
}

std::string_view horizontal_facing_2345(std::uint8_t meta) noexcept {
    switch (meta & 0x07U) {
        case 2: return "north";
        case 3: return "south";
        case 4: return "west";
        case 5: return "east";
        default: return "north";
    }
}

std::uint8_t facing_to_2345(std::string_view f) noexcept {
    if (f == "south") return 3;
    if (f == "west") return 4;
    if (f == "east") return 5;
    return 2;
}

std::string_view six_facing(std::uint8_t meta) noexcept {
    switch (meta & 0x07U) {
        case 0: return "down";
        case 1: return "up";
        case 2: return "north";
        case 3: return "south";
        case 4: return "west";
        case 5: return "east";
        default: return "north";
    }
}

std::uint8_t six_facing_to_meta(std::string_view f) noexcept {
    if (f == "down") return 0;
    if (f == "up") return 1;
    if (f == "south") return 3;
    if (f == "west") return 4;
    if (f == "east") return 5;
    return 2;
}

std::string_view swne_facing(std::uint8_t meta) noexcept {
    switch (meta & 0x03U) {
        case 0: return "south";
        case 1: return "west";
        case 2: return "north";
        default: return "east";
    }
}

std::uint8_t swne_to_meta(std::string_view f) noexcept {
    if (f == "west") return 1;
    if (f == "north") return 2;
    if (f == "east") return 3;
    return 0;
}

std::string_view log_axis(std::uint8_t meta) noexcept {
    switch ((meta >> 2U) & 0x03U) {
        case 1: return "x";
        case 2: return "z";
        default: return "y";
    }
}

std::uint8_t axis_to_log_bits(const BlockState& st) noexcept {
    if (auto it = st.properties.find("axis"); it != st.properties.end()) {
        if (it->second == "x") return 4U;
        if (it->second == "z") return 8U;
    }
    return 0U;
}

BlockState make_door(std::string id, std::uint8_t meta) {
    BlockState st = make_state(std::move(id));
    if (meta & 0x08U) {
        st.properties.emplace("half", "upper");
        st.properties.emplace("hinge", (meta & 0x01U) ? "right" : "left");
        st.properties.emplace("facing", "north");
        st.properties.emplace("open", "false");
    } else {
        st.properties.emplace("half", "lower");
        static constexpr std::array<std::string_view, 4> kDoorFacing = {"east", "south", "west", "north"};
        st.properties.emplace("facing", std::string(kDoorFacing[meta & 0x03U]));
        st.properties.emplace("open", (meta & 0x04U) ? "true" : "false");
        st.properties.emplace("hinge", "left");
    }
    return st;
}

std::uint8_t door_meta_from_state(const BlockState& st) noexcept {
    if (auto it = st.properties.find("half"); it != st.properties.end() && it->second == "upper") {
        std::uint8_t m = 0x08U;
        if (auto hit = st.properties.find("hinge"); hit != st.properties.end() && hit->second == "right") {
            m |= 0x01U;
        }
        return m;
    }
    std::uint8_t m = 0U;
    if (auto fit = st.properties.find("facing"); fit != st.properties.end()) {
        if (fit->second == "south") m = 1U;
        else if (fit->second == "west") m = 2U;
        else if (fit->second == "north") m = 3U;
    }
    if (auto oit = st.properties.find("open"); oit != st.properties.end() && oit->second == "true") {
        m |= 0x04U;
    }
    return m;
}

BlockState make_trapdoor(std::string id, std::uint8_t meta) {
    static constexpr std::array<std::string_view, 4> kTrapFacing = {"north", "south", "west", "east"};
    BlockState st = make_state(std::move(id));
    st.properties.emplace("facing", std::string(kTrapFacing[meta & 0x03U]));
    st.properties.emplace("open", (meta & 0x04U) ? "true" : "false");
    st.properties.emplace("half", (meta & 0x08U) ? "top" : "bottom");
    return st;
}

BlockState make_torch(std::string floor_id, std::string wall_id, std::uint8_t meta,
                      std::optional<std::string> lit_val = std::nullopt) {
    BlockState st;
    switch (meta & 0x07U) {
        case 1: st = make_state(std::move(wall_id), "facing", "east"); break;
        case 2: st = make_state(std::move(wall_id), "facing", "west"); break;
        case 3: st = make_state(std::move(wall_id), "facing", "south"); break;
        case 4: st = make_state(std::move(wall_id), "facing", "north"); break;
        default: st = make_state(std::move(floor_id)); break;
    }
    if (lit_val.has_value()) {
        st.properties.emplace("lit", std::move(*lit_val));
    }
    return st;
}

std::string_view rail_shape_from_meta(std::uint8_t m, bool allow_curves) noexcept {
    const std::uint8_t k = allow_curves ? (m & 0x0FU) : (m & 0x07U);
    switch (k) {
        case 1: return "east_west";
        case 2: return "ascending_east";
        case 3: return "ascending_west";
        case 4: return "ascending_north";
        case 5: return "ascending_south";
        case 6: return allow_curves ? "south_east" : "north_south";
        case 7: return allow_curves ? "south_west" : "north_south";
        case 8: return allow_curves ? "north_west" : "north_south";
        case 9: return allow_curves ? "north_east" : "north_south";
        default: return "north_south";
    }
}

std::uint8_t rail_shape_to_meta(const BlockState& st, bool allow_curves) noexcept {
    auto it = st.properties.find("shape");
    if (it == st.properties.end()) return 0;
    const std::string_view s = it->second;
    if (s == "east_west") return 1;
    if (s == "ascending_east") return 2;
    if (s == "ascending_west") return 3;
    if (s == "ascending_north") return 4;
    if (s == "ascending_south") return 5;
    if (allow_curves) {
        if (s == "south_east") return 6;
        if (s == "south_west") return 7;
        if (s == "north_west") return 8;
        if (s == "north_east") return 9;
    }
    return 0;
}

BlockState make_lever(std::uint8_t meta) {
    BlockState st = make_state("minecraft:lever");
    st.properties.emplace("powered", (meta & 0x08U) ? "true" : "false");
    switch (meta & 0x07U) {
        case 0: st.properties.emplace("face", "ceiling"); st.properties.emplace("facing", "east"); break;
        case 1: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "east"); break;
        case 2: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "west"); break;
        case 3: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "south"); break;
        case 4: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "north"); break;
        case 5: st.properties.emplace("face", "floor");   st.properties.emplace("facing", "south"); break;
        case 6: st.properties.emplace("face", "floor");   st.properties.emplace("facing", "east"); break;
        case 7: st.properties.emplace("face", "ceiling"); st.properties.emplace("facing", "south"); break;
        default: st.properties.emplace("face", "floor");  st.properties.emplace("facing", "north"); break;
    }
    return st;
}

std::uint8_t lever_meta_from_state(const BlockState& st) noexcept {
    std::uint8_t m = 5;
    auto fit = st.properties.find("face");
    auto dir = st.properties.find("facing");
    const std::string_view face = (fit != st.properties.end()) ? std::string_view(fit->second) : "floor";
    const std::string_view facing = (dir != st.properties.end()) ? std::string_view(dir->second) : "south";
    if (face == "ceiling") {
        m = (facing == "east" || facing == "west") ? 0 : 7;
    } else if (face == "floor") {
        m = (facing == "east" || facing == "west") ? 6 : 5;
    } else { // wall
        if (facing == "east") m = 1;
        else if (facing == "west") m = 2;
        else if (facing == "south") m = 3;
        else m = 4;
    }
    if (auto pit = st.properties.find("powered"); pit != st.properties.end() && pit->second == "true") {
        m |= 0x08U;
    }
    return m;
}

BlockState make_button(std::string id, std::uint8_t meta) {
    BlockState st = make_state(std::move(id));
    st.properties.emplace("powered", (meta & 0x08U) ? "true" : "false");
    switch (meta & 0x07U) {
        case 0: st.properties.emplace("face", "ceiling"); st.properties.emplace("facing", "north"); break;
        case 1: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "east"); break;
        case 2: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "west"); break;
        case 3: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "south"); break;
        case 4: st.properties.emplace("face", "wall");    st.properties.emplace("facing", "north"); break;
        default: st.properties.emplace("face", "floor");  st.properties.emplace("facing", "north"); break;
    }
    return st;
}

std::uint8_t button_meta_from_state(const BlockState& st) noexcept {
    std::uint8_t m = 5;
    auto fit = st.properties.find("face");
    auto dir = st.properties.find("facing");
    const std::string_view face = (fit != st.properties.end()) ? std::string_view(fit->second) : "floor";
    const std::string_view facing = (dir != st.properties.end()) ? std::string_view(dir->second) : "north";
    if (face == "ceiling") {
        m = 0;
    } else if (face == "floor") {
        m = 5;
    } else {
        if (facing == "east") m = 1;
        else if (facing == "west") m = 2;
        else if (facing == "south") m = 3;
        else m = 4;
    }
    if (auto pit = st.properties.find("powered"); pit != st.properties.end() && pit->second == "true") {
        m |= 0x08U;
    }
    return m;
}

BlockState make_stone_slab(std::uint8_t meta, bool is_double) {
    static constexpr std::array<std::string_view, 8> kSlabs = {
        "minecraft:smooth_stone_slab",
        "minecraft:sandstone_slab",
        "minecraft:petrified_oak_slab",
        "minecraft:cobblestone_slab",
        "minecraft:brick_slab",
        "minecraft:stone_brick_slab",
        "minecraft:nether_brick_slab",
        "minecraft:quartz_slab"
    };
    const std::uint8_t kind = meta & 0x07U;
    if (is_double && (meta & 0x08U) && kind == 0) {
        return make_state("minecraft:smooth_stone");
    }
    if (is_double && (meta & 0x08U) && kind == 1) {
        return make_state("minecraft:smooth_sandstone");
    }
    if (is_double && (meta & 0x08U) && kind == 7) {
        return make_state("minecraft:smooth_quartz");
    }
    return make_state(
        std::string(kSlabs[kind]),
        "type", is_double ? "double" : ((meta & 0x08U) ? "top" : "bottom"));
}

int color_index_from_prefix(std::string_view id, std::string_view suffix) noexcept {
    if (!id.starts_with("minecraft:") || !id.ends_with(suffix)) return -1;
    const std::string_view mid = id.substr(10, id.size() - 10 - suffix.size());
    for (int i = 0; i < 16; ++i) {
        if (kColorNames[static_cast<std::size_t>(i)] == mid) return i;
    }
    return -1;
}

int parse_prop_int(const BlockState& st, std::string_view key, int fallback) noexcept {
    auto it = st.properties.find(std::string(key));
    if (it == st.properties.end()) return fallback;
    int v = fallback;
    const auto res = std::from_chars(it->second.data(), it->second.data() + it->second.size(), v);
    return (res.ec == std::errc{}) ? v : fallback;
}

struct LegacyBiomeEntry {
    std::int32_t id;
    std::string_view name;
};

constexpr std::array<LegacyBiomeEntry, 79> kLegacyBiomes = {{
    {0, "minecraft:ocean"},
    {1, "minecraft:plains"},
    {2, "minecraft:desert"},
    {3, "minecraft:windswept_hills"},
    {4, "minecraft:forest"},
    {5, "minecraft:taiga"},
    {6, "minecraft:swamp"},
    {7, "minecraft:river"},
    {8, "minecraft:nether_wastes"},
    {9, "minecraft:the_end"},
    {10, "minecraft:frozen_ocean"},
    {11, "minecraft:frozen_river"},
    {12, "minecraft:snowy_plains"},
    {13, "minecraft:snowy_plains"},
    {14, "minecraft:mushroom_fields"},
    {15, "minecraft:mushroom_fields"},
    {16, "minecraft:beach"},
    {17, "minecraft:desert"},
    {18, "minecraft:forest"},
    {19, "minecraft:taiga"},
    {20, "minecraft:windswept_hills"},
    {21, "minecraft:jungle"},
    {22, "minecraft:jungle"},
    {23, "minecraft:sparse_jungle"},
    {24, "minecraft:deep_ocean"},
    {25, "minecraft:stony_shore"},
    {26, "minecraft:snowy_beach"},
    {27, "minecraft:birch_forest"},
    {28, "minecraft:birch_forest"},
    {29, "minecraft:dark_forest"},
    {30, "minecraft:snowy_taiga"},
    {31, "minecraft:snowy_taiga"},
    {32, "minecraft:old_growth_pine_taiga"},
    {33, "minecraft:old_growth_pine_taiga"},
    {34, "minecraft:windswept_forest"},
    {35, "minecraft:savanna"},
    {36, "minecraft:savanna_plateau"},
    {37, "minecraft:badlands"},
    {38, "minecraft:wooded_badlands"},
    {39, "minecraft:badlands"},
    {40, "minecraft:small_end_islands"},
    {41, "minecraft:end_midlands"},
    {42, "minecraft:end_highlands"},
    {43, "minecraft:end_barrens"},
    {44, "minecraft:warm_ocean"},
    {45, "minecraft:lukewarm_ocean"},
    {46, "minecraft:cold_ocean"},
    {47, "minecraft:deep_lukewarm_ocean"},
    {48, "minecraft:deep_cold_ocean"},
    {49, "minecraft:deep_frozen_ocean"},
    {50, "minecraft:deep_frozen_ocean"},
    {127, "minecraft:the_void"},
    {129, "minecraft:sunflower_plains"},
    {130, "minecraft:desert"},
    {131, "minecraft:windswept_gravelly_hills"},
    {132, "minecraft:flower_forest"},
    {133, "minecraft:taiga"},
    {134, "minecraft:swamp"},
    {140, "minecraft:ice_spikes"},
    {149, "minecraft:jungle"},
    {151, "minecraft:sparse_jungle"},
    {155, "minecraft:old_growth_birch_forest"},
    {156, "minecraft:old_growth_birch_forest"},
    {157, "minecraft:dark_forest"},
    {158, "minecraft:snowy_taiga"},
    {160, "minecraft:old_growth_spruce_taiga"},
    {161, "minecraft:old_growth_spruce_taiga"},
    {162, "minecraft:windswept_gravelly_hills"},
    {163, "minecraft:windswept_savanna"},
    {164, "minecraft:windswept_savanna"},
    {165, "minecraft:eroded_badlands"},
    {166, "minecraft:wooded_badlands"},
    {167, "minecraft:badlands"},
    {168, "minecraft:bamboo_jungle"},
    {169, "minecraft:bamboo_jungle"},
    {170, "minecraft:soul_sand_valley"},
    {171, "minecraft:crimson_forest"},
    {172, "minecraft:warped_forest"},
    {173, "minecraft:basalt_deltas"},
}};

} // namespace

BlockState legacy_block_to_modern(std::uint16_t block_id, std::uint8_t raw_meta) {
    const std::uint8_t m = raw_meta & 0x0FU;
    switch (block_id) {
        case 0: return make_state("minecraft:air");
        case 1: {
            static constexpr std::array<std::string_view, 7> kStones = {
                "minecraft:stone", "minecraft:granite", "minecraft:polished_granite",
                "minecraft:diorite", "minecraft:polished_diorite", "minecraft:andesite",
                "minecraft:polished_andesite"
            };
            return make_state(std::string(m < kStones.size() ? kStones[m] : kStones[0]));
        }
        case 2: return make_state("minecraft:grass_block");
        case 3:
            if (m == 1) return make_state("minecraft:coarse_dirt");
            if (m == 2) return make_state("minecraft:podzol");
            return make_state("minecraft:dirt");
        case 4: return make_state("minecraft:cobblestone");
        case 5: return make_state("minecraft:" + std::string(kWoodNames[m < 6 ? m : 0]) + "_planks");
        case 6: return make_state("minecraft:" + std::string(kWoodNames[(m & 0x07U) < 6 ? (m & 0x07U) : 0]) + "_sapling",
                                  "stage", (m & 0x08U) ? "1" : "0");
        case 7: return make_state("minecraft:bedrock");
        case 8:
        case 9: return make_state("minecraft:water", "level", std::to_string(m));
        case 10:
        case 11: return make_state("minecraft:lava", "level", std::to_string(m));
        case 12: return make_state(m == 1 ? "minecraft:red_sand" : "minecraft:sand");
        case 13: return make_state("minecraft:gravel");
        case 14: return make_state("minecraft:gold_ore");
        case 15: return make_state("minecraft:iron_ore");
        case 16: return make_state("minecraft:coal_ore");
        case 17: {
            const std::string_view w = kWoodNames[m & 0x03U];
            if ((m & 0x0CU) == 0x0CU) return make_state("minecraft:" + std::string(w) + "_wood", "axis", "y");
            return make_state("minecraft:" + std::string(w) + "_log", "axis", std::string(log_axis(m)));
        }
        case 18: {
            const std::string_view w = kWoodNames[m & 0x03U];
            return make_state("minecraft:" + std::string(w) + "_leaves", "persistent", (m & 0x04U) ? "true" : "false");
        }
        case 19: return make_state(m == 1 ? "minecraft:wet_sponge" : "minecraft:sponge");
        case 20: return make_state("minecraft:glass");
        case 21: return make_state("minecraft:lapis_ore");
        case 22: return make_state("minecraft:lapis_block");
        case 23: return make_state("minecraft:dispenser", "facing", std::string(six_facing(m)));
        case 24:
            if (m == 1) return make_state("minecraft:chiseled_sandstone");
            if (m == 2) return make_state("minecraft:cut_sandstone");
            return make_state("minecraft:sandstone");
        case 25: return make_state("minecraft:note_block");
        case 26: return make_state("minecraft:red_bed", "facing", std::string(swne_facing(m)),
                                   "part", (m & 0x08U) ? "head" : "foot");
        case 27: return make_state("minecraft:powered_rail",
                                   "shape", std::string(rail_shape_from_meta(m, false)),
                                   "powered", (m & 0x08U) ? "true" : "false");
        case 28: return make_state("minecraft:detector_rail",
                                   "shape", std::string(rail_shape_from_meta(m, false)),
                                   "powered", (m & 0x08U) ? "true" : "false");
        case 29: return make_state("minecraft:sticky_piston", "facing", std::string(six_facing(m)),
                                   "extended", (m & 0x08U) ? "true" : "false");
        case 30: return make_state("minecraft:cobweb");
        case 31:
            if (m == 0) return make_state("minecraft:dead_bush");
            if (m == 2) return make_state("minecraft:fern");
            return make_state("minecraft:short_grass");
        case 32: return make_state("minecraft:dead_bush");
        case 33: return make_state("minecraft:piston", "facing", std::string(six_facing(m)),
                                   "extended", (m & 0x08U) ? "true" : "false");
        case 34: return make_state("minecraft:piston_head", "facing", std::string(six_facing(m)),
                                   "type", (m & 0x08U) ? "sticky" : "normal");
        case 35: return make_colored("_wool", m);
        case 36: return make_state("minecraft:moving_piston");
        case 37: return make_state("minecraft:dandelion");
        case 38: {
            static constexpr std::array<std::string_view, 9> kFlowers = {
                "minecraft:poppy", "minecraft:blue_orchid", "minecraft:allium",
                "minecraft:azure_bluet", "minecraft:red_tulip", "minecraft:orange_tulip",
                "minecraft:white_tulip", "minecraft:pink_tulip", "minecraft:oxeye_daisy"
            };
            return make_state(std::string(m < kFlowers.size() ? kFlowers[m] : kFlowers[0]));
        }
        case 39: return make_state("minecraft:brown_mushroom");
        case 40: return make_state("minecraft:red_mushroom");
        case 41: return make_state("minecraft:gold_block");
        case 42: return make_state("minecraft:iron_block");
        case 43: return make_stone_slab(m, true);
        case 44: return make_stone_slab(m, false);
        case 45: return make_state("minecraft:bricks");
        case 46: return make_state("minecraft:tnt");
        case 47: return make_state("minecraft:bookshelf");
        case 48: return make_state("minecraft:mossy_cobblestone");
        case 49: return make_state("minecraft:obsidian");
        case 50: return make_torch("minecraft:torch", "minecraft:wall_torch", m);
        case 51: return make_state("minecraft:fire", "age", std::to_string(m));
        case 52: return make_state("minecraft:spawner");
        case 53: return make_stairs("minecraft:oak_stairs", m);
        case 54: return make_state("minecraft:chest", "facing", std::string(horizontal_facing_2345(m)));
        case 55: return make_state("minecraft:redstone_wire", "power", std::to_string(m));
        case 56: return make_state("minecraft:diamond_ore");
        case 57: return make_state("minecraft:diamond_block");
        case 58: return make_state("minecraft:crafting_table");
        case 59: return make_state("minecraft:wheat", "age", std::to_string(m & 0x07U));
        case 60: return make_state("minecraft:farmland", "moisture", std::to_string(m & 0x07U));
        case 61: return make_state("minecraft:furnace", "facing", std::string(horizontal_facing_2345(m)), "lit", "false");
        case 62: return make_state("minecraft:furnace", "facing", std::string(horizontal_facing_2345(m)), "lit", "true");
        case 63: return make_state("minecraft:oak_sign", "rotation", std::to_string(m));
        case 64: return make_door("minecraft:oak_door", m);
        case 65: return make_state("minecraft:ladder", "facing", std::string(horizontal_facing_2345(m)));
        case 66: return make_state("minecraft:rail", "shape", std::string(rail_shape_from_meta(m, true)));
        case 67: return make_stairs("minecraft:cobblestone_stairs", m);
        case 68: return make_state("minecraft:oak_wall_sign", "facing", std::string(horizontal_facing_2345(m)));
        case 69: return make_lever(m);
        case 70: return make_state("minecraft:stone_pressure_plate");
        case 71: return make_door("minecraft:iron_door", m);
        case 72: return make_state("minecraft:oak_pressure_plate");
        case 73: return make_state("minecraft:redstone_ore", "lit", "false");
        case 74: return make_state("minecraft:redstone_ore", "lit", "true");
        case 75: return make_torch("minecraft:redstone_torch", "minecraft:redstone_wall_torch", m, std::string("false"));
        case 76: return make_torch("minecraft:redstone_torch", "minecraft:redstone_wall_torch", m, std::string("true"));
        case 77: return make_button("minecraft:stone_button", m);
        case 78: return make_state("minecraft:snow", "layers", std::to_string((m & 0x07U) + 1));
        case 79: return make_state("minecraft:ice");
        case 80: return make_state("minecraft:snow_block");
        case 81: return make_state("minecraft:cactus", "age", std::to_string(m));
        case 82: return make_state("minecraft:clay");
        case 83: return make_state("minecraft:sugar_cane", "age", std::to_string(m));
        case 84: return make_state("minecraft:jukebox", "has_record", (m != 0) ? "true" : "false");
        case 85: return make_state("minecraft:oak_fence");
        case 86: return make_state("minecraft:carved_pumpkin", "facing", std::string(swne_facing(m)));
        case 87: return make_state("minecraft:netherrack");
        case 88: return make_state("minecraft:soul_sand");
        case 89: return make_state("minecraft:glowstone");
        case 90: return make_state("minecraft:nether_portal", "axis", (m == 2) ? "z" : "x");
        case 91: return make_state("minecraft:jack_o_lantern", "facing", std::string(swne_facing(m)));
        case 92: return make_state("minecraft:cake", "bites", std::to_string(m < 7 ? m : 0));
        case 93: {
            BlockState st = make_state("minecraft:repeater", "facing", std::string(swne_facing(m)), "lit", "false");
            st.properties.emplace("delay", std::to_string(((m >> 2U) & 0x03U) + 1U));
            return st;
        }
        case 94: {
            BlockState st = make_state("minecraft:repeater", "facing", std::string(swne_facing(m)), "lit", "true");
            st.properties.emplace("delay", std::to_string(((m >> 2U) & 0x03U) + 1U));
            return st;
        }
        case 95: return make_colored("_stained_glass", m);
        case 96: return make_trapdoor("minecraft:oak_trapdoor", m);
        case 97: {
            static constexpr std::array<std::string_view, 6> kInf = {
                "minecraft:infested_stone", "minecraft:infested_cobblestone",
                "minecraft:infested_stone_bricks", "minecraft:infested_mossy_stone_bricks",
                "minecraft:infested_cracked_stone_bricks", "minecraft:infested_chiseled_stone_bricks"
            };
            return make_state(std::string(m < kInf.size() ? kInf[m] : kInf[0]));
        }
        case 98: {
            static constexpr std::array<std::string_view, 4> kSb = {
                "minecraft:stone_bricks", "minecraft:mossy_stone_bricks",
                "minecraft:cracked_stone_bricks", "minecraft:chiseled_stone_bricks"
            };
            return make_state(std::string(kSb[m & 0x03U]));
        }
        case 99:
        case 100: {
            const std::uint8_t mv = m & 0x0FU;
            if (mv == 10 || mv == 15) {
                BlockState st = make_state("minecraft:mushroom_stem");
                st.properties.emplace("north", "true");
                st.properties.emplace("south", "true");
                st.properties.emplace("east", "true");
                st.properties.emplace("west", "true");
                st.properties.emplace("up", mv == 15 ? "true" : "false");
                st.properties.emplace("down", mv == 15 ? "true" : "false");
                return st;
            }
            BlockState st = make_state(block_id == 99 ? "minecraft:brown_mushroom_block" : "minecraft:red_mushroom_block");
            const bool up = (mv >= 1 && mv <= 9) || mv == 14;
            const bool down = (mv == 14);
            const bool north = (mv == 1 || mv == 2 || mv == 3 || mv == 14);
            const bool south = (mv == 7 || mv == 8 || mv == 9 || mv == 14);
            const bool west = (mv == 1 || mv == 4 || mv == 7 || mv == 14);
            const bool east = (mv == 3 || mv == 6 || mv == 9 || mv == 14);
            st.properties.emplace("up", up ? "true" : "false");
            st.properties.emplace("down", down ? "true" : "false");
            st.properties.emplace("north", north ? "true" : "false");
            st.properties.emplace("south", south ? "true" : "false");
            st.properties.emplace("west", west ? "true" : "false");
            st.properties.emplace("east", east ? "true" : "false");
            return st;
        }
        case 101: return make_state("minecraft:iron_bars");
        case 102: return make_state("minecraft:glass_pane");
        case 103: return make_state("minecraft:melon");
        case 104: return make_state("minecraft:pumpkin_stem", "age", std::to_string(m & 0x07U));
        case 105: return make_state("minecraft:melon_stem", "age", std::to_string(m & 0x07U));
        case 106: {
            BlockState st = make_state("minecraft:vine");
            if (m & 0x01U) st.properties.emplace("south", "true");
            if (m & 0x02U) st.properties.emplace("west", "true");
            if (m & 0x04U) st.properties.emplace("north", "true");
            if (m & 0x08U) st.properties.emplace("east", "true");
            return st;
        }
        case 107: return make_state("minecraft:oak_fence_gate", "facing", std::string(swne_facing(m)),
                                    "open", (m & 0x04U) ? "true" : "false");
        case 108: return make_stairs("minecraft:brick_stairs", m);
        case 109: return make_stairs("minecraft:stone_brick_stairs", m);
        case 110: return make_state("minecraft:mycelium");
        case 111: return make_state("minecraft:lily_pad");
        case 112: return make_state("minecraft:nether_bricks");
        case 113: return make_state("minecraft:nether_brick_fence");
        case 114: return make_stairs("minecraft:nether_brick_stairs", m);
        case 115: return make_state("minecraft:nether_wart", "age", std::to_string(m & 0x03U));
        case 116: return make_state("minecraft:enchanting_table");
        case 117: return make_state("minecraft:brewing_stand");
        case 118: return (m == 0)
            ? make_state("minecraft:cauldron")
            : make_state("minecraft:water_cauldron", "level", std::to_string(m > 3 ? 3 : m));
        case 119: return make_state("minecraft:end_portal");
        case 120: return make_state("minecraft:end_portal_frame", "facing", std::string(swne_facing(m)),
                                    "eye", (m & 0x04U) ? "true" : "false");
        case 121: return make_state("minecraft:end_stone");
        case 122: return make_state("minecraft:dragon_egg");
        case 123: return make_state("minecraft:redstone_lamp", "lit", "false");
        case 124: return make_state("minecraft:redstone_lamp", "lit", "true");
        case 125: {
            const std::uint8_t k = (m & 0x07U) < 6 ? (m & 0x07U) : 0;
            return make_state("minecraft:" + std::string(kWoodNames[k]) + "_slab", "type", "double");
        }
        case 126: {
            const std::uint8_t k = (m & 0x07U) < 6 ? (m & 0x07U) : 0;
            return make_state("minecraft:" + std::string(kWoodNames[k]) + "_slab",
                              "type", (m & 0x08U) ? "top" : "bottom");
        }
        case 127: return make_state("minecraft:cocoa", "facing", std::string(swne_facing(m)),
                                    "age", std::to_string((m >> 2U) & 0x03U));
        case 128: return make_stairs("minecraft:sandstone_stairs", m);
        case 129: return make_state("minecraft:emerald_ore");
        case 130: return make_state("minecraft:ender_chest", "facing", std::string(horizontal_facing_2345(m)));
        case 131: return make_state("minecraft:tripwire_hook", "facing", std::string(swne_facing(m)));
        case 132: return make_state("minecraft:tripwire");
        case 133: return make_state("minecraft:emerald_block");
        case 134: return make_stairs("minecraft:spruce_stairs", m);
        case 135: return make_stairs("minecraft:birch_stairs", m);
        case 136: return make_stairs("minecraft:jungle_stairs", m);
        case 137: return make_state("minecraft:command_block", "facing", std::string(six_facing(m)));
        case 138: return make_state("minecraft:beacon");
        case 139: return make_state(m == 1 ? "minecraft:mossy_cobblestone_wall" : "minecraft:cobblestone_wall");
        case 140: return make_state("minecraft:flower_pot");
        case 141: return make_state("minecraft:carrots", "age", std::to_string(m & 0x07U));
        case 142: return make_state("minecraft:potatoes", "age", std::to_string(m & 0x07U));
        case 143: return make_button("minecraft:oak_button", m);
        case 144: {
            const std::uint8_t mv = m & 0x07U;
            if (mv >= 2 && mv <= 5) {
                return make_state("minecraft:skeleton_wall_skull", "facing", std::string(horizontal_facing_2345(mv)));
            }
            return make_state("minecraft:skeleton_skull");
        }
        case 145: {
            const std::uint8_t dmg = (m >> 2U) & 0x03U;
            const char* aid = (dmg == 1) ? "minecraft:chipped_anvil"
                            : (dmg == 2) ? "minecraft:damaged_anvil" : "minecraft:anvil";
            return make_state(aid, "facing", std::string(swne_facing(m)));
        }
        case 146: return make_state("minecraft:trapped_chest", "facing", std::string(horizontal_facing_2345(m)));
        case 147: return make_state("minecraft:light_weighted_pressure_plate");
        case 148: return make_state("minecraft:heavy_weighted_pressure_plate");
        case 149: {
            BlockState st = make_state("minecraft:comparator", "facing", std::string(swne_facing(m)), "powered", "false");
            st.properties.emplace("mode", (m & 0x04U) ? "subtract" : "compare");
            return st;
        }
        case 150: {
            BlockState st = make_state("minecraft:comparator", "facing", std::string(swne_facing(m)), "powered", "true");
            st.properties.emplace("mode", (m & 0x04U) ? "subtract" : "compare");
            return st;
        }
        case 151: return make_state("minecraft:daylight_detector", "inverted", "false", "power", std::to_string(m));
        case 152: return make_state("minecraft:redstone_block");
        case 153: return make_state("minecraft:nether_quartz_ore");
        case 154: return make_state("minecraft:hopper", "facing", (m & 0x07U) == 1 ? "down" : std::string(six_facing(m)));
        case 155:
            if (m == 1) return make_state("minecraft:chiseled_quartz_block");
            if (m == 2) return make_state("minecraft:quartz_pillar", "axis", "y");
            if (m == 3) return make_state("minecraft:quartz_pillar", "axis", "x");
            if (m == 4) return make_state("minecraft:quartz_pillar", "axis", "z");
            return make_state("minecraft:quartz_block");
        case 156: return make_stairs("minecraft:quartz_stairs", m);
        case 157: return make_state("minecraft:activator_rail",
                                    "shape", std::string(rail_shape_from_meta(m, false)),
                                    "powered", (m & 0x08U) ? "true" : "false");
        case 158: return make_state("minecraft:dropper", "facing", std::string(six_facing(m)));
        case 159: return make_colored("_terracotta", m);
        case 160: return make_colored("_stained_glass_pane", m);
        case 161: {
            const std::string_view w = (m & 0x01U) ? "dark_oak" : "acacia";
            return make_state("minecraft:" + std::string(w) + "_leaves", "persistent", (m & 0x04U) ? "true" : "false");
        }
        case 162: {
            const std::string_view w = (m & 0x01U) ? "dark_oak" : "acacia";
            if ((m & 0x0CU) == 0x0CU) return make_state("minecraft:" + std::string(w) + "_wood", "axis", "y");
            return make_state("minecraft:" + std::string(w) + "_log", "axis", std::string(log_axis(m)));
        }
        case 163: return make_stairs("minecraft:acacia_stairs", m);
        case 164: return make_stairs("minecraft:dark_oak_stairs", m);
        case 165: return make_state("minecraft:slime_block");
        case 166: return make_state("minecraft:barrier");
        case 167: return make_trapdoor("minecraft:iron_trapdoor", m);
        case 168:
            if (m == 1) return make_state("minecraft:prismarine_bricks");
            if (m == 2) return make_state("minecraft:dark_prismarine");
            return make_state("minecraft:prismarine");
        case 169: return make_state("minecraft:sea_lantern");
        case 170: return make_state("minecraft:hay_block", "axis", std::string(log_axis(m)));
        case 171: return make_colored("_carpet", m);
        case 172: return make_state("minecraft:terracotta");
        case 173: return make_state("minecraft:coal_block");
        case 174: return make_state("minecraft:packed_ice");
        case 175: {
            static constexpr std::array<std::string_view, 6> kTall = {
                "minecraft:sunflower", "minecraft:lilac", "minecraft:tall_grass",
                "minecraft:large_fern", "minecraft:rose_bush", "minecraft:peony"
            };
            const std::uint8_t k = (m & 0x07U) < 6 ? (m & 0x07U) : 2;
            return make_state(std::string(kTall[k]), "half", (m & 0x08U) ? "upper" : "lower");
        }
        case 176: return make_state("minecraft:white_banner", "rotation", std::to_string(m));
        case 177: return make_state("minecraft:white_wall_banner", "facing", std::string(horizontal_facing_2345(m)));
        case 178: return make_state("minecraft:daylight_detector", "inverted", "true", "power", std::to_string(m));
        case 179:
            if (m == 1) return make_state("minecraft:chiseled_red_sandstone");
            if (m == 2) return make_state("minecraft:cut_red_sandstone");
            return make_state("minecraft:red_sandstone");
        case 180: return make_stairs("minecraft:red_sandstone_stairs", m);
        case 181: return make_state(m == 8 ? "minecraft:smooth_red_sandstone" : "minecraft:red_sandstone_slab",
                                    "type", "double");
        case 182: return make_state("minecraft:red_sandstone_slab", "type", (m & 0x08U) ? "top" : "bottom");
        case 183: return make_state("minecraft:spruce_fence_gate", "facing", std::string(swne_facing(m)), "open", (m & 0x04U) ? "true" : "false");
        case 184: return make_state("minecraft:birch_fence_gate", "facing", std::string(swne_facing(m)), "open", (m & 0x04U) ? "true" : "false");
        case 185: return make_state("minecraft:jungle_fence_gate", "facing", std::string(swne_facing(m)), "open", (m & 0x04U) ? "true" : "false");
        case 186: return make_state("minecraft:dark_oak_fence_gate", "facing", std::string(swne_facing(m)), "open", (m & 0x04U) ? "true" : "false");
        case 187: return make_state("minecraft:acacia_fence_gate", "facing", std::string(swne_facing(m)), "open", (m & 0x04U) ? "true" : "false");
        case 188: return make_state("minecraft:spruce_fence");
        case 189: return make_state("minecraft:birch_fence");
        case 190: return make_state("minecraft:jungle_fence");
        case 191: return make_state("minecraft:dark_oak_fence");
        case 192: return make_state("minecraft:acacia_fence");
        case 193: return make_door("minecraft:spruce_door", m);
        case 194: return make_door("minecraft:birch_door", m);
        case 195: return make_door("minecraft:jungle_door", m);
        case 196: return make_door("minecraft:acacia_door", m);
        case 197: return make_door("minecraft:dark_oak_door", m);
        case 198: return make_state("minecraft:end_rod", "facing", std::string(six_facing(m)));
        case 199: return make_state("minecraft:chorus_plant");
        case 200: return make_state("minecraft:chorus_flower", "age", std::to_string(m < 6 ? m : 0));
        case 201: return make_state("minecraft:purpur_block");
        case 202: return make_state("minecraft:purpur_pillar", "axis", std::string(log_axis(m)));
        case 203: return make_stairs("minecraft:purpur_stairs", m);
        case 204: return make_state("minecraft:purpur_slab", "type", "double");
        case 205: return make_state("minecraft:purpur_slab", "type", (m & 0x08U) ? "top" : "bottom");
        case 206: return make_state("minecraft:end_stone_bricks");
        case 207: return make_state("minecraft:beetroots", "age", std::to_string(m & 0x03U));
        case 208: return make_state("minecraft:dirt_path");
        case 209: return make_state("minecraft:end_gateway");
        case 210: return make_state("minecraft:repeating_command_block", "facing", std::string(six_facing(m)));
        case 211: return make_state("minecraft:chain_command_block", "facing", std::string(six_facing(m)));
        case 212: return make_state("minecraft:frosted_ice", "age", std::to_string(m & 0x03U));
        case 213: return make_state("minecraft:magma_block");
        case 214: return make_state("minecraft:nether_wart_block");
        case 215: return make_state("minecraft:red_nether_bricks");
        case 216: return make_state("minecraft:bone_block", "axis", std::string(log_axis(m)));
        case 217: return make_state("minecraft:structure_void");
        case 218: return make_state("minecraft:observer", "facing", std::string(six_facing(m)));
        case 251: return make_colored("_concrete", m);
        case 252: return make_colored("_concrete_powder", m);
        case 255: return make_state("minecraft:structure_block");
        default:
            if (block_id >= 219 && block_id <= 234) {
                return make_state(
                    "minecraft:" + std::string(kColorNames[block_id - 219]) + "_shulker_box",
                    "facing", std::string(six_facing(m)));
            }
            if (block_id >= 235 && block_id <= 250) {
                return make_state(
                    "minecraft:" + std::string(kColorNames[block_id - 235]) + "_glazed_terracotta",
                    "facing", std::string(swne_facing(m)));
            }
            return make_state("legacy:block_" + std::to_string(block_id), "meta", std::to_string(m));
    }
}

std::optional<LegacyBlockIdMeta> modern_block_to_legacy(const BlockState& st) noexcept {
    const std::string_view id = st.id;

    // Lossless passthrough for modded / numeric legacy blocks
    if (id.starts_with("legacy:block_")) {
        const std::string_view num_sv = id.substr(13);
        unsigned int num = 0;
        const auto res = std::from_chars(num_sv.data(), num_sv.data() + num_sv.size(), num);
        if (res.ec == std::errc{} && num <= 4095U) {
            const int meta = parse_prop_int(st, "meta", 0);
            return LegacyBlockIdMeta{static_cast<std::uint16_t>(num), static_cast<std::uint8_t>(meta & 0x0F)};
        }
        return std::nullopt;
    }

    if (id == "minecraft:air" || id == "minecraft:cave_air" || id == "minecraft:void_air") return LegacyBlockIdMeta{0, 0};
    if (id == "minecraft:stone") return LegacyBlockIdMeta{1, 0};
    if (id == "minecraft:granite") return LegacyBlockIdMeta{1, 1};
    if (id == "minecraft:polished_granite") return LegacyBlockIdMeta{1, 2};
    if (id == "minecraft:diorite") return LegacyBlockIdMeta{1, 3};
    if (id == "minecraft:polished_diorite") return LegacyBlockIdMeta{1, 4};
    if (id == "minecraft:andesite") return LegacyBlockIdMeta{1, 5};
    if (id == "minecraft:polished_andesite") return LegacyBlockIdMeta{1, 6};
    if (id == "minecraft:grass_block") return LegacyBlockIdMeta{2, 0};
    if (id == "minecraft:dirt") return LegacyBlockIdMeta{3, 0};
    if (id == "minecraft:coarse_dirt") return LegacyBlockIdMeta{3, 1};
    if (id == "minecraft:podzol") return LegacyBlockIdMeta{3, 2};
    if (id == "minecraft:cobblestone") return LegacyBlockIdMeta{4, 0};
    if (id == "minecraft:bedrock") return LegacyBlockIdMeta{7, 0};
    if (id == "minecraft:water") return LegacyBlockIdMeta{9, static_cast<std::uint8_t>(parse_prop_int(st, "level", 0) & 0x0F)};
    if (id == "minecraft:lava") return LegacyBlockIdMeta{11, static_cast<std::uint8_t>(parse_prop_int(st, "level", 0) & 0x0F)};
    if (id == "minecraft:sand") return LegacyBlockIdMeta{12, 0};
    if (id == "minecraft:red_sand") return LegacyBlockIdMeta{12, 1};
    if (id == "minecraft:gravel") return LegacyBlockIdMeta{13, 0};
    if (id == "minecraft:gold_ore") return LegacyBlockIdMeta{14, 0};
    if (id == "minecraft:iron_ore") return LegacyBlockIdMeta{15, 0};
    if (id == "minecraft:coal_ore") return LegacyBlockIdMeta{16, 0};
    if (id == "minecraft:sponge") return LegacyBlockIdMeta{19, 0};
    if (id == "minecraft:wet_sponge") return LegacyBlockIdMeta{19, 1};
    if (id == "minecraft:glass") return LegacyBlockIdMeta{20, 0};
    if (id == "minecraft:lapis_ore") return LegacyBlockIdMeta{21, 0};
    if (id == "minecraft:lapis_block") return LegacyBlockIdMeta{22, 0};
    if (id == "minecraft:sandstone") return LegacyBlockIdMeta{24, 0};
    if (id == "minecraft:chiseled_sandstone") return LegacyBlockIdMeta{24, 1};
    if (id == "minecraft:cut_sandstone") return LegacyBlockIdMeta{24, 2};
    if (id == "minecraft:note_block") return LegacyBlockIdMeta{25, 0};
    if (id == "minecraft:cobweb") return LegacyBlockIdMeta{30, 0};
    if (id == "minecraft:short_grass" || id == "minecraft:grass") return LegacyBlockIdMeta{31, 1};
    if (id == "minecraft:fern") return LegacyBlockIdMeta{31, 2};
    if (id == "minecraft:dead_bush") return LegacyBlockIdMeta{32, 0};
    if (id == "minecraft:dandelion") return LegacyBlockIdMeta{37, 0};
    if (id == "minecraft:poppy") return LegacyBlockIdMeta{38, 0};
    if (id == "minecraft:brown_mushroom") return LegacyBlockIdMeta{39, 0};
    if (id == "minecraft:red_mushroom") return LegacyBlockIdMeta{40, 0};
    if (id == "minecraft:gold_block") return LegacyBlockIdMeta{41, 0};
    if (id == "minecraft:iron_block") return LegacyBlockIdMeta{42, 0};
    if (id == "minecraft:smooth_stone") return LegacyBlockIdMeta{43, 8};
    if (id == "minecraft:smooth_sandstone") return LegacyBlockIdMeta{43, 9};
    if (id == "minecraft:smooth_quartz") return LegacyBlockIdMeta{43, 15};
    if (id == "minecraft:smooth_red_sandstone") return LegacyBlockIdMeta{181, 8};
    {
        static constexpr std::array<std::string_view, 8> kStoneSlabs = {
            "minecraft:smooth_stone_slab", "minecraft:sandstone_slab",
            "minecraft:petrified_oak_slab", "minecraft:cobblestone_slab",
            "minecraft:brick_slab", "minecraft:stone_brick_slab",
            "minecraft:nether_brick_slab", "minecraft:quartz_slab"
        };
        for (std::uint8_t si = 0; si < 8; ++si) {
            if (id == kStoneSlabs[si]) {
                auto it = st.properties.find("type");
                if (it != st.properties.end() && it->second == "double") return LegacyBlockIdMeta{43, si};
                const std::uint8_t top = (it != st.properties.end() && it->second == "top") ? 8U : 0U;
                return LegacyBlockIdMeta{44, static_cast<std::uint8_t>(si | top)};
            }
        }
        if (id == "minecraft:stone_slab") {
            auto it = st.properties.find("type");
            if (it != st.properties.end() && it->second == "double") return LegacyBlockIdMeta{43, 0};
            const std::uint8_t top = (it != st.properties.end() && it->second == "top") ? 8U : 0U;
            return LegacyBlockIdMeta{44, top};
        }
        if (id == "minecraft:red_sandstone_slab") {
            auto it = st.properties.find("type");
            if (it != st.properties.end() && it->second == "double") return LegacyBlockIdMeta{181, 0};
            const std::uint8_t top = (it != st.properties.end() && it->second == "top") ? 8U : 0U;
            return LegacyBlockIdMeta{182, top};
        }
        if (id == "minecraft:purpur_slab") {
            auto it = st.properties.find("type");
            if (it != st.properties.end() && it->second == "double") return LegacyBlockIdMeta{204, 0};
            const std::uint8_t top = (it != st.properties.end() && it->second == "top") ? 8U : 0U;
            return LegacyBlockIdMeta{205, top};
        }
    }
    if (id == "minecraft:bricks") return LegacyBlockIdMeta{45, 0};
    if (id == "minecraft:tnt") return LegacyBlockIdMeta{46, 0};
    if (id == "minecraft:bookshelf") return LegacyBlockIdMeta{47, 0};
    if (id == "minecraft:mossy_cobblestone") return LegacyBlockIdMeta{48, 0};
    if (id == "minecraft:obsidian") return LegacyBlockIdMeta{49, 0};
    if (id == "minecraft:torch") return LegacyBlockIdMeta{50, 5};
    if (id == "minecraft:wall_torch") {
        auto it = st.properties.find("facing");
        const std::string_view f = (it != st.properties.end()) ? std::string_view(it->second) : "north";
        const std::uint8_t m = (f == "east") ? 1 : (f == "west") ? 2 : (f == "south") ? 3 : 4;
        return LegacyBlockIdMeta{50, m};
    }
    if (id == "minecraft:redstone_torch") {
        auto it = st.properties.find("lit");
        const std::uint16_t tid = (it != st.properties.end() && it->second == "false") ? 75 : 76;
        return LegacyBlockIdMeta{tid, 5};
    }
    if (id == "minecraft:redstone_wall_torch") {
        auto it_l = st.properties.find("lit");
        const std::uint16_t tid = (it_l != st.properties.end() && it_l->second == "false") ? 75 : 76;
        auto it = st.properties.find("facing");
        const std::string_view f = (it != st.properties.end()) ? std::string_view(it->second) : "north";
        const std::uint8_t m = (f == "east") ? 1 : (f == "west") ? 2 : (f == "south") ? 3 : 4;
        return LegacyBlockIdMeta{tid, m};
    }
    if (id == "minecraft:fire") return LegacyBlockIdMeta{51, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x0F)};
    if (id == "minecraft:spawner") return LegacyBlockIdMeta{52, 0};
    if (id == "minecraft:oak_stairs") return LegacyBlockIdMeta{53, stairs_meta_from_state(st)};
    if (id == "minecraft:chest") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{54, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:redstone_wire") return LegacyBlockIdMeta{55, static_cast<std::uint8_t>(parse_prop_int(st, "power", 0) & 0x0F)};
    if (id == "minecraft:diamond_ore") return LegacyBlockIdMeta{56, 0};
    if (id == "minecraft:diamond_block") return LegacyBlockIdMeta{57, 0};
    if (id == "minecraft:crafting_table") return LegacyBlockIdMeta{58, 0};
    if (id == "minecraft:wheat") return LegacyBlockIdMeta{59, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:farmland") return LegacyBlockIdMeta{60, static_cast<std::uint8_t>(parse_prop_int(st, "moisture", 0) & 0x07)};
    if (id == "minecraft:furnace") {
        auto it_f = st.properties.find("facing");
        auto it_l = st.properties.find("lit");
        const std::uint16_t fid = (it_l != st.properties.end() && it_l->second == "true") ? 62 : 61;
        return LegacyBlockIdMeta{fid, facing_to_2345(it_f != st.properties.end() ? std::string_view(it_f->second) : "north")};
    }
    if (id == "minecraft:oak_sign") return LegacyBlockIdMeta{63, static_cast<std::uint8_t>(parse_prop_int(st, "rotation", 0) & 0x0F)};
    if (id == "minecraft:ladder") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{65, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:rail") return LegacyBlockIdMeta{66, rail_shape_to_meta(st, true)};
    if (id == "minecraft:powered_rail") {
        std::uint8_t m = rail_shape_to_meta(st, false);
        if (auto it = st.properties.find("powered"); it != st.properties.end() && it->second == "true") m |= 8U;
        return LegacyBlockIdMeta{27, m};
    }
    if (id == "minecraft:detector_rail") {
        std::uint8_t m = rail_shape_to_meta(st, false);
        if (auto it = st.properties.find("powered"); it != st.properties.end() && it->second == "true") m |= 8U;
        return LegacyBlockIdMeta{28, m};
    }
    if (id == "minecraft:activator_rail") {
        std::uint8_t m = rail_shape_to_meta(st, false);
        if (auto it = st.properties.find("powered"); it != st.properties.end() && it->second == "true") m |= 8U;
        return LegacyBlockIdMeta{157, m};
    }
    if (id == "minecraft:dispenser") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{23, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:dropper") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{158, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:hopper") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{154, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "down")};
    }
    if (id == "minecraft:piston" || id == "minecraft:sticky_piston") {
        auto it_f = st.properties.find("facing");
        auto it_e = st.properties.find("extended");
        std::uint8_t m = six_facing_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "north");
        if (it_e != st.properties.end() && it_e->second == "true") m |= 8U;
        return LegacyBlockIdMeta{(id == "minecraft:sticky_piston") ? std::uint16_t{29} : std::uint16_t{33}, m};
    }
    if (id == "minecraft:piston_head") {
        auto it_f = st.properties.find("facing");
        auto it_t = st.properties.find("type");
        std::uint8_t m = six_facing_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "north");
        if (it_t != st.properties.end() && it_t->second == "sticky") m |= 8U;
        return LegacyBlockIdMeta{34, m};
    }
    if (id == "minecraft:moving_piston") return LegacyBlockIdMeta{36, 0};
    if (id == "minecraft:red_bed") {
        auto it_f = st.properties.find("facing");
        auto it_p = st.properties.find("part");
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        if (it_p != st.properties.end() && it_p->second == "head") m |= 8U;
        return LegacyBlockIdMeta{26, m};
    }
    if (id == "minecraft:blue_orchid") return LegacyBlockIdMeta{38, 1};
    if (id == "minecraft:allium") return LegacyBlockIdMeta{38, 2};
    if (id == "minecraft:azure_bluet") return LegacyBlockIdMeta{38, 3};
    if (id == "minecraft:red_tulip") return LegacyBlockIdMeta{38, 4};
    if (id == "minecraft:orange_tulip") return LegacyBlockIdMeta{38, 5};
    if (id == "minecraft:white_tulip") return LegacyBlockIdMeta{38, 6};
    if (id == "minecraft:pink_tulip") return LegacyBlockIdMeta{38, 7};
    if (id == "minecraft:oxeye_daisy") return LegacyBlockIdMeta{38, 8};
    if (id == "minecraft:cobblestone_stairs") return LegacyBlockIdMeta{67, stairs_meta_from_state(st)};
    if (id == "minecraft:oak_wall_sign") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{68, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:lever") return LegacyBlockIdMeta{69, lever_meta_from_state(st)};
    if (id == "minecraft:stone_pressure_plate") return LegacyBlockIdMeta{70, 0};
    if (id == "minecraft:oak_pressure_plate") return LegacyBlockIdMeta{72, 0};
    if (id == "minecraft:light_weighted_pressure_plate") return LegacyBlockIdMeta{147, 0};
    if (id == "minecraft:heavy_weighted_pressure_plate") return LegacyBlockIdMeta{148, 0};
    if (id == "minecraft:stone_button") return LegacyBlockIdMeta{77, button_meta_from_state(st)};
    if (id == "minecraft:oak_button") return LegacyBlockIdMeta{143, button_meta_from_state(st)};
    if (id == "minecraft:carved_pumpkin" || id == "minecraft:pumpkin") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{86, swne_to_meta(it != st.properties.end() ? std::string_view(it->second) : "south")};
    }
    if (id == "minecraft:jack_o_lantern") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{91, swne_to_meta(it != st.properties.end() ? std::string_view(it->second) : "south")};
    }
    if (id == "minecraft:nether_portal") {
        auto it = st.properties.find("axis");
        return LegacyBlockIdMeta{90, (it != st.properties.end() && it->second == "z") ? std::uint8_t{2} : std::uint8_t{1}};
    }
    if (id == "minecraft:cake") return LegacyBlockIdMeta{92, static_cast<std::uint8_t>(parse_prop_int(st, "bites", 0) & 0x07)};
    if (id == "minecraft:repeater") {
        auto it_f = st.properties.find("facing");
        auto it_l = st.properties.find("lit");
        const std::uint16_t rid = (it_l != st.properties.end() && it_l->second == "true") ? 94 : 93;
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        const int delay = std::clamp(parse_prop_int(st, "delay", 1), 1, 4);
        m |= static_cast<std::uint8_t>((delay - 1) << 2U);
        return LegacyBlockIdMeta{rid, m};
    }
    if (id == "minecraft:comparator") {
        auto it_f = st.properties.find("facing");
        auto it_p = st.properties.find("powered");
        auto it_m = st.properties.find("mode");
        const bool powered = (it_p != st.properties.end() && it_p->second == "true");
        const std::uint16_t cid = powered ? 150 : 149;
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        if (it_m != st.properties.end() && it_m->second == "subtract") m |= 4U;
        if (powered) m |= 8U;
        return LegacyBlockIdMeta{cid, m};
    }
    if (id == "minecraft:oak_trapdoor" || id == "minecraft:iron_trapdoor") {
        std::uint8_t m = 0;
        if (auto it = st.properties.find("facing"); it != st.properties.end()) {
            if (it->second == "south") m = 1;
            else if (it->second == "west") m = 2;
            else if (it->second == "east") m = 3;
        }
        if (auto it = st.properties.find("open"); it != st.properties.end() && it->second == "true") m |= 4U;
        if (auto it = st.properties.find("half"); it != st.properties.end() && it->second == "top") m |= 8U;
        return LegacyBlockIdMeta{(id == "minecraft:iron_trapdoor") ? std::uint16_t{167} : std::uint16_t{96}, m};
    }
    if (id == "minecraft:infested_stone") return LegacyBlockIdMeta{97, 0};
    if (id == "minecraft:infested_cobblestone") return LegacyBlockIdMeta{97, 1};
    if (id == "minecraft:infested_stone_bricks") return LegacyBlockIdMeta{97, 2};
    if (id == "minecraft:infested_mossy_stone_bricks") return LegacyBlockIdMeta{97, 3};
    if (id == "minecraft:infested_cracked_stone_bricks") return LegacyBlockIdMeta{97, 4};
    if (id == "minecraft:infested_chiseled_stone_bricks") return LegacyBlockIdMeta{97, 5};
    if (id == "minecraft:mushroom_stem") {
        auto it_u = st.properties.find("up");
        const bool all_six = (it_u != st.properties.end() && it_u->second == "true");
        return LegacyBlockIdMeta{99, all_six ? std::uint8_t{15} : std::uint8_t{10}};
    }
    if (id == "minecraft:brown_mushroom_block" || id == "minecraft:red_mushroom_block") {
        const std::uint16_t mid = (id == "minecraft:brown_mushroom_block") ? 99 : 100;
        auto prop_true = [&](const char* k, bool def) {
            auto it = st.properties.find(k);
            return (it == st.properties.end()) ? def : (it->second == "true");
        };
        const bool up = prop_true("up", true);
        const bool down = prop_true("down", true);
        const bool n = prop_true("north", true);
        const bool s = prop_true("south", true);
        const bool w = prop_true("west", true);
        const bool e = prop_true("east", true);
        std::uint8_t mv = 14;
        if (!up && !down && !n && !s && !w && !e) mv = 0;
        else if (up && !down) {
            if (n && w && !s && !e) mv = 1;
            else if (n && !w && !s && !e) mv = 2;
            else if (n && e && !s && !w) mv = 3;
            else if (!n && w && !s && !e) mv = 4;
            else if (!n && !w && !s && !e) mv = 5;
            else if (!n && e && !s && !w) mv = 6;
            else if (s && w && !n && !e) mv = 7;
            else if (s && !w && !n && !e) mv = 8;
            else if (s && e && !n && !w) mv = 9;
        }
        return LegacyBlockIdMeta{mid, mv};
    }
    if (id == "minecraft:pumpkin_stem") return LegacyBlockIdMeta{104, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:melon_stem") return LegacyBlockIdMeta{105, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:vine") {
        std::uint8_t m = 0;
        if (auto it = st.properties.find("south"); it != st.properties.end() && it->second == "true") m |= 1U;
        if (auto it = st.properties.find("west"); it != st.properties.end() && it->second == "true") m |= 2U;
        if (auto it = st.properties.find("north"); it != st.properties.end() && it->second == "true") m |= 4U;
        if (auto it = st.properties.find("east"); it != st.properties.end() && it->second == "true") m |= 8U;
        return LegacyBlockIdMeta{106, m};
    }
    if (id == "minecraft:oak_fence_gate" || id == "minecraft:spruce_fence_gate" ||
        id == "minecraft:birch_fence_gate" || id == "minecraft:jungle_fence_gate" ||
        id == "minecraft:dark_oak_fence_gate" || id == "minecraft:acacia_fence_gate") {
        auto it_f = st.properties.find("facing");
        auto it_o = st.properties.find("open");
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        if (it_o != st.properties.end() && it_o->second == "true") m |= 4U;
        const std::uint16_t gid = (id == "minecraft:oak_fence_gate") ? 107
            : (id == "minecraft:spruce_fence_gate") ? 183
            : (id == "minecraft:birch_fence_gate") ? 184
            : (id == "minecraft:jungle_fence_gate") ? 185
            : (id == "minecraft:dark_oak_fence_gate") ? 186 : 187;
        return LegacyBlockIdMeta{gid, m};
    }
    if (id == "minecraft:nether_wart") return LegacyBlockIdMeta{115, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x03)};
    if (id == "minecraft:brewing_stand") return LegacyBlockIdMeta{117, 0};
    if (id == "minecraft:cauldron") return LegacyBlockIdMeta{118, 0};
    if (id == "minecraft:water_cauldron") return LegacyBlockIdMeta{118, static_cast<std::uint8_t>(parse_prop_int(st, "level", 1) & 0x03)};
    if (id == "minecraft:end_portal") return LegacyBlockIdMeta{119, 0};
    if (id == "minecraft:end_portal_frame") {
        auto it_f = st.properties.find("facing");
        auto it_e = st.properties.find("eye");
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        if (it_e != st.properties.end() && it_e->second == "true") m |= 4U;
        return LegacyBlockIdMeta{120, m};
    }
    if (id == "minecraft:dragon_egg") return LegacyBlockIdMeta{122, 0};
    if (id == "minecraft:cocoa") {
        auto it_f = st.properties.find("facing");
        std::uint8_t m = swne_to_meta(it_f != st.properties.end() ? std::string_view(it_f->second) : "south");
        m |= static_cast<std::uint8_t>((parse_prop_int(st, "age", 0) & 0x03) << 2U);
        return LegacyBlockIdMeta{127, m};
    }
    if (id == "minecraft:ender_chest") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{130, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:tripwire_hook") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{131, swne_to_meta(it != st.properties.end() ? std::string_view(it->second) : "south")};
    }
    if (id == "minecraft:tripwire") return LegacyBlockIdMeta{132, 0};
    if (id == "minecraft:command_block" || id == "minecraft:repeating_command_block" || id == "minecraft:chain_command_block") {
        auto it = st.properties.find("facing");
        const std::uint16_t cid = (id == "minecraft:command_block") ? 137 : (id == "minecraft:repeating_command_block") ? 210 : 211;
        return LegacyBlockIdMeta{cid, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:flower_pot") return LegacyBlockIdMeta{140, 0};
    if (id == "minecraft:carrots") return LegacyBlockIdMeta{141, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:potatoes") return LegacyBlockIdMeta{142, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:beetroots") return LegacyBlockIdMeta{207, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x03)};
    if (id == "minecraft:skeleton_skull" || id == "minecraft:wither_skeleton_skull" ||
        id == "minecraft:zombie_head" || id == "minecraft:player_head" ||
        id == "minecraft:creeper_head" || id == "minecraft:dragon_head") {
        return LegacyBlockIdMeta{144, 1};
    }
    if (id == "minecraft:skeleton_wall_skull" || id == "minecraft:wither_skeleton_wall_skull" ||
        id == "minecraft:zombie_wall_head" || id == "minecraft:player_wall_head" ||
        id == "minecraft:creeper_wall_head" || id == "minecraft:dragon_wall_head") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{144, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:anvil" || id == "minecraft:chipped_anvil" || id == "minecraft:damaged_anvil") {
        auto it = st.properties.find("facing");
        std::uint8_t m = swne_to_meta(it != st.properties.end() ? std::string_view(it->second) : "south");
        if (id == "minecraft:chipped_anvil") m |= 4U;
        else if (id == "minecraft:damaged_anvil") m |= 8U;
        return LegacyBlockIdMeta{145, m};
    }
    if (id == "minecraft:trapped_chest") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{146, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:daylight_detector") {
        auto it = st.properties.find("inverted");
        const auto pwr = static_cast<std::uint8_t>(parse_prop_int(st, "power", 0) & 0x0F);
        return LegacyBlockIdMeta{(it != st.properties.end() && it->second == "true") ? std::uint16_t{178} : std::uint16_t{151}, pwr};
    }
    if (id == "minecraft:sunflower" || id == "minecraft:lilac" || id == "minecraft:tall_grass" ||
        id == "minecraft:large_fern" || id == "minecraft:rose_bush" || id == "minecraft:peony") {
        std::uint8_t m = (id == "minecraft:sunflower") ? 0 : (id == "minecraft:lilac") ? 1
            : (id == "minecraft:tall_grass") ? 2 : (id == "minecraft:large_fern") ? 3
            : (id == "minecraft:rose_bush") ? 4 : 5;
        if (auto it = st.properties.find("half"); it != st.properties.end() && it->second == "upper") m |= 8U;
        return LegacyBlockIdMeta{175, m};
    }
    if (id == "minecraft:white_banner") return LegacyBlockIdMeta{176, static_cast<std::uint8_t>(parse_prop_int(st, "rotation", 0) & 0x0F)};
    if (id == "minecraft:white_wall_banner") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{177, facing_to_2345(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }
    if (id == "minecraft:end_rod") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{198, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "up")};
    }
    if (id == "minecraft:chorus_plant") return LegacyBlockIdMeta{199, 0};
    if (id == "minecraft:chorus_flower") return LegacyBlockIdMeta{200, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x07)};
    if (id == "minecraft:end_gateway") return LegacyBlockIdMeta{209, 0};
    if (id == "minecraft:frosted_ice") return LegacyBlockIdMeta{212, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x03)};
    if (id == "minecraft:structure_block") return LegacyBlockIdMeta{255, 0};
    if (id == "minecraft:oak_door") return LegacyBlockIdMeta{64, door_meta_from_state(st)};
    if (id == "minecraft:iron_door") return LegacyBlockIdMeta{71, door_meta_from_state(st)};
    if (id == "minecraft:spruce_door") return LegacyBlockIdMeta{193, door_meta_from_state(st)};
    if (id == "minecraft:birch_door") return LegacyBlockIdMeta{194, door_meta_from_state(st)};
    if (id == "minecraft:jungle_door") return LegacyBlockIdMeta{195, door_meta_from_state(st)};
    if (id == "minecraft:acacia_door") return LegacyBlockIdMeta{196, door_meta_from_state(st)};
    if (id == "minecraft:dark_oak_door") return LegacyBlockIdMeta{197, door_meta_from_state(st)};
    if (id == "minecraft:redstone_ore") {
        auto it = st.properties.find("lit");
        return LegacyBlockIdMeta{(it != st.properties.end() && it->second == "true") ? std::uint16_t{74} : std::uint16_t{73}, 0};
    }
    if (id == "minecraft:snow") {
        const int layers = parse_prop_int(st, "layers", 1);
        return LegacyBlockIdMeta{78, static_cast<std::uint8_t>((layers > 0 ? layers - 1 : 0) & 0x07)};
    }
    if (id == "minecraft:ice") return LegacyBlockIdMeta{79, 0};
    if (id == "minecraft:snow_block") return LegacyBlockIdMeta{80, 0};
    if (id == "minecraft:cactus") return LegacyBlockIdMeta{81, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x0F)};
    if (id == "minecraft:clay") return LegacyBlockIdMeta{82, 0};
    if (id == "minecraft:sugar_cane") return LegacyBlockIdMeta{83, static_cast<std::uint8_t>(parse_prop_int(st, "age", 0) & 0x0F)};
    if (id == "minecraft:jukebox") {
        auto it = st.properties.find("has_record");
        return LegacyBlockIdMeta{84, (it != st.properties.end() && it->second == "true") ? std::uint8_t{1} : std::uint8_t{0}};
    }
    if (id == "minecraft:oak_fence") return LegacyBlockIdMeta{85, 0};
    if (id == "minecraft:netherrack") return LegacyBlockIdMeta{87, 0};
    if (id == "minecraft:soul_sand") return LegacyBlockIdMeta{88, 0};
    if (id == "minecraft:glowstone") return LegacyBlockIdMeta{89, 0};
    if (id == "minecraft:stone_bricks") return LegacyBlockIdMeta{98, 0};
    if (id == "minecraft:mossy_stone_bricks") return LegacyBlockIdMeta{98, 1};
    if (id == "minecraft:cracked_stone_bricks") return LegacyBlockIdMeta{98, 2};
    if (id == "minecraft:chiseled_stone_bricks") return LegacyBlockIdMeta{98, 3};
    if (id == "minecraft:iron_bars") return LegacyBlockIdMeta{101, 0};
    if (id == "minecraft:glass_pane") return LegacyBlockIdMeta{102, 0};
    if (id == "minecraft:melon") return LegacyBlockIdMeta{103, 0};
    if (id == "minecraft:brick_stairs") return LegacyBlockIdMeta{108, stairs_meta_from_state(st)};
    if (id == "minecraft:stone_brick_stairs") return LegacyBlockIdMeta{109, stairs_meta_from_state(st)};
    if (id == "minecraft:mycelium") return LegacyBlockIdMeta{110, 0};
    if (id == "minecraft:lily_pad") return LegacyBlockIdMeta{111, 0};
    if (id == "minecraft:nether_bricks") return LegacyBlockIdMeta{112, 0};
    if (id == "minecraft:nether_brick_fence") return LegacyBlockIdMeta{113, 0};
    if (id == "minecraft:nether_brick_stairs") return LegacyBlockIdMeta{114, stairs_meta_from_state(st)};
    if (id == "minecraft:enchanting_table") return LegacyBlockIdMeta{116, 0};
    if (id == "minecraft:end_stone") return LegacyBlockIdMeta{121, 0};
    if (id == "minecraft:redstone_lamp") {
        auto it = st.properties.find("lit");
        return LegacyBlockIdMeta{(it != st.properties.end() && it->second == "true") ? std::uint16_t{124} : std::uint16_t{123}, 0};
    }
    if (id == "minecraft:sandstone_stairs") return LegacyBlockIdMeta{128, stairs_meta_from_state(st)};
    if (id == "minecraft:emerald_ore") return LegacyBlockIdMeta{129, 0};
    if (id == "minecraft:emerald_block") return LegacyBlockIdMeta{133, 0};
    if (id == "minecraft:spruce_stairs") return LegacyBlockIdMeta{134, stairs_meta_from_state(st)};
    if (id == "minecraft:birch_stairs") return LegacyBlockIdMeta{135, stairs_meta_from_state(st)};
    if (id == "minecraft:jungle_stairs") return LegacyBlockIdMeta{136, stairs_meta_from_state(st)};
    if (id == "minecraft:beacon") return LegacyBlockIdMeta{138, 0};
    if (id == "minecraft:cobblestone_wall") return LegacyBlockIdMeta{139, 0};
    if (id == "minecraft:mossy_cobblestone_wall") return LegacyBlockIdMeta{139, 1};
    if (id == "minecraft:redstone_block") return LegacyBlockIdMeta{152, 0};
    if (id == "minecraft:nether_quartz_ore") return LegacyBlockIdMeta{153, 0};
    if (id == "minecraft:quartz_block") return LegacyBlockIdMeta{155, 0};
    if (id == "minecraft:chiseled_quartz_block") return LegacyBlockIdMeta{155, 1};
    if (id == "minecraft:quartz_pillar") {
        auto it = st.properties.find("axis");
        if (it != st.properties.end()) {
            if (it->second == "x") return LegacyBlockIdMeta{155, 3};
            if (it->second == "z") return LegacyBlockIdMeta{155, 4};
        }
        return LegacyBlockIdMeta{155, 2};
    }
    if (id == "minecraft:quartz_stairs") return LegacyBlockIdMeta{156, stairs_meta_from_state(st)};
    if (id == "minecraft:acacia_stairs") return LegacyBlockIdMeta{163, stairs_meta_from_state(st)};
    if (id == "minecraft:dark_oak_stairs") return LegacyBlockIdMeta{164, stairs_meta_from_state(st)};
    if (id == "minecraft:slime_block") return LegacyBlockIdMeta{165, 0};
    if (id == "minecraft:barrier") return LegacyBlockIdMeta{166, 0};
    if (id == "minecraft:prismarine") return LegacyBlockIdMeta{168, 0};
    if (id == "minecraft:prismarine_bricks") return LegacyBlockIdMeta{168, 1};
    if (id == "minecraft:dark_prismarine") return LegacyBlockIdMeta{168, 2};
    if (id == "minecraft:sea_lantern") return LegacyBlockIdMeta{169, 0};
    if (id == "minecraft:hay_block") return LegacyBlockIdMeta{170, axis_to_log_bits(st)};
    if (id == "minecraft:terracotta") return LegacyBlockIdMeta{172, 0};
    if (id == "minecraft:coal_block") return LegacyBlockIdMeta{173, 0};
    if (id == "minecraft:packed_ice") return LegacyBlockIdMeta{174, 0};
    if (id == "minecraft:red_sandstone") return LegacyBlockIdMeta{179, 0};
    if (id == "minecraft:chiseled_red_sandstone") return LegacyBlockIdMeta{179, 1};
    if (id == "minecraft:cut_red_sandstone") return LegacyBlockIdMeta{179, 2};
    if (id == "minecraft:red_sandstone_stairs") return LegacyBlockIdMeta{180, stairs_meta_from_state(st)};
    if (id == "minecraft:spruce_fence") return LegacyBlockIdMeta{188, 0};
    if (id == "minecraft:birch_fence") return LegacyBlockIdMeta{189, 0};
    if (id == "minecraft:jungle_fence") return LegacyBlockIdMeta{190, 0};
    if (id == "minecraft:dark_oak_fence") return LegacyBlockIdMeta{191, 0};
    if (id == "minecraft:acacia_fence") return LegacyBlockIdMeta{192, 0};
    if (id == "minecraft:purpur_block") return LegacyBlockIdMeta{201, 0};
    if (id == "minecraft:purpur_pillar") return LegacyBlockIdMeta{202, axis_to_log_bits(st)};
    if (id == "minecraft:purpur_stairs") return LegacyBlockIdMeta{203, stairs_meta_from_state(st)};
    if (id == "minecraft:end_stone_bricks") return LegacyBlockIdMeta{206, 0};
    if (id == "minecraft:dirt_path") return LegacyBlockIdMeta{208, 0};
    if (id == "minecraft:magma_block") return LegacyBlockIdMeta{213, 0};
    if (id == "minecraft:nether_wart_block") return LegacyBlockIdMeta{214, 0};
    if (id == "minecraft:red_nether_bricks") return LegacyBlockIdMeta{215, 0};
    if (id == "minecraft:bone_block") return LegacyBlockIdMeta{216, axis_to_log_bits(st)};
    if (id == "minecraft:structure_void") return LegacyBlockIdMeta{217, 0};
    if (id == "minecraft:observer") {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{218, six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "north")};
    }

    // Planks, logs, leaves, wooden slabs
    for (std::uint8_t i = 0; i < 6; ++i) {
        const std::string_view w = kWoodNames[i];
        if (id.size() > 10 && id.starts_with("minecraft:") && id.substr(10).starts_with(w)) {
            const std::string_view tail = id.substr(10 + w.size());
            if (tail == "_planks") return LegacyBlockIdMeta{5, i};
            if (tail == "_sapling") {
                const std::uint8_t sb = (parse_prop_int(st, "stage", 0) > 0) ? 8U : 0U;
                return LegacyBlockIdMeta{6, static_cast<std::uint8_t>(i | sb)};
            }
            if (tail == "_log") {
                const std::uint8_t ab = axis_to_log_bits(st);
                if (i < 4) return LegacyBlockIdMeta{17, static_cast<std::uint8_t>(i | ab)};
                return LegacyBlockIdMeta{162, static_cast<std::uint8_t>((i - 4) | ab)};
            }
            if (tail == "_wood") {
                if (i < 4) return LegacyBlockIdMeta{17, static_cast<std::uint8_t>(i | 0x0CU)};
                return LegacyBlockIdMeta{162, static_cast<std::uint8_t>((i - 4) | 0x0CU)};
            }
            if (tail == "_leaves") {
                const bool pers = (st.properties.find("persistent") != st.properties.end() &&
                                   st.properties.at("persistent") == "true");
                const std::uint8_t pb = pers ? 4U : 0U;
                if (i < 4) return LegacyBlockIdMeta{18, static_cast<std::uint8_t>(i | pb)};
                return LegacyBlockIdMeta{161, static_cast<std::uint8_t>((i - 4) | pb)};
            }
            if (tail == "_slab") {
                auto it = st.properties.find("type");
                if (it != st.properties.end() && it->second == "double") return LegacyBlockIdMeta{125, i};
                const std::uint8_t top = (it != st.properties.end() && it->second == "top") ? 8U : 0U;
                return LegacyBlockIdMeta{126, static_cast<std::uint8_t>(i | top)};
            }
        }
    }

    // 16-color block families
    if (int c = color_index_from_prefix(id, "_wool"); c >= 0) return LegacyBlockIdMeta{35, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_stained_glass"); c >= 0) return LegacyBlockIdMeta{95, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_terracotta"); c >= 0) return LegacyBlockIdMeta{159, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_stained_glass_pane"); c >= 0) return LegacyBlockIdMeta{160, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_carpet"); c >= 0) return LegacyBlockIdMeta{171, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_shulker_box"); c >= 0) {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{static_cast<std::uint16_t>(219 + c),
                                 six_facing_to_meta(it != st.properties.end() ? std::string_view(it->second) : "up")};
    }
    if (int c = color_index_from_prefix(id, "_glazed_terracotta"); c >= 0) {
        auto it = st.properties.find("facing");
        return LegacyBlockIdMeta{static_cast<std::uint16_t>(235 + c),
                                 swne_to_meta(it != st.properties.end() ? std::string_view(it->second) : "south")};
    }
    if (int c = color_index_from_prefix(id, "_concrete"); c >= 0) return LegacyBlockIdMeta{251, static_cast<std::uint8_t>(c)};
    if (int c = color_index_from_prefix(id, "_concrete_powder"); c >= 0) return LegacyBlockIdMeta{252, static_cast<std::uint8_t>(c)};

    return std::nullopt;
}

std::string_view legacy_biome_id_to_name(std::int32_t biome_id) noexcept {
    for (const auto& entry : kLegacyBiomes) {
        if (entry.id == biome_id) {
            return entry.name;
        }
    }
    return "minecraft:plains";
}

std::int32_t biome_name_to_legacy_id(std::string_view biome_name) noexcept {
    // Handle common legacy alias names too
    if (biome_name == "minecraft:mountains" || biome_name == "minecraft:extreme_hills") return 3;
    if (biome_name == "minecraft:snowy_tundra") return 12;
    if (biome_name == "minecraft:giant_tree_taiga") return 32;
    if (biome_name == "minecraft:wooded_mountains") return 34;
    if (biome_name == "minecraft:mesa") return 37;
    if (biome_name == "minecraft:hell") return 8;
    for (const auto& entry : kLegacyBiomes) {
        if (entry.name == biome_name) {
            return entry.id;
        }
    }
    return 1; // minecraft:plains
}

} // namespace mmep::world
