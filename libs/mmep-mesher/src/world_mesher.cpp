// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mesher/world_mesher.hpp"

#include <algorithm>
#include <array>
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

assets::Direction rotate_direction(assets::Direction dir, int rot_x, int rot_y) noexcept {
    const int steps_x = ((rot_x / 90) % 4 + 4) % 4;
    const int steps_y = ((rot_y / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_x; ++i) {
        dir = rotate_direction_x_cw(dir);
    }
    for (int i = 0; i < steps_y; ++i) {
        dir = rotate_direction_y_cw(dir);
    }
    return dir;
}

Vec3 rotate_point_element(Vec3 p, const assets::ElementRotation& rot) noexcept {
    const float rad = rot.angle * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float ox = rot.origin[0] * kInv16;
    const float oy = rot.origin[1] * kInv16;
    const float oz = rot.origin[2] * kInv16;

    float x = p[0] - ox;
    float y = p[1] - oy;
    float z = p[2] - oz;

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

Vec3 rotate_point_variant(Vec3 p, int rot_x, int rot_y) noexcept {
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

enum class TintKind : std::uint8_t { Grass, Foliage, Water, SpruceFixed, BirchFixed };

TintKind classify_block_tint(std::string_view block_id) noexcept {
    if (block_id == "minecraft:spruce_leaves") {
        return TintKind::SpruceFixed;
    }
    if (block_id == "minecraft:birch_leaves") {
        return TintKind::BirchFixed;
    }
    if (block_id == "minecraft:water" || block_id == "minecraft:water_cauldron") {
        return TintKind::Water;
    }
    if (block_id.find("leaves") != std::string_view::npos ||
        block_id == "minecraft:vine" ||
        block_id == "minecraft:lily_pad") {
        return TintKind::Foliage;
    }
    return TintKind::Grass;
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

    // Pre-fetch chunks covering selection + border (for fast neighbor culling & biome blending)
    const int border = std::max(1, options.biome_blend_radius);
    const std::int32_t cx_min = world::block_to_chunk(x0 - border);
    const std::int32_t cx_max = world::block_to_chunk(x1 + border);
    const std::int32_t cz_min = world::block_to_chunk(z0 - border);
    const std::int32_t cz_max = world::block_to_chunk(z1 + border);

    std::map<world::ChunkPos, const world::ChunkData*> chunk_cache;
    for (std::int32_t cz = cz_min; cz <= cz_max; ++cz) {
        for (std::int32_t cx = cx_min; cx <= cx_max; ++cx) {
            auto c_res = session.get_chunk(world::ChunkPos{cx, cz});
            if (!c_res) {
                return c_res.error();
            }
            if (c_res.value() != nullptr) {
                chunk_cache.emplace(world::ChunkPos{cx, cz}, c_res.value());
            }
        }
    }

    auto get_block_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::RuntimeStateId {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end()) {
            return world::kAirStateId;
        }
        return it->second->get_block(
            world::block_local_in_section(wx), wy, world::block_local_in_section(wz));
    };

    auto get_biome_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::BiomeId {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end()) {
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
        const auto& st = session.block_interner().get(sid);
        if (st.is_air() || detect_fluid_kind(st) != FluidKind::None) {
            full_opaque_cache.emplace(sid, false);
            return false;
        }
        const auto app = models.resolve(st.id, st.properties, 0);
        bool opaque = app.is_full_opaque_cube;
        if (opaque && !app.parts.empty()) {
            // Verify the primary block texture is actually Opaque (excludes glass, leaves, ice)
            for (const auto& elem : app.parts.front().model->elements) {
                for (const auto& f : elem.faces) {
                    if (f.has_value() && !f->texture.empty()) {
                        if (auto t = textures.load_texture(f->texture)) {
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

    auto sample_blended_tint = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz, TintKind kind)
        -> std::array<std::uint8_t, 4> {
        if (kind == TintKind::SpruceFixed) return {0x61, 0x99, 0x61, 255};
        if (kind == TintKind::BirchFixed)  return {0x80, 0xA7, 0x55, 255};

        const int r = std::max(0, options.biome_blend_radius);
        std::uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                const auto bid = get_biome_fast(wx + dx, wy, wz + dz);
                const auto& bname = session.biome_interner().get(bid);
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

    // Optional Cave Culling: 6-neighbor BFS through non-opaque cells starting from sky/open air
    const std::size_t box_w = static_cast<std::size_t>(x1 - x0 + 1);
    const std::size_t box_h = static_cast<std::size_t>(y1 - y0 + 1);
    const std::size_t box_l = static_cast<std::size_t>(z1 - z0 + 1);
    std::vector<std::uint8_t> cave_reachable;
    std::vector<std::uint8_t> cave_solid;

    auto cell_index = [&](std::size_t lx, std::size_t ly, std::size_t lz) noexcept -> std::size_t {
        return (ly * box_l + lz) * box_w + lx;
    };

    if (options.cull_caves) {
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

    for (std::int32_t wy = y0; wy <= y1; ++wy) {
        for (std::int32_t wz = z0; wz <= z1; ++wz) {
            for (std::int32_t wx = x0; wx <= x1; ++wx) {
                ++result.stats.blocks_visited;
                const auto sid = get_block_fast(wx, wy, wz);
                if (sid == world::kAirStateId) {
                    continue;
                }
                const auto& st = session.block_interner().get(sid);
                if (st.is_air()) {
                    continue;
                }
                ++result.stats.non_air_blocks;

                if (options.cull_caves) {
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
                        (detect_fluid_kind(session.block_interner().get(above_sid)) == fluid);
                    const float top_y = same_above ? 1.0f : (14.0f * kInv16);
                    const std::string ftex = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_still"
                        : "minecraft:block/lava_still";
                    const assets::AlphaClass fbucket = (fluid == FluidKind::Water)
                        ? assets::AlphaClass::Translucent
                        : assets::AlphaClass::Opaque;
                    const auto fcolor = (fluid == FluidKind::Water)
                        ? sample_blended_tint(wx, wy, wz, TintKind::Water)
                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};

                    const Vec3 lo{0.0f, 0.0f, 0.0f};
                    const Vec3 hi{1.0f, top_y, 1.0f};
                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};

                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        const auto off = direction_offset(dir);
                        const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                        if (options.face_culling && n_sid != world::kAirStateId) {
                            if (detect_fluid_kind(session.block_interner().get(n_sid)) == fluid ||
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
                    ++result.stats.missing_model_blocks;
                    ++result.stats.missing_block_counts[st.id];
                    if (!options.emit_missing_cubes) {
                        continue;
                    }
                    const Vec3 lo{0.0f, 0.0f, 0.0f};
                    const Vec3 hi{1.0f, 1.0f, 1.0f};
                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        const auto off = direction_offset(dir);
                        if (options.face_culling &&
                            is_full_opaque_occluder(get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz))) {
                            ++result.stats.faces_culled;
                            continue;
                        }
                        auto corners = build_face_corners(lo, hi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        collector.emit_quad(
                            "mmep:missing",
                            assets::AlphaClass::Opaque,
                            corners,
                            {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)},
                            full_uv,
                            {255, 0, 255, 255});
                    }
                    continue;
                }

                const TintKind tint_kind = classify_block_tint(st.id);

                for (const auto& part : app.parts) {
                    if (!part.model) {
                        continue;
                    }
                    const auto& model = *part.model;

                    // 2a. Custom Forge/NeoForge OBJ triangles
                    for (const auto& tri : model.obj_triangles) {
                        std::array<Vec3, 3> tp{};
                        std::array<Vec3, 3> tn{};
                        for (std::size_t k = 0; k < 3; ++k) {
                            Vec3 p = rotate_point_variant(tri.pos[k], part.rot_x, part.rot_y);
                            tp[k] = {p[0] + bx, p[1] + by, p[2] + bz};
                            Vec3 n = rotate_point_variant(
                                {tri.normal[k][0] + 0.5f, tri.normal[k][1] + 0.5f, tri.normal[k][2] + 0.5f},
                                part.rot_x, part.rot_y);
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
                                const auto world_cull_dir = rotate_direction(*face.cullface, part.rot_x, part.rot_y);
                                const auto off = direction_offset(world_cull_dir);
                                const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                                if (n_sid != world::kAirStateId) {
                                    bool culled = is_full_opaque_occluder(n_sid);
                                    // Cull internal faces between identical translucent/glass blocks
                                    if (!culled && n_sid == sid && app.is_full_opaque_cube) {
                                        culled = true;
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
                                p = rotate_point_variant(p, part.rot_x, part.rot_y);
                            }

                            const Vec3 normal = compute_quad_normal(corners[0], corners[1], corners[2]);

                            // Micro-offset coplanar overlay faces (grass side overlay) and zero-thickness decals/posters
                            const bool is_overlay = (elem_idx > 0 && face.tintindex >= 0);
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
                            const auto color = (face.tintindex >= 0)
                                ? sample_blended_tint(wx, wy, wz, tint_kind)
                                : std::array<std::uint8_t, 4>{255, 255, 255, 255};

                            collector.emit_quad(face.texture, std::nullopt, corners, normal, uvs, color);
                        }
                    }
                }
            }
        }
    }

    return result;
}

} // namespace mmep::mesher
