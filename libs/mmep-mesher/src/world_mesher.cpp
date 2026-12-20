// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mesher/world_mesher.hpp"
#include "mmep/assets/block_visuals.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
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

float dot3(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void apply_uvlock_to_face_uvs(
    std::array<Vec2, 4>& uvs,
    assets::Direction base_dir,
    int rot_x,
    int rot_y,
    int rot_z) noexcept {
    if (rot_x == 0 && rot_y == 0 && rot_z == 0) {
        return;
    }
    const auto world_dir = rotate_direction(base_dir, rot_x, rot_y, rot_z);
    const auto unit_base = build_face_corners({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, base_dir);
    std::array<Vec3, 4> rot_c{};
    for (std::size_t i = 0; i < 4; ++i) {
        rot_c[i] = rotate_point_variant(unit_base[i], rot_x, rot_y, rot_z);
    }
    const Vec3 e_u{
        rot_c[3][0] - rot_c[0][0],
        rot_c[3][1] - rot_c[0][1],
        rot_c[3][2] - rot_c[0][2],
    };
    const Vec3 e_v{
        rot_c[1][0] - rot_c[0][0],
        rot_c[1][1] - rot_c[0][1],
        rot_c[1][2] - rot_c[0][2],
    };

    const auto unit_world = build_face_corners({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, world_dir);
    const Vec3 u_ax{
        unit_world[3][0] - unit_world[0][0],
        unit_world[3][1] - unit_world[0][1],
        unit_world[3][2] - unit_world[0][2],
    };
    const Vec3 v_ax{
        unit_world[1][0] - unit_world[0][0],
        unit_world[1][1] - unit_world[0][1],
        unit_world[1][2] - unit_world[0][2],
    };

    const float p_u = dot3(e_u, u_ax);
    const float p_v = dot3(e_u, v_ax);
    const float q_u = dot3(e_v, u_ax);
    const float q_v = dot3(e_v, v_ax);

    for (auto& uv : uvs) {
        const float du = uv[0] - 0.5f;
        const float dv = uv[1] - 0.5f;
        uv[0] = 0.5f + du * p_u + dv * q_u;
        uv[1] = 0.5f + du * p_v + dv * q_v;
    }
}

bool is_glass_pane_or_bars(std::string_view id) noexcept {
    return id.ends_with("glass_pane") || id == "minecraft:iron_bars" || id.ends_with("_bars");
}

bool is_genuinely_translucent_block(std::string_view id) noexcept {
    return id.find("stained_glass") != std::string_view::npos ||
           id == "minecraft:ice" ||
           id == "minecraft:frosted_ice" ||
           id == "minecraft:tinted_glass" ||
           id == "minecraft:slime_block" ||
           id == "minecraft:honey_block" ||
           id == "minecraft:nether_portal" ||
           id == "minecraft:water";
}

assets::Direction opposite_direction(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Down:  return assets::Direction::Up;
        case assets::Direction::Up:    return assets::Direction::Down;
        case assets::Direction::North: return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::North;
        case assets::Direction::West:  return assets::Direction::East;
        case assets::Direction::East:  return assets::Direction::West;
    }
    return assets::Direction::Up;
}

bool is_negative_axis_dir(assets::Direction d) noexcept {
    return d == assets::Direction::Down ||
           d == assets::Direction::North ||
           d == assets::Direction::West;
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

using TintKind = assets::BlockTintKind;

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

bool is_skipped_technical_block(std::string_view id, const MeshOptions& options) noexcept {
    if (id == "minecraft:barrier") {
        return !options.show_barrier_blocks;
    }
    return assets::is_invisible_technical_block(id);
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

bool is_block_hidden_by_filter(const world::BlockState& st, const MeshOptions& options) noexcept {
    if (options.hide_plants && assets::is_plant_or_foliage_block(st.id)) {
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

std::array<std::uint8_t, 4> procedural_fallback_block_color(
    const world::BlockState& st,
    bool& out_use_biome_tint,
    TintKind& out_tint) noexcept {
    bool snowy = false;
    if (auto it = st.properties.find("snowy"); it != st.properties.end() && it->second == "true") {
        snowy = true;
    }
    return assets::procedural_fallback_block_color(st.id, snowy, out_use_biome_tint, out_tint);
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

    // Per-RuntimeStateId opacity & full-cube caches (for fast O(1) neighbor occlusion checks)
    std::unordered_map<world::RuntimeStateId, bool> full_opaque_cache;
    std::unordered_map<world::RuntimeStateId, bool> full_cube_cache;

    auto is_full_geometry_cube = [&](world::RuntimeStateId sid) -> bool {
        if (sid == world::kAirStateId) {
            return false;
        }
        if (auto it = full_cube_cache.find(sid); it != full_cube_cache.end()) {
            return it->second;
        }
        const auto& st = block_interner.get(sid);
        if (st.is_air() ||
            detect_fluid_kind(st) != FluidKind::None ||
            is_block_hidden_by_filter(st, options)) {
            full_cube_cache.emplace(sid, false);
            return false;
        }
        const auto app = models.resolve(st.id, st.properties, 0);
        const bool is_cube = app.is_missing_fallback
            ? (options.emit_missing_cubes && !assets::is_known_non_opaque_fallback(st.id))
            : app.is_full_opaque_cube;
        full_cube_cache.emplace(sid, is_cube);
        return is_cube;
    };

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
            opaque = options.emit_missing_cubes && !assets::is_known_non_opaque_fallback(st.id);
        } else if (opaque && !app.parts.empty()) {
            // Verify ALL faces of the cube actually use Opaque textures (excludes glass, leaves, ice, etc.)
            for (const auto& elem : app.parts.front().model->elements) {
                for (const auto& f : elem.faces) {
                    if (f.has_value() && !f->texture.empty()) {
                        if (f->force_translucent && is_genuinely_translucent_block(st.id)) {
                            opaque = false;
                        } else if (auto t = textures.load_texture(f->texture)) {
                            if (t.value()->alpha_class != assets::AlphaClass::Opaque) {
                                opaque = false;
                            }
                        }
                    }
                    if (!opaque) {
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
            return assets::redstone_power_tint(st_opt ? parse_small_int_prop(*st_opt, "power", 0) : 0);
        }
        if (kind == TintKind::Stem) {
            return assets::stem_age_tint(st_opt ? parse_small_int_prop(*st_opt, "age", 0) : 0);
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
                            is_skipped_technical_block(block_interner.get(only).id, options) ||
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
                            is_skipped_technical_block(block_interner.get(sid).id, options) ||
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
    const bool has_water_flow_tex = textures.load_texture("minecraft:block/water_flow").ok();
    const bool has_lava_tex = textures.load_texture("minecraft:block/lava_still").ok();
    const bool has_lava_flow_tex = textures.load_texture("minecraft:block/lava_flow").ok();
    const bool has_barrier_tex = textures.load_texture("minecraft:item/barrier").ok();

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

                // 1. Fluid volume (authentic Minecraft 4-corner sloped water/lava + inset waterlogged)
                if (options.include_fluids && fluid != FluidKind::None) {
                    const auto above_sid = get_block_fast(wx, wy + 1, wz);
                    const bool same_above = (above_sid != world::kAirStateId) &&
                        (detect_fluid_kind(block_interner.get(above_sid)) == fluid);

                    const std::string raw_still = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_still"
                        : "minecraft:block/lava_still";
                    const std::string raw_flow = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_flow"
                        : "minecraft:block/lava_flow";
                    const bool has_still = (fluid == FluidKind::Water) ? has_water_tex : has_lava_tex;
                    const bool has_flow = (fluid == FluidKind::Water) ? has_water_flow_tex : has_lava_flow_tex;
                    const std::string ftex_still =
                        (has_still || !options.colorize_missing_blocks) ? raw_still : "mmep:solid_fallback";
                    const std::string ftex_flow = has_flow ? raw_flow : ftex_still;
                    const float flow_uv_scale = has_flow ? 0.5f : 1.0f;

                    const assets::AlphaClass fbucket = (fluid == FluidKind::Water)
                        ? assets::AlphaClass::Translucent
                        : assets::AlphaClass::Opaque;
                    auto fcolor = (fluid == FluidKind::Water)
                        ? sample_blended_tint(wx, wy, wz, TintKind::Water)
                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                    if (!has_still && options.colorize_missing_blocks) {
                        if (fluid == FluidKind::Water) {
                            fcolor[3] = 175;
                        } else {
                            fcolor = {232, 108, 36, 255};
                        }
                    }

                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};

                    if (!pure_fluid) {
                        // Micro-inset water inside waterlogged blocks so translucent water faces never
                        // Z-fight ("shimmer") against coplanar copper_grate/trapdoor/slab/wall faces.
                        constexpr float kInset = 0.003f;
                        const float top_y = same_above ? (1.0f - kInset) : (8.0f / 9.0f);
                        const Vec3 lo{kInset, kInset, kInset};
                        const Vec3 hi{1.0f - kInset, top_y, 1.0f - kInset};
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
                            collector.emit_quad(ftex_still, fbucket, corners, n, full_uv, fcolor);
                        }
                    } else {
                        // Authentic Minecraft 4-corner fluid height interpolation (smooth waterfalls & flowing streams)
                        auto cell_fluid_height = [&](std::int32_t fx, std::int32_t fy, std::int32_t fz, bool& out_is_source_or_falling, bool& out_is_solid) -> float {
                            out_is_source_or_falling = false;
                            out_is_solid = false;
                            const auto f_sid = get_block_fast(fx, fy, fz);
                            if (f_sid == world::kAirStateId) {
                                return -1.0f;
                            }
                            const auto& fst = block_interner.get(f_sid);
                            if (detect_fluid_kind(fst) != fluid) {
                                out_is_solid = is_full_opaque_occluder(f_sid);
                                return -1.0f;
                            }
                            const auto ab_sid = get_block_fast(fx, fy + 1, fz);
                            if (ab_sid != world::kAirStateId &&
                                detect_fluid_kind(block_interner.get(ab_sid)) == fluid) {
                                out_is_source_or_falling = true;
                                return 1.0f;
                            }
                            const int lvl = (fst.id == "minecraft:water" || fst.id == "minecraft:lava")
                                ? parse_small_int_prop(fst, "level", 0)
                                : 0;
                            if (lvl >= 8) {
                                out_is_source_or_falling = true;
                                return 1.0f;
                            }
                            if (lvl == 0) {
                                out_is_source_or_falling = true;
                            }
                            return static_cast<float>(std::clamp(8 - lvl, 1, 8)) / 9.0f;
                        };

                        auto corner_height = [&](int cx, int cz) -> float {
                            float sum = 0.0f;
                            float weight = 0.0f;
                            for (int dz = -1; dz <= 0; ++dz) {
                                for (int dx = -1; dx <= 0; ++dx) {
                                    const std::int32_t sx = wx + cx + dx;
                                    const std::int32_t sz = wz + cz + dz;
                                    const auto up_sid = get_block_fast(sx, wy + 1, sz);
                                    if (up_sid != world::kAirStateId &&
                                        detect_fluid_kind(block_interner.get(up_sid)) == fluid) {
                                        return 1.0f;
                                    }
                                    bool is_src = false;
                                    bool is_sol = false;
                                    const float ch = cell_fluid_height(sx, wy, sz, is_src, is_sol);
                                    if (ch >= 0.0f) {
                                        const float w = is_src ? 10.0f : 1.0f;
                                        sum += ch * w;
                                        weight += w;
                                    } else if (!is_sol) {
                                        weight += 1.0f;
                                    }
                                }
                            }
                            if (weight <= 0.0f) {
                                return 8.0f / 9.0f;
                            }
                            return std::clamp(sum / weight, 0.08f, 1.0f);
                        };

                        const float h00 = same_above ? 1.0f : corner_height(0, 0); // NW (x=0, z=0)
                        const float h01 = same_above ? 1.0f : corner_height(0, 1); // SW (x=0, z=1)
                        const float h11 = same_above ? 1.0f : corner_height(1, 1); // SE (x=1, z=1)
                        const float h10 = same_above ? 1.0f : corner_height(1, 0); // NE (x=1, z=0)

                        const bool is_sloped =
                            (std::fabs(h00 - h01) > 1e-3f) ||
                            (std::fabs(h00 - h11) > 1e-3f) ||
                            (std::fabs(h00 - h10) > 1e-3f);

                        // Top face (+Y)
                        if (!same_above) {
                            const std::array<Vec3, 4> top_c{{
                                {bx,        by + h00, bz},
                                {bx,        by + h01, bz + 1.0f},
                                {bx + 1.0f, by + h11, bz + 1.0f},
                                {bx + 1.0f, by + h10, bz},
                            }};
                            const Vec3 tn = compute_quad_normal(top_c[0], top_c[1], top_c[2]);
                            const std::string& top_tex = is_sloped ? ftex_flow : ftex_still;
                            const float umax = is_sloped ? flow_uv_scale : 1.0f;
                            const std::array<Vec2, 4> top_uv{{{0.0f, 0.0f}, {0.0f, umax}, {umax, umax}, {umax, 0.0f}}};
                            collector.emit_quad(top_tex, fbucket, top_c, tn, top_uv, fcolor);
                            // For real-time back-face-culled rendering (MMEP Vulkan), also emit water underside
                            // so water surface stays visible when flying underwater (skipped in double-sided export).
                            if (!options.deduplicate_double_sided_faces && fluid == FluidKind::Water) {
                                const std::array<Vec3, 4> under_c{{top_c[0], top_c[3], top_c[2], top_c[1]}};
                                const std::array<Vec2, 4> under_uv{{top_uv[0], top_uv[3], top_uv[2], top_uv[1]}};
                                collector.emit_quad(top_tex, fbucket, under_c, {-tn[0], -tn[1], -tn[2]}, under_uv, fcolor);
                            }
                        } else if (options.face_culling) {
                            ++result.stats.faces_culled;
                        }

                        // Bottom face (-Y)
                        {
                            const auto dn_sid = get_block_fast(wx, wy - 1, wz);
                            const bool cull_dn = options.face_culling && dn_sid != world::kAirStateId &&
                                (detect_fluid_kind(block_interner.get(dn_sid)) == fluid ||
                                 is_full_opaque_occluder(dn_sid));
                            if (!cull_dn) {
                                const std::array<Vec3, 4> bot_c{{
                                    {bx,        by, bz + 1.0f},
                                    {bx,        by, bz},
                                    {bx + 1.0f, by, bz},
                                    {bx + 1.0f, by, bz + 1.0f},
                                }};
                                collector.emit_quad(ftex_still, fbucket, bot_c, {0.0f, -1.0f, 0.0f}, full_uv, fcolor);
                            } else {
                                ++result.stats.faces_culled;
                            }
                        }

                        // Side faces (North, South, West, East) matching sloped corner heights cleanly
                        struct FluidSideSpec {
                            assets::Direction dir;
                            float x0, z0, h_left;
                            float x1, z1, h_right;
                        };
                        const FluidSideSpec sides[4] = {
                            {assets::Direction::North, 1.0f, 0.0f, h10, 0.0f, 0.0f, h00},
                            {assets::Direction::South, 0.0f, 1.0f, h01, 1.0f, 1.0f, h11},
                            {assets::Direction::West,  0.0f, 0.0f, h00, 0.0f, 1.0f, h01},
                            {assets::Direction::East,  1.0f, 1.0f, h11, 1.0f, 0.0f, h10},
                        };
                        for (const auto& s : sides) {
                            const auto off = direction_offset(s.dir);
                            const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                            if (options.face_culling && n_sid != world::kAirStateId) {
                                if (detect_fluid_kind(block_interner.get(n_sid)) == fluid ||
                                    is_full_opaque_occluder(n_sid)) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                            }
                            const std::array<Vec3, 4> sc{{
                                {bx + s.x0, by + s.h_left,  bz + s.z0},
                                {bx + s.x0, by,             bz + s.z0},
                                {bx + s.x1, by,             bz + s.z1},
                                {bx + s.x1, by + s.h_right, bz + s.z1},
                            }};
                            const std::array<Vec2, 4> suv{{
                                {0.0f,          (1.0f - s.h_left)  * flow_uv_scale},
                                {0.0f,          flow_uv_scale},
                                {flow_uv_scale, flow_uv_scale},
                                {flow_uv_scale, (1.0f - s.h_right) * flow_uv_scale},
                            }};
                            const Vec3 sn{static_cast<float>(off.dx), 0.0f, static_cast<float>(off.dz)};
                            collector.emit_quad(ftex_flow, fbucket, sc, sn, suv, fcolor);
                        }
                        continue;
                    }
                }

                // 1b. Barrier blocks (minecraft:barrier) — authentic red prohibition sign (Cutout crossed planes + top plane)
                if (st.id == "minecraft:barrier") {
                    if (!options.show_barrier_blocks) {
                        continue;
                    }
                    const std::string btex = has_barrier_tex
                        ? "minecraft:item/barrier"
                        : "mmep:barrier_fallback";
                    const std::array<Vec2, 4> uv_front = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                    const std::array<Vec2, 4> uv_back  = {{{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}}};
                    constexpr float kM = 0.09f;
                    constexpr float kLo = kM;
                    constexpr float kHi = 1.0f - kM;
                    auto emit_double_quad = [&](const std::array<Vec3, 4>& q) {
                        const Vec3 nf = compute_quad_normal(q[0], q[1], q[2]);
                        collector.emit_quad(btex, assets::AlphaClass::Cutout, q, nf, uv_front, {255, 255, 255, 255});
                        const std::array<Vec3, 4> qb{q[3], q[2], q[1], q[0]};
                        const Vec3 nb{-nf[0], -nf[1], -nf[2]};
                        collector.emit_quad(btex, assets::AlphaClass::Cutout, qb, nb, uv_back, {255, 255, 255, 255});
                    };
                    emit_double_quad({{
                        {bx + kLo, by + kHi, bz + kLo},
                        {bx + kLo, by + kLo, bz + kLo},
                        {bx + kHi, by + kLo, bz + kHi},
                        {bx + kHi, by + kHi, bz + kHi},
                    }});
                    emit_double_quad({{
                        {bx + kHi, by + kHi, bz + kLo},
                        {bx + kHi, by + kLo, bz + kLo},
                        {bx + kLo, by + kLo, bz + kHi},
                        {bx + kLo, by + kHi, bz + kHi},
                    }});
                    emit_double_quad({{
                        {bx + kLo, by + 0.5f, bz + kLo},
                        {bx + kLo, by + 0.5f, bz + kHi},
                        {bx + kHi, by + 0.5f, bz + kHi},
                        {bx + kHi, by + 0.5f, bz + kLo},
                    }});
                    continue;
                }

                // 2. Standard JSON / Forge OBJ block models
                const auto pos_hash = assets::hash_block_position(wx, wy, wz);
                const auto app = models.resolve(st.id, st.properties, pos_hash);
                const bool is_direct_entity =
                    (st.id != "minecraft:piston_head") &&
                    (st.id.ends_with("chest") ||
                     st.id.find("copper_golem_statue") != std::string_view::npos ||
                     st.id.ends_with("_skull") ||
                     st.id.ends_with("_head"));
                if (app.is_missing_fallback && !is_direct_entity) {
                    if (is_skipped_technical_block(st.id, options)) {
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

                const TintKind tint_kind = assets::classify_block_tint(st.id);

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
                    const bool self_is_opaque = is_full_opaque_occluder(sid);
                    const bool self_is_leaves = assets::is_leaves_block_id(st.id);
                    const bool self_is_pane = is_glass_pane_or_bars(st.id);

                    for (std::size_t elem_idx = 0; elem_idx < model.elements.size(); ++elem_idx) {
                        emitted_any_model_geo = true;
                        const auto& elem = model.elements[elem_idx];
                        const Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                        const Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};

                        const bool is_zero_thick_plane =
                            (std::fabs(hi[0] - lo[0]) < 1e-4f) ||
                            (std::fabs(hi[1] - lo[1]) < 1e-4f) ||
                            (std::fabs(hi[2] - lo[2]) < 1e-4f);
                        const bool is_micro_skin_elem =
                            !is_zero_thick_plane &&
                            ((std::fabs(hi[0] - lo[0]) < 0.005f * kInv16) ||
                             (std::fabs(hi[1] - lo[1]) < 0.005f * kInv16) ||
                             (std::fabs(hi[2] - lo[2]) < 0.005f * kInv16));

                        for (int di = 0; di < 6; ++di) {
                            const auto& face_opt = elem.faces[static_cast<std::size_t>(di)];
                            if (!face_opt.has_value()) {
                                continue;
                            }
                            const auto& face = *face_opt;
                            const auto base_dir = static_cast<assets::Direction>(di);
                            const auto world_face_dir = rotate_direction(base_dir, part.rot_x, part.rot_y, part.rot_z);

                            // For double-sided raytracers (Blender Cycles OBJ/GLB), avoid emitting back-to-back twin faces
                            // on zero-thickness cross plants (dripstone/poppy/grass) and thin powder_snow shells.
                            if (options.deduplicate_double_sided_faces) {
                                const auto opp_dir = opposite_direction(base_dir);
                                if (is_zero_thick_plane &&
                                    elem.faces[static_cast<std::size_t>(opp_dir)].has_value() &&
                                    is_negative_axis_dir(base_dir)) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                                if (is_micro_skin_elem &&
                                    face.cullface.has_value() &&
                                    *face.cullface != base_dir &&
                                    elem.faces[static_cast<std::size_t>(*face.cullface)].has_value()) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                            }

                            // Determine effective cull direction (includes implicit up/down boundary culling for glass panes/bars)
                            std::optional<assets::Direction> eff_cull_dir = face.cullface;
                            if (!eff_cull_dir.has_value() && self_is_pane) {
                                if (base_dir == assets::Direction::Up && std::fabs(hi[1] - 1.0f) < 1e-3f) {
                                    eff_cull_dir = assets::Direction::Up;
                                } else if (base_dir == assets::Direction::Down && std::fabs(lo[1]) < 1e-3f) {
                                    eff_cull_dir = assets::Direction::Down;
                                }
                            }

                            // Face culling against rotated neighbor direction
                            if (options.face_culling && eff_cull_dir.has_value()) {
                                const auto world_cull_dir = rotate_direction(
                                    *eff_cull_dir, part.rot_x, part.rot_y, part.rot_z);
                                const auto off = direction_offset(world_cull_dir);
                                const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                                if (n_sid != world::kAirStateId) {
                                    bool culled = is_full_opaque_occluder(n_sid);
                                    if (!culled) {
                                        const auto& n_st = block_interner.get(n_sid);
                                        if (self_is_pane) {
                                            // Cull internal pane edges between stacked/connected identical glass panes or bars
                                            if (n_st.id == st.id) {
                                                culled = true;
                                            }
                                        } else if (self_is_leaves) {
                                            // In double-sided export mode (Blender Cycles), emit only 1 shared face
                                            // between identical adjacent leaves (+X/+Y/+Z), eliminating coplanar Z-fighting.
                                            if (options.deduplicate_double_sided_faces &&
                                                n_st.id == st.id &&
                                                is_negative_axis_dir(world_cull_dir)) {
                                                culled = true;
                                            }
                                        } else if (!self_is_opaque && app.is_full_opaque_cube) {
                                            // Cull internal faces ONLY between identical non-opaque full cubes (glass/ice/slime),
                                            // NEVER culling opaque snow[layers=8] or slab[type=double] against partial variants!
                                            if (n_st.id == st.id && is_full_geometry_cube(n_sid)) {
                                                culled = true;
                                            }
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

                            // Micro-offset coplanar overlay faces (e.g. grass side overlay) ONLY.
                            // Never offset zero-thickness cross plants in export mode (prevents Cycles back-plane shadow dots).
                            const bool is_overlay = (elem_idx > 0 && face.tintindex >= 0 && tint_kind != TintKind::None);
                            const float push = is_overlay ? kOverlayEpsilon : 0.0f;
                            for (auto& p : corners) {
                                p[0] += bx + normal[0] * push;
                                p[1] += by + normal[1] * push;
                                p[2] += bz + normal[2] * push;
                            }

                            auto uvs = build_face_uvs(face.uv, face.rotation);
                            if (part.uvlock && (part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0)) {
                                apply_uvlock_to_face_uvs(uvs, base_dir, part.rot_x, part.rot_y, part.rot_z);
                            }
                            const auto color = (face.tintindex >= 0 && tint_kind != TintKind::None)
                                ? sample_blended_tint(wx, wy, wz, tint_kind, &st, face.tintindex)
                                : std::array<std::uint8_t, 4>{255, 255, 255, 255};

                            // Respect actual texture alpha: plain glass/glass_pane (0/255 alpha) stays Cutout
                            // even if MC 26.x tags it force_translucent, preventing depth-write occlusion bugs & d=0.75 haze.
                            std::optional<assets::AlphaClass> alpha_override = std::nullopt;
                            if (face.force_translucent && is_genuinely_translucent_block(st.id)) {
                                alpha_override = assets::AlphaClass::Translucent;
                            }
                            (void)world_face_dir;
                            collector.emit_quad(face.texture, alpha_override, corners, shading_normal, uvs, color);
                        }
                    }
                }

                // 2c. Builtin BlockEntity-rendered blocks whose JSON model has only a particle texture
                // (chests, copper chests, copper golem statues, shulker boxes, decorated pots, conduits, signs, banners, heads).
                if (!emitted_any_model_geo &&
                    !is_skipped_technical_block(st.id, options) &&
                    (!builtin_particle_tex.empty() || is_direct_entity)) {
                    if (builtin_particle_tex.empty()) {
                        builtin_particle_tex = "mmep:solid_fallback";
                    }
                    const std::string_view bid = st.id;
                    const float facing_deg = static_cast<float>(facing_rot_y_deg(st));

                    auto rotate_vec_y_center = [](Vec3 p, float deg) noexcept -> Vec3 {
                        if (std::fabs(deg) < 1e-4f) {
                            return p;
                        }
                        const float rad = deg * (kPi / 180.0f);
                        const float c = std::cos(rad);
                        const float s = std::sin(rad);
                        const float x = p[0] - 0.5f;
                        const float z = p[2] - 0.5f;
                        // CW around +Y (matches rotate_point_variant: 90 -> North(-Z) becomes East(+X))
                        return {x * c - z * s + 0.5f, p[1], x * s + z * c + 0.5f};
                    };

                    auto rotate_vec_pivot_xyz = [](Vec3 p, Vec3 pivot16, Vec3 deg_xyz) noexcept -> Vec3 {
                        float x = p[0] - pivot16[0] * kInv16;
                        float y = p[1] - pivot16[1] * kInv16;
                        float z = p[2] - pivot16[2] * kInv16;
                        if (std::fabs(deg_xyz[0]) > 1e-4f) {
                            const float r = deg_xyz[0] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float ny = y * c - z * s;
                            const float nz = y * s + z * c;
                            y = ny;
                            z = nz;
                        }
                        if (std::fabs(deg_xyz[1]) > 1e-4f) {
                            const float r = deg_xyz[1] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float nx = x * c - z * s;
                            const float nz = x * s + z * c;
                            x = nx;
                            z = nz;
                        }
                        if (std::fabs(deg_xyz[2]) > 1e-4f) {
                            const float r = deg_xyz[2] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float nx = x * c - y * s;
                            const float ny = x * s + y * c;
                            x = nx;
                            y = ny;
                        }
                        return {x + pivot16[0] * kInv16, y + pivot16[1] * kInv16, z + pivot16[2] * kInv16};
                    };

                    auto emit_builtin_box = [&](std::array<float, 3> from16,
                                                std::array<float, 3> to16,
                                                const std::string& tex,
                                                std::array<std::uint8_t, 4> col = {255, 255, 255, 255},
                                                float yaw_deg = -999.0f) {
                        const float eff_yaw = (yaw_deg < -500.0f) ? facing_deg : yaw_deg;
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        for (int di = 0; di < 6; ++di) {
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                p = rotate_vec_y_center(p, eff_yaw);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                            const std::array<Vec2, 4> uvs = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                            collector.emit_quad(tex, std::nullopt, corners, n, uvs, col);
                        }
                    };

                    // Standard Minecraft entity box UV-unfold emitter (64x64 / 64x32 / HD-scaled).
                    // Front of the box faces North (-Z) before block yaw rotation.
                    auto emit_entity_uv_box = [&](std::array<float, 3> from16,
                                                  std::array<float, 3> to16,
                                                  const std::string& tex,
                                                  float u, float v,
                                                  float dx, float dy, float dz,
                                                  float tex_w, float tex_h,
                                                  float yaw_deg,
                                                  bool flip_v_sides = false,
                                                  unsigned skip_face_mask = 0U,
                                                  Vec3 part_pivot16 = {8.0f, 8.0f, 8.0f},
                                                  Vec3 part_rot_deg = {0.0f, 0.0f, 0.0f}) {
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        const float inv_tw = 1.0f / std::max(1.0f, tex_w);
                        const float inv_th = 1.0f / std::max(1.0f, tex_h);
                        const bool has_part_rot =
                            (std::fabs(part_rot_deg[0]) > 1e-4f ||
                             std::fabs(part_rot_deg[1]) > 1e-4f ||
                             std::fabs(part_rot_deg[2]) > 1e-4f);

                        for (int di = 0; di < 6; ++di) {
                            if ((skip_face_mask & (1U << static_cast<unsigned>(di))) != 0U) {
                                continue;
                            }
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                if (has_part_rot) {
                                    p = rotate_vec_pivot_xyz(p, part_pivot16, part_rot_deg);
                                }
                                p = rotate_vec_y_center(p, yaw_deg);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);

                            float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                            switch (dir) {
                                case assets::Direction::East:
                                    u0 = u;
                                    u1 = u + dz;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::North:
                                    u0 = u + dz;
                                    u1 = u + dz + dx;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::West:
                                    u0 = u + dz + dx;
                                    u1 = u + dz + dx + dz;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::South:
                                    u0 = u + dz + dx + dz;
                                    u1 = u + dz + dx + dz + dx;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::Up:
                                    u0 = u + dz + dx;
                                    u1 = u + dz;
                                    v0 = v + dz;
                                    v1 = v;
                                    break;
                                case assets::Direction::Down:
                                    u0 = u + dz + 2.0f * dx;
                                    u1 = u + dz + dx;
                                    v0 = v;
                                    v1 = v + dz;
                                    break;
                            }

                            const std::array<Vec2, 4> uvs = {{
                                {u0 * inv_tw, v0 * inv_th},
                                {u0 * inv_tw, v1 * inv_th},
                                {u1 * inv_tw, v1 * inv_th},
                                {u1 * inv_tw, v0 * inv_th},
                            }};
                            collector.emit_quad(tex, assets::AlphaClass::Opaque, corners, n, uvs, {255, 255, 255, 255});
                        }
                    };

                    if (bid.find("chest") != std::string_view::npos) {
                        std::string_view base_id = bid;
                        if (base_id.starts_with("minecraft:")) {
                            base_id.remove_prefix(10);
                        }
                        if (base_id.starts_with("waxed_")) {
                            base_id.remove_prefix(6);
                        }

                        std::string chest_type = "single";
                        if (base_id != "ender_chest") {
                            if (auto tit = st.properties.find("type"); tit != st.properties.end()) {
                                chest_type = tit->second;
                            }
                        }

                        std::string entity_tex;
                        if (base_id == "ender_chest") {
                            entity_tex = "minecraft:entity/chest/ender";
                        } else if (base_id == "trapped_chest") {
                            entity_tex = "minecraft:entity/chest/trapped";
                        } else if (base_id == "oxidized_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_oxidized";
                        } else if (base_id == "weathered_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_weathered";
                        } else if (base_id == "exposed_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_exposed";
                        } else if (base_id == "copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper";
                        } else if (base_id == "chest") {
                            entity_tex = "minecraft:entity/chest/normal";
                        }

                        std::string resolved_tex;
                        if (!entity_tex.empty()) {
                            if (chest_type == "left") {
                                if (textures.load_texture(entity_tex + "_left").ok()) {
                                    resolved_tex = entity_tex + "_left";
                                }
                            } else if (chest_type == "right") {
                                if (textures.load_texture(entity_tex + "_right").ok()) {
                                    resolved_tex = entity_tex + "_right";
                                }
                            }
                            if (resolved_tex.empty() && textures.load_texture(entity_tex).ok()) {
                                resolved_tex = entity_tex;
                            }
                        }

                        if (!resolved_tex.empty()) {
                            if (chest_type == "left" && resolved_tex.ends_with("_left")) {
                                constexpr unsigned kSkipEast = (1U << static_cast<unsigned>(assets::Direction::East));
                                emit_entity_uv_box({1.0f, 0.0f, 1.0f}, {16.0f, 10.0f, 15.0f}, resolved_tex,
                                                   0.0f, 19.0f, 15.0f, 10.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true, kSkipEast);
                                emit_entity_uv_box({1.0f, 10.0f, 1.0f}, {16.0f, 14.0f, 15.0f}, resolved_tex,
                                                   0.0f, 0.0f, 15.0f, 5.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true, kSkipEast);
                                emit_entity_uv_box({15.0f, 7.0f, 0.0f}, {16.0f, 11.0f, 1.0f}, resolved_tex,
                                                   0.0f, 0.0f, 1.0f, 4.0f, 1.0f, 64.0f, 64.0f,
                                                   facing_deg, false, kSkipEast);
                            } else if (chest_type == "right" && resolved_tex.ends_with("_right")) {
                                constexpr unsigned kSkipWest = (1U << static_cast<unsigned>(assets::Direction::West));
                                emit_entity_uv_box({0.0f, 0.0f, 1.0f}, {15.0f, 10.0f, 15.0f}, resolved_tex,
                                                   0.0f, 19.0f, 15.0f, 10.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true, kSkipWest);
                                emit_entity_uv_box({0.0f, 10.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, resolved_tex,
                                                   0.0f, 0.0f, 15.0f, 5.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true, kSkipWest);
                                emit_entity_uv_box({0.0f, 7.0f, 0.0f}, {1.0f, 11.0f, 1.0f}, resolved_tex,
                                                   0.0f, 0.0f, 1.0f, 4.0f, 1.0f, 64.0f, 64.0f,
                                                   facing_deg, false, kSkipWest);
                            } else {
                                emit_entity_uv_box({1.0f, 0.0f, 1.0f}, {15.0f, 10.0f, 15.0f}, resolved_tex,
                                                   0.0f, 19.0f, 14.0f, 10.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true);
                                emit_entity_uv_box({1.0f, 10.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, resolved_tex,
                                                   0.0f, 0.0f, 14.0f, 5.0f, 14.0f, 64.0f, 64.0f,
                                                   facing_deg, true);
                                emit_entity_uv_box({7.0f, 7.0f, 0.0f}, {9.0f, 11.0f, 1.0f}, resolved_tex,
                                                   0.0f, 0.0f, 2.0f, 4.0f, 1.0f, 64.0f, 64.0f,
                                                   facing_deg, false);
                            }
                        } else {
                            emit_builtin_box({1.0f, 0.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, builtin_particle_tex);
                            emit_builtin_box({7.0f, 7.0f, 0.0f}, {9.0f, 11.0f, 1.0f}, builtin_particle_tex, {220, 210, 170, 255});
                        }
                    } else if (bid.find("shulker_box") != std::string_view::npos) {
                        emit_builtin_box({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, builtin_particle_tex);
                    } else if (bid.find("copper_golem_statue") != std::string_view::npos) {
                        std::string_view base_id = bid;
                        if (base_id.starts_with("minecraft:")) {
                            base_id.remove_prefix(10);
                        }
                        if (base_id.starts_with("waxed_")) {
                            base_id.remove_prefix(6);
                        }
                        std::string golem_tex = "minecraft:entity/copper_golem/copper_golem";
                        if (base_id.starts_with("oxidized_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_oxidized";
                        } else if (base_id.starts_with("weathered_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_weathered";
                        } else if (base_id.starts_with("exposed_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_exposed";
                        }

                        if (textures.load_texture(golem_tex).ok()) {
                            std::string pose = "standing";
                            if (auto pit = st.properties.find("copper_golem_pose"); pit != st.properties.end()) {
                                pose = pit->second;
                            }

                            const float body_drop = (pose == "sitting") ? -2.5f : 0.0f;
                            Vec3 rleg_rot{0.0f, 0.0f, 0.0f};
                            Vec3 lleg_rot{0.0f, 0.0f, 0.0f};
                            Vec3 rarm_rot{0.0f, 0.0f, 0.0f};
                            Vec3 larm_rot{0.0f, 0.0f, 0.0f};
                            Vec3 head_rot{0.0f, 0.0f, 0.0f};

                            if (pose == "sitting") {
                                rleg_rot = {-80.0f, 12.0f, 0.0f};
                                lleg_rot = {-80.0f, -12.0f, 0.0f};
                                rarm_rot = {-35.0f, 0.0f, -8.0f};
                                larm_rot = {-35.0f, 0.0f, 8.0f};
                            } else if (pose == "running") {
                                rleg_rot = {36.0f, 0.0f, 0.0f};
                                lleg_rot = {-36.0f, 0.0f, 0.0f};
                                rarm_rot = {-42.0f, 0.0f, 0.0f};
                                larm_rot = {42.0f, 0.0f, 0.0f};
                            } else if (pose == "star") {
                                rleg_rot = {0.0f, 0.0f, -16.0f};
                                lleg_rot = {0.0f, 0.0f, 16.0f};
                                rarm_rot = {0.0f, 0.0f, -135.0f};
                                larm_rot = {0.0f, 0.0f, 135.0f};
                                head_rot = {-12.0f, 0.0f, 0.0f};
                            }

                            // Legs (Right +X, Left -X; 4x5x4 each)
                            const float leg_y0 = (pose == "sitting") ? 0.5f : 0.0f;
                            emit_entity_uv_box({8.0f, leg_y0, 6.0f}, {12.0f, leg_y0 + 5.0f, 10.0f}, golem_tex,
                                               0.0f, 27.0f, 4.0f, 5.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {10.0f, leg_y0 + 4.5f, 8.0f}, rleg_rot);
                            emit_entity_uv_box({4.0f, leg_y0, 6.0f}, {8.0f, leg_y0 + 5.0f, 10.0f}, golem_tex,
                                               16.0f, 27.0f, 4.0f, 5.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {6.0f, leg_y0 + 4.5f, 8.0f}, lleg_rot);

                            // Torso (8x6x6)
                            const float ty0 = 5.0f + body_drop;
                            emit_entity_uv_box({4.0f, ty0, 5.0f}, {12.0f, ty0 + 6.0f, 11.0f}, golem_tex,
                                               0.0f, 15.0f, 8.0f, 6.0f, 6.0f, 64.0f, 64.0f, facing_deg);

                            // Arms (Right +X [12..15], Left -X [1..4]; 3x10x4)
                            const float ay1 = ty0 + 6.0f;
                            const float ay0 = ay1 - 9.0f;
                            emit_entity_uv_box({12.0f, ay0, 6.0f}, {15.0f, ay1, 10.0f}, golem_tex,
                                               36.0f, 16.0f, 3.0f, 10.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {12.5f, ay1 - 1.0f, 8.0f}, rarm_rot);
                            emit_entity_uv_box({1.0f, ay0, 6.0f}, {4.0f, ay1, 10.0f}, golem_tex,
                                               50.0f, 16.0f, 3.0f, 10.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {3.5f, ay1 - 1.0f, 8.0f}, larm_rot);

                            // Head (8x5x10), Nose (2x3x2), Lightning Rod Shaft (2x4x2) & Bulb (4x4x4)
                            const float hy0 = ty0 + 6.0f;
                            const Vec3 head_pivot{8.0f, hy0, 8.0f};
                            emit_entity_uv_box({4.0f, hy0, 3.0f}, {12.0f, hy0 + 5.0f, 13.0f}, golem_tex,
                                               0.0f, 0.0f, 8.0f, 5.0f, 10.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({7.0f, hy0 - 0.5f, 1.0f}, {9.0f, hy0 + 2.5f, 3.0f}, golem_tex,
                                               56.0f, 0.0f, 2.0f, 3.0f, 2.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({7.2f, hy0 + 5.0f, 7.2f}, {8.8f, hy0 + 7.5f, 8.8f}, golem_tex,
                                               37.0f, 8.0f, 2.0f, 4.0f, 2.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({6.5f, hy0 + 7.5f, 6.5f}, {9.5f, hy0 + 10.5f, 9.5f}, golem_tex,
                                               37.0f, 0.0f, 4.0f, 4.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                        } else {
                            emit_builtin_box({3.0f, 0.0f, 3.0f}, {13.0f, 10.0f, 13.0f}, builtin_particle_tex);
                            emit_builtin_box({4.5f, 10.0f, 4.5f}, {11.5f, 15.5f, 11.5f}, builtin_particle_tex);
                            emit_builtin_box({7.0f, 15.5f, 7.0f}, {9.0f, 18.0f, 9.0f}, builtin_particle_tex);
                        }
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
                    } else if (bid.find("skull") != std::string_view::npos ||
                               bid.find("head") != std::string_view::npos) {
                        const bool is_wall =
                            (bid.find("wall_skull") != std::string_view::npos ||
                             bid.find("wall_head") != std::string_view::npos);
                        const float head_yaw = is_wall
                            ? facing_deg
                            : (static_cast<float>(parse_small_int_prop(st, "rotation", 0) & 15) * 22.5f);

                        std::string head_tex;
                        bool is_piglin = false;
                        bool is_dragon = false;
                        if (bid.find("player") != std::string_view::npos) {
                            if (textures.load_texture("minecraft:entity/player/wide/steve").ok()) {
                                head_tex = "minecraft:entity/player/wide/steve";
                            } else if (textures.load_texture("minecraft:entity/steve").ok()) {
                                head_tex = "minecraft:entity/steve";
                            }
                        } else if (bid.find("wither_skeleton") != std::string_view::npos) {
                            head_tex = "minecraft:entity/skeleton/wither_skeleton";
                        } else if (bid.find("skeleton") != std::string_view::npos) {
                            head_tex = "minecraft:entity/skeleton/skeleton";
                        } else if (bid.find("zombie") != std::string_view::npos) {
                            head_tex = "minecraft:entity/zombie/zombie";
                        } else if (bid.find("creeper") != std::string_view::npos) {
                            head_tex = "minecraft:entity/creeper/creeper";
                        } else if (bid.find("piglin") != std::string_view::npos) {
                            head_tex = "minecraft:entity/piglin/piglin";
                            is_piglin = true;
                        } else if (bid.find("dragon") != std::string_view::npos) {
                            head_tex = "minecraft:entity/enderdragon/dragon";
                            is_dragon = true;
                        }

                        auto loaded_head = head_tex.empty()
                            ? io::Result<std::shared_ptr<const assets::DecodedTexture>>(io::make_error("none"))
                            : textures.load_texture(head_tex);

                        if (loaded_head && loaded_head.value() != nullptr) {
                            const int tw = loaded_head.value()->frame_width;
                            const int th = loaded_head.value()->frame_height;
                            const float base_tw = is_dragon ? 256.0f : 64.0f;
                            const float base_th = is_dragon ? 256.0f : ((th * 2 == tw) ? 32.0f : 64.0f);

                            const float y0 = is_wall ? 4.0f : 0.0f;
                            const float z0 = is_wall ? 8.0f : 4.0f;
                            if (is_dragon) {
                                emit_entity_uv_box({2.0f, y0, z0 - 2.0f}, {14.0f, y0 + 11.0f, z0 + 8.0f}, head_tex,
                                                   112.0f, 30.0f, 16.0f, 16.0f, 16.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({4.0f, y0 + 2.0f, z0 - 9.0f}, {12.0f, y0 + 8.0f, z0 - 2.0f}, head_tex,
                                                   176.0f, 44.0f, 12.0f, 5.0f, 16.0f, base_tw, base_th, head_yaw);
                            } else if (is_piglin) {
                                emit_entity_uv_box({3.0f, y0, z0}, {13.0f, y0 + 8.0f, z0 + 8.0f}, head_tex,
                                                   0.0f, 0.0f, 10.0f, 8.0f, 8.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({6.0f, y0 + 1.0f, z0 - 1.0f}, {10.0f, y0 + 5.0f, z0}, head_tex,
                                                   31.0f, 1.0f, 4.0f, 4.0f, 1.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({13.0f, y0 + 1.5f, z0 + 2.0f}, {14.0f, y0 + 6.5f, z0 + 6.0f}, head_tex,
                                                   39.0f, 6.0f, 1.0f, 5.0f, 4.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({2.0f, y0 + 1.5f, z0 + 2.0f}, {3.0f, y0 + 6.5f, z0 + 6.0f}, head_tex,
                                                   51.0f, 6.0f, 1.0f, 5.0f, 4.0f, base_tw, base_th, head_yaw);
                            } else {
                                emit_entity_uv_box({4.0f, y0, z0}, {12.0f, y0 + 8.0f, z0 + 8.0f}, head_tex,
                                                   0.0f, 0.0f, 8.0f, 8.0f, 8.0f, base_tw, base_th, head_yaw);
                            }
                        } else if (is_wall) {
                            emit_builtin_box({4.0f, 4.0f, 8.0f}, {12.0f, 12.0f, 16.0f}, builtin_particle_tex, {255, 255, 255, 255}, head_yaw);
                        } else {
                            emit_builtin_box({4.0f, 0.0f, 4.0f}, {12.0f, 8.0f, 12.0f}, builtin_particle_tex, {255, 255, 255, 255}, head_yaw);
                        }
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

io::Result<MeshResult> mesh_snapshot_chunk_lod(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::ChunkPos chunk_pos,
    int cell_size,
    std::int32_t min_y,
    std::int32_t max_y,
    const MeshOptions& options) {
    if (snapshot.block_interner == nullptr || snapshot.biome_interner == nullptr) {
        return io::make_error("ChunkGridSnapshot missing block/biome interners");
    }

    const int step = (cell_size <= 2) ? 2 : 4;
    const int grid_n = 16 / step; // 8 or 4 cells per axis
    const std::int32_t y0 = std::min(min_y, max_y);
    const std::int32_t y1 = std::max(min_y, max_y);
    const std::int32_t scan_y_hi = options.surface_skip_nether_ceiling
        ? std::min<std::int32_t>(y1, 126)
        : y1;

    MeshResult result;
    result.origin = world::BlockPos{chunk_pos.x * 16, 0, chunk_pos.z * 16};

    auto cit = snapshot.chunks.find(chunk_pos);
    if (cit == snapshot.chunks.end() || cit->second == nullptr) {
        return result;
    }

    const auto& block_interner = *snapshot.block_interner;
    const auto& biome_interner = *snapshot.biome_interner;

    struct StateColorInfo {
        std::array<std::uint8_t, 4> base_rgba{140, 140, 140, 255};
        TintKind tint_kind = TintKind::None;
        bool is_water = false;
    };
    std::unordered_map<world::RuntimeStateId, StateColorInfo> color_cache;

    auto resolve_state_color = [&](world::RuntimeStateId sid) -> const StateColorInfo& {
        if (auto it = color_cache.find(sid); it != color_cache.end()) {
            return it->second;
        }
        StateColorInfo info{};
        const auto& st = block_interner.get(sid);
        const FluidKind fl = detect_fluid_kind(st);
        if (fl == FluidKind::Water) {
            info.is_water = true;
            info.tint_kind = TintKind::Water;
            if (auto t = textures.load_texture("minecraft:block/water_still"); t && t.value()) {
                info.base_rgba = t.value()->average_rgba;
                info.base_rgba[3] = 255;
            } else {
                info.base_rgba = {76, 124, 198, 255};
            }
            return color_cache.emplace(sid, info).first->second;
        }
        if (fl == FluidKind::Lava) {
            if (auto t = textures.load_texture("minecraft:block/lava_still"); t && t.value()) {
                info.base_rgba = t.value()->average_rgba;
                info.base_rgba[3] = 255;
            } else {
                info.base_rgba = {224, 102, 32, 255};
            }
            return color_cache.emplace(sid, info).first->second;
        }

        const auto app = models.resolve(st.id, st.properties, 0);
        if (!app.is_missing_fallback && !app.parts.empty()) {
            std::string top_tex;
            int top_tint = -1;
            for (const auto& part : app.parts) {
                if (!part.model) continue;
                for (const auto& elem : part.model->elements) {
                    const auto& up_f = elem.faces[static_cast<std::size_t>(assets::Direction::Up)];
                    if (up_f.has_value() && !up_f->texture.empty()) {
                        top_tex = up_f->texture;
                        top_tint = up_f->tintindex;
                        break;
                    }
                    for (const auto& f : elem.faces) {
                        if (f.has_value() && !f->texture.empty()) {
                            top_tex = f->texture;
                            top_tint = f->tintindex;
                            break;
                        }
                    }
                    if (!top_tex.empty()) break;
                }
                if (top_tex.empty()) {
                    if (auto pit = part.model->textures.find("particle"); pit != part.model->textures.end()) {
                        top_tex = pit->second;
                    }
                }
                if (!top_tex.empty()) break;
            }
            if (!top_tex.empty()) {
                if (auto t = textures.load_texture(top_tex); t && t.value() && t.value()->average_rgba[3] > 0) {
                    info.base_rgba = t.value()->average_rgba;
                    info.base_rgba[3] = 255;
                    if (top_tint >= 0) {
                        info.tint_kind = assets::classify_block_tint(st.id);
                    }
                    return color_cache.emplace(sid, info).first->second;
                }
            }
        }

        bool use_bio = false;
        TintKind tk = TintKind::None;
        info.base_rgba = procedural_fallback_block_color(st, use_bio, tk);
        info.base_rgba[3] = 255;
        if (use_bio) {
            info.tint_kind = tk;
        }
        return color_cache.emplace(sid, info).first->second;
    };

    auto sample_top_column = [&](std::int32_t wx, std::int32_t wz, std::int32_t& out_y, world::RuntimeStateId& out_sid, world::BiomeId& out_bid) -> bool {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = snapshot.chunks.find(cp);
        if (it == snapshot.chunks.end() || it->second == nullptr) {
            return false;
        }
        const world::ChunkData& ch = *it->second;
        const int lx = world::block_local_in_section(wx);
        const int lz = world::block_local_in_section(wz);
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
                const auto only = sec->block_palette().empty() ? world::kAirStateId : sec->block_palette()[0];
                const auto& st = block_interner.get(only);
                const bool empty =
                    (only == world::kAirStateId) || st.is_air() ||
                    is_skipped_technical_block(st.id, options) ||
                    is_block_hidden_by_filter(st, options) ||
                    (!options.include_fluids && detect_fluid_kind(st) != FluidKind::None);
                if (empty) {
                    passed_ceiling = true;
                    continue;
                }
                if (!passed_ceiling) {
                    continue;
                }
                out_y = std::min(scan_y_hi, base_y + 15);
                out_sid = only;
                out_bid = ch.get_biome(lx, out_y, lz);
                return true;
            }
            const int ly_hi = std::min<int>(15, static_cast<int>(scan_y_hi - base_y));
            const int ly_lo = std::max<int>(0, static_cast<int>(y0 - base_y));
            for (int ly = ly_hi; ly >= ly_lo; --ly) {
                const auto sid = sec->get_block(lx, ly, lz);
                if (sid == world::kAirStateId) {
                    passed_ceiling = true;
                    continue;
                }
                const auto& st = block_interner.get(sid);
                const bool empty =
                    st.is_air() ||
                    is_skipped_technical_block(st.id, options) ||
                    is_block_hidden_by_filter(st, options) ||
                    (!options.include_fluids && detect_fluid_kind(st) != FluidKind::None);
                if (empty) {
                    passed_ceiling = true;
                    continue;
                }
                if (!passed_ceiling) {
                    continue;
                }
                out_y = base_y + ly;
                out_sid = sid;
                out_bid = ch.get_biome(lx, out_y, lz);
                return true;
            }
        }
        return false;
    };

    struct LodCell {
        bool valid = false;
        std::int32_t top_y = 0;
        std::array<std::uint8_t, 4> rgba{140, 140, 140, 255};
    };

    // (grid_n + 2) x (grid_n + 2) с 1-ячеечной рамкой соседей для бесшовных склонов между чанками
    const int stride = grid_n + 2;
    std::vector<LodCell> grid(static_cast<std::size_t>(stride * stride));

    const std::int32_t base_wx = chunk_pos.x * 16;
    const std::int32_t base_wz = chunk_pos.z * 16;

    for (int gz = -1; gz <= grid_n; ++gz) {
        for (int gx = -1; gx <= grid_n; ++gx) {
            const std::int32_t cell_wx0 = base_wx + gx * step;
            const std::int32_t cell_wz0 = base_wz + gz * step;
            const bool is_border = (gx < 0 || gx >= grid_n || gz < 0 || gz >= grid_n);

            // Внутри чанка берём медианную высоту по выборке (чтобы отдельные верхушки елей не раздували 4x4 столбы)
            // и усредняем палитру; на границе берём 1 точку для плавных стыков склонов.
            std::int32_t sample_ys[16];
            int sample_y_cnt = 0;
            std::uint32_t sr = 0, sg = 0, sb = 0, scnt = 0;
            const int sample_step = is_border ? step : std::max(1, step / 2);
            for (int dz = 0; dz < step; dz += sample_step) {
                for (int dx = 0; dx < step; dx += sample_step) {
                    std::int32_t sy = 0;
                    world::RuntimeStateId ssid = world::kAirStateId;
                    world::BiomeId sbid = world::kDefaultBiomeId;
                    if (!sample_top_column(cell_wx0 + dx, cell_wz0 + dz, sy, ssid, sbid)) {
                        continue;
                    }
                    ++result.stats.blocks_visited;
                    ++result.stats.non_air_blocks;
                    if (sample_y_cnt < 16) {
                        sample_ys[sample_y_cnt++] = sy;
                    }
                    if (!is_border) {
                        const auto& cinfo = resolve_state_color(ssid);
                        std::array<std::uint8_t, 4> col = cinfo.base_rgba;
                        if (cinfo.tint_kind != TintKind::None) {
                            std::array<std::uint8_t, 4> tint{255, 255, 255, 255};
                            if (cinfo.tint_kind == TintKind::SpruceFixed) tint = {0x61, 0x99, 0x61, 255};
                            else if (cinfo.tint_kind == TintKind::BirchFixed) tint = {0x80, 0xA7, 0x55, 255};
                            else if (cinfo.tint_kind == TintKind::LilyPadFixed) tint = {0x20, 0x80, 0x30, 255};
                            else if (cinfo.tint_kind == TintKind::DryFoliage) tint = {0xA3, 0x75, 0x46, 255};
                            else {
                                const auto bc = biomes.get_colors(biome_interner.get(sbid));
                                const assets::RgbColor c = (cinfo.tint_kind == TintKind::Foliage)
                                    ? bc.foliage
                                    : ((cinfo.tint_kind == TintKind::Water) ? bc.water : bc.grass);
                                tint = {c.r, c.g, c.b, 255};
                            }
                            col[0] = static_cast<std::uint8_t>((static_cast<unsigned>(col[0]) * tint[0]) / 255U);
                            col[1] = static_cast<std::uint8_t>((static_cast<unsigned>(col[1]) * tint[1]) / 255U);
                            col[2] = static_cast<std::uint8_t>((static_cast<unsigned>(col[2]) * tint[2]) / 255U);
                        }
                        sr += col[0];
                        sg += col[1];
                        sb += col[2];
                        ++scnt;
                    }
                }
            }

            if (sample_y_cnt > 0) {
                std::sort(sample_ys, sample_ys + sample_y_cnt);
                const std::int32_t chosen_y = sample_ys[sample_y_cnt / 2];
                LodCell& cell = grid[static_cast<std::size_t>((gz + 1) * stride + (gx + 1))];
                cell.valid = true;
                cell.top_y = chosen_y;
                if (scnt > 0) {
                    cell.rgba = {
                        static_cast<std::uint8_t>(sr / scnt),
                        static_cast<std::uint8_t>(sg / scnt),
                        static_cast<std::uint8_t>(sb / scnt),
                        255,
                    };
                }
            }
        }
    }

    BatchCollector collector(textures, result);
    const std::string lod_tex = "mmep:solid_fallback";
    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    const float fstep = static_cast<float>(step);

    for (int gz = 0; gz < grid_n; ++gz) {
        for (int gx = 0; gx < grid_n; ++gx) {
            const LodCell& cell = grid[static_cast<std::size_t>((gz + 1) * stride + (gx + 1))];
            if (!cell.valid) {
                continue;
            }
            const float x0 = static_cast<float>(gx * step);
            const float x1 = x0 + fstep;
            const float z0 = static_cast<float>(gz * step);
            const float z1 = z0 + fstep;
            const float y_top = static_cast<float>(cell.top_y + 1);

            // 1. Верхняя горизонтальная грань макро-колонны
            const std::array<Vec3, 4> top_q{{
                {x0, y_top, z0},
                {x0, y_top, z1},
                {x1, y_top, z1},
                {x1, y_top, z0},
            }};
            collector.emit_quad(lod_tex, assets::AlphaClass::Opaque, top_q, {0.0f, 1.0f, 0.0f}, full_uv, cell.rgba);

            // 2. Вертикальные обрывы (skirts) к более низким соседним макро-колоннам
            const std::array<std::uint8_t, 4> side_rgba{
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[0]) * 215U) / 255U),
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[1]) * 215U) / 255U),
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[2]) * 215U) / 255U),
                255,
            };

            auto emit_skirt = [&](int ngx, int ngz, assets::Direction dir) {
                const LodCell& nb = grid[static_cast<std::size_t>((ngz + 1) * stride + (ngx + 1))];
                std::int32_t bot_y = cell.top_y - 3;
                if (nb.valid) {
                    if (nb.top_y >= cell.top_y) {
                        return;
                    }
                    bot_y = nb.top_y;
                }
                const float y_bot = static_cast<float>(std::max(y0, bot_y));
                if (y_top - y_bot < 0.5f) {
                    return;
                }
                const auto corners = build_face_corners({x0, y_bot, z0}, {x1, y_top, z1}, dir);
                const auto off = direction_offset(dir);
                collector.emit_quad(
                    lod_tex,
                    assets::AlphaClass::Opaque,
                    corners,
                    {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)},
                    full_uv,
                    side_rgba);
            };

            emit_skirt(gx, gz - 1, assets::Direction::North);
            emit_skirt(gx, gz + 1, assets::Direction::South);
            emit_skirt(gx - 1, gz, assets::Direction::West);
            emit_skirt(gx + 1, gz, assets::Direction::East);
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
