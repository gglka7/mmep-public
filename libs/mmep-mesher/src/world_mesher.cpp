// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mesher/world_mesher.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>

namespace mmep::mesher {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kInv16 = 1.0f / 16.0f;
constexpr float kOverlayEpsilon = 0.001f;

using Vec3 = std::array<float, 3>;
using Vec2 = std::array<float, 2>;

struct DirOffset {
    int dx;
    int dy;
    int dz;
};

DirOffset direction_offset(assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::Down:  return {0, -1, 0};
        case assets::Direction::Up:    return {0, 1, 0};
        case assets::Direction::North: return {0, 0, -1};
        case assets::Direction::South: return {0, 0, 1};
        case assets::Direction::West:  return {-1, 0, 0};
        case assets::Direction::East:  return {1, 0, 0};
    }
    return {0, 1, 0};
}

assets::Direction rotate_direction_x_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Up:    return assets::Direction::North;
        case assets::Direction::North: return assets::Direction::Down;
        case assets::Direction::Down:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::Up;
        default: return d;
    }
}

assets::Direction rotate_direction_y_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::North: return assets::Direction::East;
        case assets::Direction::East:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::West;
        case assets::Direction::West:  return assets::Direction::North;
        default: return d;
    }
}

assets::Direction rotate_direction_z_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Up:   return assets::Direction::East;
        case assets::Direction::East: return assets::Direction::Down;
        case assets::Direction::Down: return assets::Direction::West;
        case assets::Direction::West: return assets::Direction::Up;
        default: return d;
    }
}

assets::Direction rotate_direction(assets::Direction dir, int rot_x, int rot_y, int rot_z = 0) noexcept {
    const int steps_x = ((rot_x / 90) % 4 + 4) % 4;
    const int steps_y = ((rot_y / 90) % 4 + 4) % 4;
    const int steps_z = ((rot_z / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_x; ++i) {
        dir = rotate_direction_x_cw(dir);
    }
    for (int i = 0; i < steps_y; ++i) {
        dir = rotate_direction_y_cw(dir);
    }
    for (int i = 0; i < steps_z; ++i) {
        dir = rotate_direction_z_cw(dir);
    }
    return dir;
}

Vec3 rotate_point_element(Vec3 p, const assets::ElementRotation& rot) noexcept {
    const float ox = rot.origin[0] * kInv16;
    const float oy = rot.origin[1] * kInv16;
    const float oz = rot.origin[2] * kInv16;

    float x = p[0] - ox;
    float y = p[1] - oy;
    float z = p[2] - oz;

    if (rot.is_euler) {
        // MC 1.21.11+/26.x multi-axis Euler rotation (degrees around X, then Y, then Z)
        if (std::fabs(rot.euler_deg[0]) > 1e-5f) {
            const float rad = rot.euler_deg[0] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float ny = y * c - z * s;
            const float nz = y * s + z * c;
            y = ny;
            z = nz;
        }
        if (std::fabs(rot.euler_deg[1]) > 1e-5f) {
            const float rad = rot.euler_deg[1] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float nx = x * c + z * s;
            const float nz = -x * s + z * c;
            x = nx;
            z = nz;
        }
        if (std::fabs(rot.euler_deg[2]) > 1e-5f) {
            const float rad = rot.euler_deg[2] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float nx = x * c - y * s;
            const float ny = x * s + y * c;
            x = nx;
            y = ny;
        }
        return {x + ox, y + oy, z + oz};
    }

    const float rad = rot.angle * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float scale = (rot.rescale && std::fabs(c) > 1e-4f) ? (1.0f / std::fabs(c)) : 1.0f;

    float rx = x;
    float ry = y;
    float rz = z;
    if (rot.axis == 'x') {
        ry = (y * c - z * s) * scale;
        rz = (y * s + z * c) * scale;
    } else if (rot.axis == 'y') {
        rx = (x * c + z * s) * scale;
        rz = (-x * s + z * c) * scale;
    } else if (rot.axis == 'z') {
        rx = (x * c - y * s) * scale;
        ry = (x * s + y * c) * scale;
    }

    return {rx + ox, ry + oy, rz + oz};
}

Vec3 rotate_point_variant(Vec3 p, int rot_x, int rot_y, int rot_z = 0) noexcept {
    float x = p[0] - 0.5f;
    float y = p[1] - 0.5f;
    float z = p[2] - 0.5f;

    const int steps_x = ((rot_x / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_x; ++i) {
        const float ny = z;
        const float nz = -y;
        y = ny;
        z = nz;
    }

    const int steps_y = ((rot_y / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_y; ++i) {
        const float nx = -z;
        const float nz = x;
        x = nx;
        z = nz;
    }

    const int steps_z = ((rot_z / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_z; ++i) {
        const float nx = y;
        const float ny = -x;
        x = nx;
        y = ny;
    }

    return {x + 0.5f, y + 0.5f, z + 0.5f};
}

Vec3 compute_quad_normal(const Vec3& a, const Vec3& b, const Vec3& c) noexcept {
    const float ux = b[0] - a[0];
    const float uy = b[1] - a[1];
    const float uz = b[2] - a[2];
    const float vx = c[0] - a[0];
    const float vy = c[1] - a[1];
    const float vz = c[2] - a[2];
    const float nx = uy * vz - uz * vy;
    const float ny = uz * vx - ux * vz;
    const float nz = ux * vy - uy * vx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= 1e-6f) {
        return {0.0f, 1.0f, 0.0f};
    }
    return {nx / len, ny / len, nz / len};
}

std::array<Vec3, 4> build_face_corners(
    const Vec3& lo,
    const Vec3& hi,
    assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::Up:
            return {{{lo[0], hi[1], lo[2]}, {lo[0], hi[1], hi[2]}, {hi[0], hi[1], hi[2]}, {hi[0], hi[1], lo[2]}}};
        case assets::Direction::Down:
            return {{{lo[0], lo[1], hi[2]}, {lo[0], lo[1], lo[2]}, {hi[0], lo[1], lo[2]}, {hi[0], lo[1], hi[2]}}};
        case assets::Direction::North:
            return {{{hi[0], hi[1], lo[2]}, {hi[0], lo[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], hi[1], lo[2]}}};
        case assets::Direction::South:
            return {{{lo[0], hi[1], hi[2]}, {lo[0], lo[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], hi[1], hi[2]}}};
        case assets::Direction::West:
            return {{{lo[0], hi[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], lo[1], hi[2]}, {lo[0], hi[1], hi[2]}}};
        case assets::Direction::East:
            return {{{hi[0], hi[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], lo[1], lo[2]}, {hi[0], hi[1], lo[2]}}};
    }
    return {};
}

std::array<Vec2, 4> build_face_uvs(const std::array<float, 4>& uv16, int rotation_deg) noexcept {
    const float u0 = uv16[0] * kInv16;
    const float v0 = uv16[1] * kInv16;
    const float u1 = uv16[2] * kInv16;
    const float v1 = uv16[3] * kInv16;

    // Order corresponds to: Top-Left, Bottom-Left, Bottom-Right, Top-Right
    std::array<Vec2, 4> coords = {{{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}}};
    const int steps = ((rotation_deg / 90) % 4 + 4) % 4;
    if (steps == 0) {
        return coords;
    }
    std::array<Vec2, 4> rotated{};
    for (int i = 0; i < 4; ++i) {
        rotated[static_cast<std::size_t>(i)] = coords[static_cast<std::size_t>((i + steps) % 4)];
    }
    return rotated;
}

enum class FluidKind : std::uint8_t { None, Water, Lava };

FluidKind detect_fluid_kind(const world::BlockState& st) noexcept {
    if (st.id == "minecraft:water") {
        return FluidKind::Water;
    }
    if (st.id == "minecraft:lava") {
        return FluidKind::Lava;
    }
    if (st.id == "minecraft:seagrass" || st.id == "minecraft:tall_seagrass" ||
        st.id == "minecraft:kelp" || st.id == "minecraft:kelp_plant" ||
        st.id == "minecraft:bubble_column") {
        return FluidKind::Water;
    }
    if (auto it = st.properties.find("waterlogged"); it != st.properties.end() && it->second == "true") {
        return FluidKind::Water;
    }
    return FluidKind::None;
}

enum class TintKind : std::uint8_t {
    None = 0,
    Grass,
    Foliage,
    Water,
    SpruceFixed,
    BirchFixed,
    LilyPadFixed,
    DryFoliage,
    RedstoneWire,
    Stem,
    AttachedStem,
    FlowerbedStemOnly, // pink_petals / wildflowers: tintindex == 1 -> grass, 0 -> untinted
};

TintKind classify_block_tint(std::string_view block_id) noexcept {
    if (block_id == "minecraft:redstone_wire") {
        return TintKind::RedstoneWire;
    }
    if (block_id == "minecraft:melon_stem" || block_id == "minecraft:pumpkin_stem") {
        return TintKind::Stem;
    }
    if (block_id == "minecraft:attached_melon_stem" || block_id == "minecraft:attached_pumpkin_stem") {
        return TintKind::AttachedStem;
    }
    if (block_id == "minecraft:spruce_leaves") {
        return TintKind::SpruceFixed;
    }
    if (block_id == "minecraft:birch_leaves") {
        return TintKind::BirchFixed;
    }
    if (block_id == "minecraft:lily_pad") {
        return TintKind::LilyPadFixed;
    }
    if (block_id == "minecraft:leaf_litter") {
        return TintKind::DryFoliage;
    }
    if (block_id == "minecraft:pink_petals" || block_id == "minecraft:wildflowers") {
        return TintKind::FlowerbedStemOnly;
    }
    if (block_id == "minecraft:water" || block_id == "minecraft:water_cauldron" ||
        block_id == "minecraft:bubble_column") {
        return TintKind::Water;
    }
    if (block_id == "minecraft:oak_leaves" ||
        block_id == "minecraft:jungle_leaves" ||
        block_id == "minecraft:acacia_leaves" ||
        block_id == "minecraft:dark_oak_leaves" ||
        block_id == "minecraft:mangrove_leaves" ||
        block_id == "minecraft:vine") {
        return TintKind::Foliage;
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
        return TintKind::Grass;
    }
    // Untinted vanilla blocks that still carry tintindex in JSON (e.g. stonecutter saw, cherry_leaves,
    // pale_oak_leaves, bamboo, cauldrons) MUST stay white (untinted), matching Minecraft BlockColors!
    if (block_id.starts_with("minecraft:")) {
        return TintKind::None;
    }
    // Heuristic for modded blocks that define tintindex in their JSON models
    if (block_id.find("leaves") != std::string_view::npos || block_id.find("vine") != std::string_view::npos) {
        return TintKind::Foliage;
    }
    if (block_id.find("grass") != std::string_view::npos || block_id.find("fern") != std::string_view::npos) {
        return TintKind::Grass;
    }
    return TintKind::None;
}

int parse_small_int_prop(const world::BlockState& st, std::string_view key, int fallback = 0) noexcept {
    auto it = st.properties.find(std::string(key));
    if (it == st.properties.end() || it->second.empty()) {
        return fallback;
    }
    int val = 0;
    for (char ch : it->second) {
        if (ch < '0' || ch > '9') {
            return fallback;
        }
        val = val * 10 + (ch - '0');
        if (val > 255) {
            return fallback;
        }
    }
    return val;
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

int facing_rot_y_deg(const world::BlockState& st) noexcept {
    auto it = st.properties.find("facing");
    if (it == st.properties.end()) {
        return 0;
    }
    if (it->second == "east")  return 90;
    if (it->second == "south") return 180;
    if (it->second == "west")  return 270;
    return 0;
}

bool contains_ci_ascii(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    auto it = std::search(
        haystack.begin(),
        haystack.end(),
        needle.begin(),
        needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

bool is_invisible_technical_block(std::string_view id) noexcept {
    return id == "minecraft:light" ||
           id == "minecraft:structure_void" ||
           id == "minecraft:barrier" ||
           id == "minecraft:moving_piston";
}

bool is_leaves_block_id(std::string_view id) noexcept {
    return id.find("leaves") != std::string_view::npos;
}

bool is_plant_or_foliage_block(std::string_view id) noexcept {
    if (id.find("leaves") != std::string_view::npos ||
        id.find("flower") != std::string_view::npos ||
        id.find("tulip") != std::string_view::npos ||
        id.find("sapling") != std::string_view::npos ||
        id.find("mushroom") != std::string_view::npos ||
        id.find("fern") != std::string_view::npos ||
        id.find("vines") != std::string_view::npos ||
        id.find("coral") != std::string_view::npos) {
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
    if (id.find("glass") != std::string_view::npos ||
        id.find("ice") != std::string_view::npos ||
        id.find("slab") != std::string_view::npos ||
        id.find("stairs") != std::string_view::npos ||
        id.find("fence") != std::string_view::npos ||
        id.find("wall") != std::string_view::npos ||
        id.find("door") != std::string_view::npos ||
        id.find("gate") != std::string_view::npos ||
        id.find("bars") != std::string_view::npos ||
        id.find("rail") != std::string_view::npos ||
        id.find("carpet") != std::string_view::npos ||
        id.find("torch") != std::string_view::npos ||
        id.find("lantern") != std::string_view::npos ||
        id.find("sign") != std::string_view::npos ||
        id.find("banner") != std::string_view::npos ||
        id.find("button") != std::string_view::npos ||
        id.find("pressure_plate") != std::string_view::npos ||
        id.find("bed") != std::string_view::npos ||
        id.find("chest") != std::string_view::npos ||
        id.find("candle") != std::string_view::npos ||
        id.find("chain") != std::string_view::npos ||
        id.find("anvil") != std::string_view::npos ||
        id.find("piston") != std::string_view::npos) {
        return true;
    }
    return id == "minecraft:snow" ||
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

bool is_block_hidden_by_filter(const world::BlockState& st, const MeshOptions& options) noexcept {
    if (options.hide_plants && is_plant_or_foliage_block(st.id)) {
        return true;
    }
    if (options.hide_stone_and_deepslate &&
        (st.id == "minecraft:stone" ||
         st.id == "minecraft:deepslate" ||
         st.id == "minecraft:andesite" ||
         st.id == "minecraft:diorite" ||
         st.id == "minecraft:granite" ||
         st.id == "minecraft:tuff" ||
         st.id == "minecraft:netherrack" ||
         st.id == "minecraft:end_stone")) {
        return true;
    }
    if (!options.excluded_block_ids.empty() && options.excluded_block_ids.contains(st.id)) {
        return true;
    }
    if (!options.only_block_substring.empty() &&
        !contains_ci_ascii(st.id, options.only_block_substring)) {
        return true;
    }
    return false;
}

// Чистый процедурный цвет блока для 3D-предпросмотра без client.jar (без кислотных эмокубов)
std::array<std::uint8_t, 4> procedural_fallback_block_color(
    const world::BlockState& st,
    bool& out_use_biome_tint,
    TintKind& out_tint) noexcept {
    out_use_biome_tint = false;
    out_tint = TintKind::Grass;
    const std::string_view id = st.id;

    if (id == "minecraft:grass_block") {
        if (auto it = st.properties.find("snowy"); it != st.properties.end() && it->second == "true") {
            return {236, 242, 246, 255};
        }
        out_use_biome_tint = true;
        out_tint = TintKind::Grass;
        return {196, 196, 196, 255};
    }
    if (id.find("leaves") != std::string_view::npos) {
        out_use_biome_tint = true;
        out_tint = classify_block_tint(id);
        return {172, 172, 172, 255};
    }
    if (id == "minecraft:grass" || id == "minecraft:short_grass" ||
        id == "minecraft:tall_grass" || id == "minecraft:fern" || id == "minecraft:vine") {
        out_use_biome_tint = true;
        out_tint = TintKind::Foliage;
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
    if (id.find("brick") != std::string_view::npos || id.find("terracotta") != std::string_view::npos ||
        id.find("granite") != std::string_view::npos) {
        return {156, 98, 82, 255};
    }
    if (id.find("netherrack") != std::string_view::npos || id.find("nether_brick") != std::string_view::npos) {
        return {116, 52, 52, 255};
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

    // Детерминированный приглушённый оттенок для модовых / прочих блоков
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

struct BatchKey {
    std::uint32_t texture_index = 0;
    assets::AlphaClass bucket = assets::AlphaClass::Opaque;

    [[nodiscard]] friend bool operator==(const BatchKey&, const BatchKey&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const BatchKey&, const BatchKey&) noexcept = default;
};

class BatchCollector {
public:
    BatchCollector(assets::TextureRegistry& textures, MeshResult& out)
        : textures_(textures), out_(out) {}

    std::uint32_t intern_texture(const std::string& tex_id, assets::AlphaClass& out_bucket) {
        if (auto it = tex_to_index_.find(tex_id); it != tex_to_index_.end()) {
            out_bucket = tex_buckets_[it->second];
            return it->second;
        }
        assets::AlphaClass cls = assets::AlphaClass::Opaque;
        if (!tex_id.empty()) {
            if (auto loaded = textures_.load_texture(tex_id)) {
                cls = loaded.value()->alpha_class;
            }
        }
        const auto idx = static_cast<std::uint32_t>(out_.texture_ids.size());
        out_.texture_ids.push_back(tex_id);
        tex_buckets_.push_back(cls);
        tex_to_index_.emplace(tex_id, idx);
        out_bucket = cls;
        return idx;
    }

    MeshBatch& get_batch(std::uint32_t tex_idx, assets::AlphaClass bucket) {
        const BatchKey key{tex_idx, bucket};
        if (auto it = batch_map_.find(key); it != batch_map_.end()) {
            return out_.batches[it->second];
        }
        const std::size_t idx = out_.batches.size();
        MeshBatch batch;
        batch.texture_index = tex_idx;
        batch.bucket = bucket;
        out_.batches.push_back(std::move(batch));
        batch_map_.emplace(key, idx);
        return out_.batches[idx];
    }

    void emit_quad(
        const std::string& tex_id,
        std::optional<assets::AlphaClass> bucket_override,
        const std::array<Vec3, 4>& positions,
        const Vec3& normal,
        const std::array<Vec2, 4>& uvs,
        std::array<std::uint8_t, 4> color) {
        assets::AlphaClass bucket = assets::AlphaClass::Opaque;
        const std::uint32_t tex_idx = intern_texture(tex_id, bucket);
        if (bucket_override.has_value()) {
            bucket = *bucket_override;
        }

        MeshBatch& batch = get_batch(tex_idx, bucket);
        const auto base = static_cast<std::uint32_t>(batch.vertices.size());
        for (std::size_t i = 0; i < 4; ++i) {
            batch.vertices.push_back(MeshVertex{positions[i], normal, uvs[i], color});
        }
        batch.indices.push_back(base + 0);
        batch.indices.push_back(base + 1);
        batch.indices.push_back(base + 2);
        batch.indices.push_back(base + 0);
        batch.indices.push_back(base + 2);
        batch.indices.push_back(base + 3);

        ++out_.stats.faces_emitted;
        out_.stats.total_triangles += 2;
    }

    void emit_triangle(
        const std::string& tex_id,
        const std::array<Vec3, 3>& positions,
        const std::array<Vec3, 3>& normals,
        const std::array<Vec2, 3>& uvs,
        std::array<std::uint8_t, 4> color) {
        assets::AlphaClass bucket = assets::AlphaClass::Opaque;
        const std::uint32_t tex_idx = intern_texture(tex_id, bucket);
        MeshBatch& batch = get_batch(tex_idx, bucket);
        const auto base = static_cast<std::uint32_t>(batch.vertices.size());
        for (std::size_t i = 0; i < 3; ++i) {
            batch.vertices.push_back(MeshVertex{positions[i], normals[i], uvs[i], color});
            batch.indices.push_back(base + static_cast<std::uint32_t>(i));
        }
        ++out_.stats.faces_emitted;
        ++out_.stats.total_triangles;
    }

private:
    assets::TextureRegistry& textures_;
    MeshResult& out_;
    std::unordered_map<std::string, std::uint32_t> tex_to_index_;
    std::vector<assets::AlphaClass> tex_buckets_;
    std::map<BatchKey, std::size_t> batch_map_;
};

} // namespace

io::Result<MeshResult> mesh_snapshot_box(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options) {
    if (snapshot.block_interner == nullptr || snapshot.biome_interner == nullptr) {
        return io::make_error("ChunkGridSnapshot missing block/biome interners");
    }
    const auto& block_interner = *snapshot.block_interner;
    const auto& biome_interner = *snapshot.biome_interner;
    const auto& chunk_cache = snapshot.chunks;

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    MeshResult result;
    if (options.center_xz_origin) {
        result.origin = world::BlockPos{(x0 + x1) / 2, y0, (z0 + z1) / 2};
    } else {
        result.origin = world::BlockPos{x0, y0, z0};
    }

    auto get_block_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::RuntimeStateId {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end() || it->second == nullptr) {
            return world::kAirStateId;
        }
        return it->second->get_block(
            world::block_local_in_section(wx), wy, world::block_local_in_section(wz));
    };

    auto get_biome_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::BiomeId {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end() || it->second == nullptr) {
            return world::kDefaultBiomeId;
        }
        return it->second->get_biome(
            world::block_local_in_section(wx), wy, world::block_local_in_section(wz));
    };

    // Per-RuntimeStateId opacity cache (for fast O(1) neighbor occlusion checks)
    std::unordered_map<world::RuntimeStateId, bool> full_opaque_cache;
    auto is_full_opaque_occluder = [&](world::RuntimeStateId sid) -> bool {
        if (sid == world::kAirStateId) {
            return false;
        }
        if (auto it = full_opaque_cache.find(sid); it != full_opaque_cache.end()) {
            return it->second;
        }
        const auto& st = block_interner.get(sid);
        if (st.is_air() ||
            detect_fluid_kind(st) != FluidKind::None ||
            is_block_hidden_by_filter(st, options)) {
            full_opaque_cache.emplace(sid, false);
            return false;
        }
        const auto app = models.resolve(st.id, st.properties, 0);
        bool opaque = app.is_full_opaque_cube;
        if (app.is_missing_fallback) {
            // КРИТИЧНО: прокси-куб для блоков без client.jar является полным непрозрачным кубом,
            // иначе подземные блоки (камень/сланец) излучают все 6 граней и взрывают сцену в 75x!
            opaque = options.emit_missing_cubes && !is_known_non_opaque_fallback(st.id);
        } else if (opaque && !app.parts.empty()) {
            // Verify the primary block texture is actually Opaque (excludes glass, leaves, ice, force_translucent)
            for (const auto& elem : app.parts.front().model->elements) {
                for (const auto& f : elem.faces) {
                    if (f.has_value() && !f->texture.empty()) {
                        if (f->force_translucent) {
                            opaque = false;
                        } else if (auto t = textures.load_texture(f->texture)) {
                            if (t.value()->alpha_class != assets::AlphaClass::Opaque) {
                                opaque = false;
                            }
                        }
                        break;
                    }
                }
                if (!opaque) {
                    break;
                }
            }
        }
        full_opaque_cache.emplace(sid, opaque);
        return opaque;
    };

    auto sample_blended_tint = [&](std::int32_t wx,
                                   std::int32_t wy,
                                   std::int32_t wz,
                                   TintKind kind,
                                   const world::BlockState* st_opt = nullptr,
                                   int face_tintindex = 0)
        -> std::array<std::uint8_t, 4> {
        if (kind == TintKind::None)         return {255, 255, 255, 255};
        if (kind == TintKind::SpruceFixed)  return {0x61, 0x99, 0x61, 255};
        if (kind == TintKind::BirchFixed)   return {0x80, 0xA7, 0x55, 255};
        if (kind == TintKind::LilyPadFixed) return {0x20, 0x80, 0x30, 255};
        if (kind == TintKind::DryFoliage)   return {0xA3, 0x75, 0x46, 255};
        if (kind == TintKind::AttachedStem) return {0xE0, 0xC7, 0x1C, 255};
        if (kind == TintKind::RedstoneWire) {
            return redstone_power_tint(st_opt ? parse_small_int_prop(*st_opt, "power", 0) : 0);
        }
        if (kind == TintKind::Stem) {
            return stem_age_tint(st_opt ? parse_small_int_prop(*st_opt, "age", 0) : 0);
        }
        if (kind == TintKind::FlowerbedStemOnly) {
            if (face_tintindex != 1) {
                return {255, 255, 255, 255};
            }
            kind = TintKind::Grass;
        }

        const int r = std::max(0, options.biome_blend_radius);
        std::uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                const auto bid = get_biome_fast(wx + dx, wy, wz + dz);
                const auto& bname = biome_interner.get(bid);
                const auto bc = biomes.get_colors(bname);
                const assets::RgbColor c = (kind == TintKind::Foliage)
                    ? bc.foliage
                    : ((kind == TintKind::Water) ? bc.water : bc.grass);
                sr += c.r;
                sg += c.g;
                sb += c.b;
                ++cnt;
            }
        }
        if (cnt == 0) {
            return {255, 255, 255, 255};
        }
        return {
            static_cast<std::uint8_t>(sr / cnt),
            static_cast<std::uint8_t>(sg / cnt),
            static_cast<std::uint8_t>(sb / cnt),
            255
        };
    };

    // Fast Surface-Only mode for giant multi-hundred/multi-thousand chunk areas
    const std::size_t box_w = static_cast<std::size_t>(x1 - x0 + 1);
    const std::size_t box_h = static_cast<std::size_t>(y1 - y0 + 1);
    const std::size_t box_l = static_cast<std::size_t>(z1 - z0 + 1);

    std::vector<std::int32_t> surface_top_any;
    std::vector<std::int32_t> surface_top_opaque;
    const std::size_t surf_stride_x = box_w + 2;
    const std::size_t surf_stride_z = box_l + 2;

    if (options.surface_only) {
        const std::int32_t kNoBlock = y0 - 1;
        const std::int32_t scan_y_hi = options.surface_skip_nether_ceiling
            ? std::min<std::int32_t>(y1, 126)
            : y1;
        surface_top_any.assign(surf_stride_x * surf_stride_z, kNoBlock);
        surface_top_opaque.assign(surf_stride_x * surf_stride_z, kNoBlock);

        for (std::size_t gz = 0; gz < surf_stride_z; ++gz) {
            const std::int32_t wz = z0 - 1 + static_cast<std::int32_t>(gz);
            const std::int32_t cz = world::block_to_chunk(wz);
            const int lz = world::block_local_in_section(wz);
            for (std::size_t gx = 0; gx < surf_stride_x; ++gx) {
                const std::int32_t wx = x0 - 1 + static_cast<std::int32_t>(gx);
                const std::int32_t cx = world::block_to_chunk(wx);
                const int lx = world::block_local_in_section(wx);
                auto cit = chunk_cache.find(world::ChunkPos{cx, cz});
                if (cit == chunk_cache.end() || cit->second == nullptr) {
                    continue;
                }
                const world::ChunkData& ch = *cit->second;
                std::int32_t top_any = kNoBlock;
                std::int32_t top_op = kNoBlock;
                bool passed_ceiling = !options.surface_skip_nether_ceiling;

                for (auto sit = ch.sections.rbegin(); sit != ch.sections.rend(); ++sit) {
                    const auto& sec = sit->second;
                    if (!sec || !sec->has_block_states()) {
                        continue;
                    }
                    const std::int32_t base_y = static_cast<std::int32_t>(sit->first) * 16;
                    if (base_y > scan_y_hi || base_y + 15 < y0) {
                        continue;
                    }
                    if (sec->is_uniform_blocks()) {
                        const auto only = sec->block_palette().empty()
                            ? world::kAirStateId
                            : sec->block_palette()[0];
                        const bool is_empty =
                            (only == world::kAirStateId) ||
                            block_interner.get(only).is_air() ||
                            is_invisible_technical_block(block_interner.get(only).id) ||
                            is_block_hidden_by_filter(block_interner.get(only), options);
                        if (is_empty) {
                            passed_ceiling = true;
                            continue;
                        }
                        if (!passed_ceiling) {
                            continue;
                        }
                        const std::int32_t top_in_sec = std::min(scan_y_hi, base_y + 15);
                        if (top_any < top_in_sec) {
                            top_any = top_in_sec;
                        }
                        if (is_full_opaque_occluder(only)) {
                            top_op = top_in_sec;
                            break;
                        }
                        continue;
                    }
                    const int ly_hi = std::min<int>(15, static_cast<int>(scan_y_hi - base_y));
                    const int ly_lo = std::max<int>(0, static_cast<int>(y0 - base_y));
                    bool hit_opaque = false;
                    for (int ly = ly_hi; ly >= ly_lo; --ly) {
                        const auto sid = sec->get_block(lx, ly, lz);
                        const bool is_empty =
                            (sid == world::kAirStateId) ||
                            block_interner.get(sid).is_air() ||
                            is_invisible_technical_block(block_interner.get(sid).id) ||
                            is_block_hidden_by_filter(block_interner.get(sid), options);
                        if (is_empty) {
                            passed_ceiling = true;
                            continue;
                        }
                        if (!passed_ceiling) {
                            continue;
                        }
                        const std::int32_t wy = base_y + ly;
                        if (top_any < wy) {
                            top_any = wy;
                        }
                        if (is_full_opaque_occluder(sid)) {
                            top_op = wy;
                            hit_opaque = true;
                            break;
                        }
                    }
                    if (hit_opaque) {
                        break;
                    }
                }
                const std::size_t idx = gz * surf_stride_x + gx;
                surface_top_any[idx] = top_any;
                surface_top_opaque[idx] = (top_op >= y0) ? top_op : top_any;
            }
        }
    }

    // Optional Cave Culling: 6-neighbor BFS through non-opaque cells starting from sky/open air
    const bool use_cave_cull = options.cull_caves && !options.surface_only;
    std::vector<std::uint8_t> cave_reachable;
    std::vector<std::uint8_t> cave_solid;

    auto cell_index = [&](std::size_t lx, std::size_t ly, std::size_t lz) noexcept -> std::size_t {
        return (ly * box_l + lz) * box_w + lx;
    };

    if (use_cave_cull) {
        const std::size_t total_cells = box_w * box_h * box_l;
        cave_solid.assign(total_cells, 0);
        cave_reachable.assign(total_cells, 0);

        for (std::size_t ly = 0; ly < box_h; ++ly) {
            for (std::size_t lz = 0; lz < box_l; ++lz) {
                for (std::size_t lx = 0; lx < box_w; ++lx) {
                    const auto sid = get_block_fast(
                        x0 + static_cast<std::int32_t>(lx),
                        y0 + static_cast<std::int32_t>(ly),
                        z0 + static_cast<std::int32_t>(lz));
                    if (is_full_opaque_occluder(sid)) {
                        cave_solid[cell_index(lx, ly, lz)] = 1;
                    }
                }
            }
        }

        std::queue<std::array<std::size_t, 3>> q;
        auto seed_cell = [&](std::size_t lx, std::size_t ly, std::size_t lz) {
            const std::size_t idx = cell_index(lx, ly, lz);
            if (!cave_solid[idx] && !cave_reachable[idx]) {
                cave_reachable[idx] = 1;
                q.push({lx, ly, lz});
            }
        };

        // Seed from top sky layer first
        for (std::size_t lz = 0; lz < box_l; ++lz) {
            for (std::size_t lx = 0; lx < box_w; ++lx) {
                seed_cell(lx, box_h - 1, lz);
            }
        }
        // Fallback if top layer is completely solid (e.g. closed interior room selection)
        if (q.empty()) {
            for (std::size_t ly = 0; ly < box_h; ++ly) {
                for (std::size_t lx = 0; lx < box_w; ++lx) {
                    seed_cell(lx, ly, 0);
                    seed_cell(lx, ly, box_l - 1);
                }
                for (std::size_t lz = 0; lz < box_l; ++lz) {
                    seed_cell(0, ly, lz);
                    seed_cell(box_w - 1, ly, lz);
                }
            }
        }

        while (!q.empty()) {
            const auto [cx, cy, cz] = q.front();
            q.pop();
            if (cx > 0)         seed_cell(cx - 1, cy, cz);
            if (cx + 1 < box_w) seed_cell(cx + 1, cy, cz);
            if (cy > 0)         seed_cell(cx, cy - 1, cz);
            if (cy + 1 < box_h) seed_cell(cx, cy + 1, cz);
            if (cz > 0)         seed_cell(cx, cy, cz - 1);
            if (cz + 1 < box_l) seed_cell(cx, cy, cz + 1);
        }
    }

    BatchCollector collector(textures, result);
    const bool has_water_tex = textures.load_texture("minecraft:block/water_still").ok();
    const bool has_lava_tex = textures.load_texture("minecraft:block/lava_still").ok();

    for (std::int32_t wz = z0; wz <= z1; ++wz) {
        const std::size_t gz = static_cast<std::size_t>(wz - z0 + 1);
        for (std::int32_t wx = x0; wx <= x1; ++wx) {
            std::int32_t col_y0 = y0;
            std::int32_t col_y1 = y1;
            if (options.surface_only) {
                const std::size_t gx = static_cast<std::size_t>(wx - x0 + 1);
                const std::int32_t top_any = surface_top_any[gz * surf_stride_x + gx];
                const std::int32_t n_w = surface_top_opaque[gz * surf_stride_x + (gx - 1)];
                const std::int32_t n_e = surface_top_opaque[gz * surf_stride_x + (gx + 1)];
                const std::int32_t n_n = surface_top_opaque[(gz - 1) * surf_stride_x + gx];
                const std::int32_t n_s = surface_top_opaque[(gz + 1) * surf_stride_x + gx];
                const std::int32_t margin = std::max(1, options.surface_margin_below);
                if (top_any < y0) {
                    if (!options.surface_skip_nether_ceiling) {
                        continue;
                    }
                    // В Незере колонка сплошной стены рядом с пещерой: рендерим её на высоту проёма
                    std::int32_t min_n = y1;
                    bool has_open_neighbor = false;
                    for (const std::int32_t nh : {n_w, n_e, n_n, n_s}) {
                        if (nh >= y0) {
                            min_n = std::min(min_n, nh);
                            has_open_neighbor = true;
                        }
                    }
                    if (!has_open_neighbor) {
                        continue;
                    }
                    col_y0 = std::max(y0, min_n - margin);
                    col_y1 = std::min<std::int32_t>(y1, 122);
                } else {
                    std::int32_t min_op = surface_top_opaque[gz * surf_stride_x + gx];
                    if (n_w >= y0) min_op = std::min(min_op, n_w);
                    if (n_e >= y0) min_op = std::min(min_op, n_e);
                    if (n_n >= y0) min_op = std::min(min_op, n_n);
                    if (n_s >= y0) min_op = std::min(min_op, n_s);
                    col_y0 = std::max(y0, min_op - margin);
                    col_y1 = std::min(y1, top_any);
                }
            }
            for (std::int32_t wy = col_y0; wy <= col_y1; ++wy) {
                ++result.stats.blocks_visited;
                const auto sid = get_block_fast(wx, wy, wz);
                if (sid == world::kAirStateId) {
                    continue;
                }
                const auto& st = block_interner.get(sid);
                if (st.is_air() || is_block_hidden_by_filter(st, options)) {
                    continue;
                }
                ++result.stats.non_air_blocks;

                if (use_cave_cull) {
                    const auto clx = static_cast<std::size_t>(wx - x0);
                    const auto cly = static_cast<std::size_t>(wy - y0);
                    const auto clz = static_cast<std::size_t>(wz - z0);
                    const std::size_t cidx = cell_index(clx, cly, clz);
                    bool visible = false;
                    if (!cave_solid[cidx]) {
                        visible = (cave_reachable[cidx] != 0);
                    } else if (cly + 1 == box_h) {
                        visible = true;
                    } else {
                        if (clx > 0 && cave_reachable[cell_index(clx - 1, cly, clz)])         visible = true;
                        else if (clx + 1 < box_w && cave_reachable[cell_index(clx + 1, cly, clz)]) visible = true;
                        else if (cly > 0 && cave_reachable[cell_index(clx, cly - 1, clz)])         visible = true;
                        else if (cly + 1 < box_h && cave_reachable[cell_index(clx, cly + 1, clz)]) visible = true;
                        else if (clz > 0 && cave_reachable[cell_index(clx, cly, clz - 1)])         visible = true;
                        else if (clz + 1 < box_l && cave_reachable[cell_index(clx, cly, clz + 1)]) visible = true;
                    }
                    if (!visible) {
                        continue;
                    }
                }

                const float bx = static_cast<float>(wx - result.origin.x);
                const float by = static_cast<float>(wy - result.origin.y);
                const float bz = static_cast<float>(wz - result.origin.z);

                const FluidKind fluid = detect_fluid_kind(st);
                const bool pure_fluid = (st.id == "minecraft:water" || st.id == "minecraft:lava");

                // 1. Fluid volume (water, lava, waterlogged=true, seagrass/kelp)
                if (options.include_fluids && fluid != FluidKind::None) {
                    const auto above_sid = get_block_fast(wx, wy + 1, wz);
                    const bool same_above = (above_sid != world::kAirStateId) &&
                        (detect_fluid_kind(block_interner.get(above_sid)) == fluid);
                    const float top_y = same_above ? 1.0f : (14.0f * kInv16);
                    const std::string raw_ftex = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_still"
                        : "minecraft:block/lava_still";
                    const bool has_fluid_tex = (fluid == FluidKind::Water) ? has_water_tex : has_lava_tex;
                    const std::string ftex =
                        (has_fluid_tex || !options.colorize_missing_blocks) ? raw_ftex : "mmep:solid_fallback";
                    const assets::AlphaClass fbucket = (fluid == FluidKind::Water)
                        ? assets::AlphaClass::Translucent
                        : assets::AlphaClass::Opaque;
                    auto fcolor = (fluid == FluidKind::Water)
                        ? sample_blended_tint(wx, wy, wz, TintKind::Water)
                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                    if (!has_fluid_tex && options.colorize_missing_blocks) {
                        if (fluid == FluidKind::Water) {
                            fcolor[3] = 175;
                        } else {
                            fcolor = {232, 108, 36, 255};
                        }
                    }

                    // Micro-inset water inside waterlogged blocks so translucent water faces never
                    // Z-fight ("shimmer") against coplanar copper_grate/trapdoor/slab/wall faces.
                    const float inset = pure_fluid ? 0.0f : 0.003f;
                    const Vec3 lo{inset, inset, inset};
                    const Vec3 hi{1.0f - inset, same_above ? (1.0f - inset) : top_y, 1.0f - inset};
                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};

                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        const auto off = direction_offset(dir);
                        const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                        if (options.face_culling && n_sid != world::kAirStateId) {
                            if (detect_fluid_kind(block_interner.get(n_sid)) == fluid ||
                                is_full_opaque_occluder(n_sid)) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                        }
                        auto corners = build_face_corners(lo, hi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        const Vec3 n{static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                        collector.emit_quad(ftex, fbucket, corners, n, full_uv, fcolor);
                    }
                    if (pure_fluid) {
                        continue;
                    }
                }

                // 2. Standard JSON / Forge OBJ block models
                const auto pos_hash = assets::hash_block_position(wx, wy, wz);
                const auto app = models.resolve(st.id, st.properties, pos_hash);
                if (app.is_missing_fallback) {
                    if (is_invisible_technical_block(st.id)) {
                        continue;
                    }
                    ++result.stats.missing_model_blocks;
                    ++result.stats.missing_block_counts[st.id];
                    if (!options.emit_missing_cubes) {
                        continue;
                    }
                    const bool use_colorized = options.colorize_missing_blocks;
                    bool use_biome = false;
                    TintKind tk = TintKind::Grass;
                    std::array<std::uint8_t, 4> col = use_colorized
                        ? procedural_fallback_block_color(st, use_biome, tk)
                        : std::array<std::uint8_t, 4>{255, 0, 255, 255};
                    if (use_colorized && use_biome) {
                        const auto tint = sample_blended_tint(wx, wy, wz, tk);
                        col[0] = static_cast<std::uint8_t>((static_cast<unsigned>(col[0]) * tint[0]) / 255U);
                        col[1] = static_cast<std::uint8_t>((static_cast<unsigned>(col[1]) * tint[1]) / 255U);
                        col[2] = static_cast<std::uint8_t>((static_cast<unsigned>(col[2]) * tint[2]) / 255U);
                    }
                    const std::string fallback_tex = use_colorized ? "mmep:solid_fallback" : "mmep:missing";
                    const assets::AlphaClass fallback_bucket =
                        (col[3] < 250) ? assets::AlphaClass::Translucent : assets::AlphaClass::Opaque;

                    const Vec3 lo{0.0f, 0.0f, 0.0f};
                    const Vec3 hi{1.0f, 1.0f, 1.0f};
                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        const auto off = direction_offset(dir);
                        const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                        if (options.face_culling && n_sid != world::kAirStateId) {
                            if (is_full_opaque_occluder(n_sid) || n_sid == sid) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                        }
                        auto corners = build_face_corners(lo, hi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        collector.emit_quad(
                            fallback_tex,
                            fallback_bucket,
                            corners,
                            {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)},
                            full_uv,
                            col);
                    }
                    continue;
                }

                const TintKind tint_kind = classify_block_tint(st.id);

                bool emitted_any_model_geo = false;
                std::string builtin_particle_tex;

                for (const auto& part : app.parts) {
                    if (!part.model) {
                        continue;
                    }
                    const auto& model = *part.model;
                    if (builtin_particle_tex.empty()) {
                        if (auto pit = model.textures.find("particle"); pit != model.textures.end()) {
                            builtin_particle_tex = pit->second;
                        }
                    }

                    // 2a. Custom Forge/NeoForge OBJ triangles
                    for (const auto& tri : model.obj_triangles) {
                        emitted_any_model_geo = true;
                        std::array<Vec3, 3> tp{};
                        std::array<Vec3, 3> tn{};
                        for (std::size_t k = 0; k < 3; ++k) {
                            Vec3 p = rotate_point_variant(tri.pos[k], part.rot_x, part.rot_y, part.rot_z);
                            tp[k] = {p[0] + bx, p[1] + by, p[2] + bz};
                            Vec3 n = rotate_point_variant(
                                {tri.normal[k][0] + 0.5f, tri.normal[k][1] + 0.5f, tri.normal[k][2] + 0.5f},
                                part.rot_x, part.rot_y, part.rot_z);
                            tn[k] = {n[0] - 0.5f, n[1] - 0.5f, n[2] - 0.5f};
                        }
                        std::string tex_id;
                        if (auto it = model.textures.find(tri.material); it != model.textures.end()) {
                            tex_id = it->second;
                        } else if (auto pit = model.textures.find("particle"); pit != model.textures.end()) {
                            tex_id = pit->second;
                        }
                        collector.emit_triangle(tex_id, tp, tn, tri.uv, {255, 255, 255, 255});
                    }

                    // 2b. Standard cuboid elements
                    for (std::size_t elem_idx = 0; elem_idx < model.elements.size(); ++elem_idx) {
                        emitted_any_model_geo = true;
                        const auto& elem = model.elements[elem_idx];
                        const Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                        const Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};

                        for (int di = 0; di < 6; ++di) {
                            const auto& face_opt = elem.faces[static_cast<std::size_t>(di)];
                            if (!face_opt.has_value()) {
                                continue;
                            }
                            const auto& face = *face_opt;
                            const auto base_dir = static_cast<assets::Direction>(di);

                            // Face culling against rotated neighbor direction
                            if (options.face_culling && face.cullface.has_value()) {
                                const auto world_cull_dir = rotate_direction(
                                    *face.cullface, part.rot_x, part.rot_y, part.rot_z);
                                const auto off = direction_offset(world_cull_dir);
                                const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                                if (n_sid != world::kAirStateId) {
                                    bool culled = is_full_opaque_occluder(n_sid);
                                    // Cull internal faces between identical glass/ice/translucent blocks,
                                    // but keep internal faces between leaves blocks (matches Minecraft Fancy leaves).
                                    if (!culled && app.is_full_opaque_cube && !is_leaves_block_id(st.id)) {
                                        const auto& n_st = block_interner.get(n_sid);
                                        if (n_st.id == st.id) {
                                            culled = true;
                                        }
                                    }
                                    if (culled) {
                                        ++result.stats.faces_culled;
                                        continue;
                                    }
                                }
                            }

                            auto corners = build_face_corners(lo, hi, base_dir);
                            for (auto& p : corners) {
                                if (elem.rotation.has_value()) {
                                    p = rotate_point_element(p, *elem.rotation);
                                }
                                p = rotate_point_variant(p, part.rot_x, part.rot_y, part.rot_z);
                            }

                            Vec3 normal = compute_quad_normal(corners[0], corners[1], corners[2]);
                            Vec3 shading_normal = normal;
                            if (elem.shade_direction_override.has_value()) {
                                const auto ov_dir = rotate_direction(
                                    *elem.shade_direction_override, part.rot_x, part.rot_y, part.rot_z);
                                const auto ov = direction_offset(ov_dir);
                                shading_normal = {
                                    static_cast<float>(ov.dx),
                                    static_cast<float>(ov.dy),
                                    static_cast<float>(ov.dz)
                                };
                            } else if (!elem.shade) {
                                shading_normal = {0.0f, 1.0f, 0.0f};
                            }

                            // Micro-offset coplanar overlay faces (grass side overlay) and zero-thickness decals/posters
                            const bool is_overlay = (elem_idx > 0 && face.tintindex >= 0 && tint_kind != TintKind::None);
                            const bool is_zero_thick_plane =
                                (std::fabs(hi[0] - lo[0]) < 1e-4f) ||
                                (std::fabs(hi[1] - lo[1]) < 1e-4f) ||
                                (std::fabs(hi[2] - lo[2]) < 1e-4f);
                            const float push = (is_overlay || is_zero_thick_plane) ? kOverlayEpsilon : 0.0f;
                            for (auto& p : corners) {
                                p[0] += bx + normal[0] * push;
                                p[1] += by + normal[1] * push;
                                p[2] += bz + normal[2] * push;
                            }

                            const auto uvs = build_face_uvs(face.uv, face.rotation);
                            const auto color = (face.tintindex >= 0 && tint_kind != TintKind::None)
                                ? sample_blended_tint(wx, wy, wz, tint_kind, &st, face.tintindex)
                                : std::array<std::uint8_t, 4>{255, 255, 255, 255};

                            const std::optional<assets::AlphaClass> alpha_override =
                                face.force_translucent
                                    ? std::optional<assets::AlphaClass>(assets::AlphaClass::Translucent)
                                    : std::nullopt;
                            collector.emit_quad(face.texture, alpha_override, corners, shading_normal, uvs, color);
                        }
                    }
                }

                // 2c. Builtin BlockEntity-rendered blocks whose JSON model has only a particle texture
                // (chests, copper chests, copper golem statues, shulker boxes, decorated pots, conduits, signs, banners, heads).
                if (!emitted_any_model_geo &&
                    !is_invisible_technical_block(st.id) &&
                    !builtin_particle_tex.empty()) {
                    const std::string_view bid = st.id;
                    const int rot_y = facing_rot_y_deg(st);
                    auto emit_builtin_box = [&](std::array<float, 3> from16,
                                                std::array<float, 3> to16,
                                                const std::string& tex,
                                                std::array<std::uint8_t, 4> col = {255, 255, 255, 255}) {
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        for (int di = 0; di < 6; ++di) {
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                if (rot_y != 0) {
                                    p = rotate_point_variant(p, 0, rot_y, 0);
                                }
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                            const std::array<Vec2, 4> uvs = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                            collector.emit_quad(tex, std::nullopt, corners, n, uvs, col);
                        }
                    };

                    if (bid.find("chest") != std::string_view::npos) {
                        emit_builtin_box({1.0f, 0.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, builtin_particle_tex);
                        emit_builtin_box({7.0f, 7.0f, 0.0f}, {9.0f, 11.0f, 1.0f}, builtin_particle_tex, {220, 210, 170, 255});
                    } else if (bid.find("shulker_box") != std::string_view::npos) {
                        emit_builtin_box({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, builtin_particle_tex);
                    } else if (bid.find("copper_golem_statue") != std::string_view::npos) {
                        emit_builtin_box({3.0f, 0.0f, 3.0f}, {13.0f, 10.0f, 13.0f}, builtin_particle_tex);
                        emit_builtin_box({4.5f, 10.0f, 4.5f}, {11.5f, 15.5f, 11.5f}, builtin_particle_tex);
                        emit_builtin_box({7.0f, 15.5f, 7.0f}, {9.0f, 18.0f, 9.0f}, builtin_particle_tex);
                    } else if (bid == "minecraft:decorated_pot") {
                        emit_builtin_box({1.0f, 0.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, builtin_particle_tex);
                        emit_builtin_box({4.0f, 14.0f, 4.0f}, {12.0f, 16.0f, 12.0f}, builtin_particle_tex);
                    } else if (bid == "minecraft:conduit") {
                        emit_builtin_box({5.0f, 5.0f, 5.0f}, {11.0f, 11.0f, 11.0f}, builtin_particle_tex);
                    } else if (bid.find("hanging_sign") != std::string_view::npos) {
                        emit_builtin_box({1.0f, 2.0f, 7.0f}, {15.0f, 12.0f, 9.0f}, builtin_particle_tex);
                    } else if (bid.find("wall_sign") != std::string_view::npos) {
                        emit_builtin_box({0.0f, 4.5f, 14.5f}, {16.0f, 12.5f, 16.0f}, builtin_particle_tex);
                    } else if (bid.find("sign") != std::string_view::npos) {
                        emit_builtin_box({7.0f, 0.0f, 7.0f}, {9.0f, 9.0f, 9.0f}, builtin_particle_tex);
                        emit_builtin_box({0.0f, 9.0f, 7.0f}, {16.0f, 17.0f, 9.0f}, builtin_particle_tex);
                    } else if (bid.find("banner") != std::string_view::npos) {
                        emit_builtin_box({1.0f, 0.0f, 7.0f}, {15.0f, 16.0f, 9.0f}, builtin_particle_tex);
                    } else if (bid.find("wall_skull") != std::string_view::npos ||
                               bid.find("wall_head") != std::string_view::npos) {
                        emit_builtin_box({4.0f, 4.0f, 8.0f}, {12.0f, 12.0f, 16.0f}, builtin_particle_tex);
                    } else if (bid.find("skull") != std::string_view::npos ||
                               bid.find("head") != std::string_view::npos) {
                        emit_builtin_box({4.0f, 0.0f, 4.0f}, {12.0f, 8.0f, 12.0f}, builtin_particle_tex);
                    } else if (bid == "minecraft:end_portal") {
                        emit_builtin_box({0.0f, 4.0f, 0.0f}, {16.0f, 12.0f, 16.0f}, builtin_particle_tex, {28, 36, 56, 255});
                    } else if (bid == "minecraft:end_gateway") {
                        emit_builtin_box({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, builtin_particle_tex, {28, 36, 56, 255});
                    }
                }
            }
        }
    }

    return result;
}

io::Result<MeshResult> mesh_world_box(
    world::WorldSession& session,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options) {
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const int border = std::max(1, options.biome_blend_radius);
    const std::int32_t cx_min = world::block_to_chunk(x0 - border);
    const std::int32_t cx_max = world::block_to_chunk(x1 + border);
    const std::int32_t cz_min = world::block_to_chunk(z0 - border);
    const std::int32_t cz_max = world::block_to_chunk(z1 + border);

    ChunkGridSnapshot snapshot{};
    snapshot.block_interner = &session.block_interner();
    snapshot.biome_interner = &session.biome_interner();
    for (std::int32_t cz = cz_min; cz <= cz_max; ++cz) {
        for (std::int32_t cx = cx_min; cx <= cx_max; ++cx) {
            auto c_res = session.get_chunk_shared(world::ChunkPos{cx, cz});
            if (!c_res) {
                return c_res.error();
            }
            if (c_res.value()) {
                snapshot.chunks.emplace(world::ChunkPos{cx, cz}, std::move(c_res.value()));
            }
        }
    }

    return mesh_snapshot_box(snapshot, models, textures, biomes, min_pos, max_pos, options);
}

} // namespace mmep::mesher
