// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace mmep::mod_codecs {
namespace {

constexpr std::size_t kMaxBoxesPerLittleTilesBlock = 4096;
constexpr int kMaxLittleTilesChildDepth = 8;

struct LittleBox {
    std::int32_t min_x = 0;
    std::int32_t min_y = 0;
    std::int32_t min_z = 0;
    std::int32_t max_x = 0;
    std::int32_t max_y = 0;
    std::int32_t max_z = 0;
    std::size_t material_idx = 0;
    std::array<std::uint8_t, 4> tint_rgba = {255, 255, 255, 255};
};

struct LittleMaterialEntry {
    world::BlockState state;
    detail::ResolvedFaceMaterial faces;
};

std::array<std::uint8_t, 4> decode_little_argb(std::int32_t argb) noexcept {
    if (argb == -1) {
        return {255, 255, 255, 255};
    }
    const std::uint32_t u = static_cast<std::uint32_t>(argb);
    const std::uint8_t a = static_cast<std::uint8_t>((u >> 24U) & 0xFFU);
    const std::uint8_t r = static_cast<std::uint8_t>((u >> 16U) & 0xFFU);
    const std::uint8_t g = static_cast<std::uint8_t>((u >> 8U) & 0xFFU);
    const std::uint8_t b = static_cast<std::uint8_t>(u & 0xFFU);
    return {r, g, b, (a == 0U) ? std::uint8_t{255} : a};
}

void collect_tiles_compound(
    const nbt::NbtCompound& tiles_compound,
    std::int32_t grid,
    const ModCodecContext& ctx,
    std::vector<LittleMaterialEntry>& materials,
    std::unordered_map<std::string, std::size_t>& material_index_map,
    std::vector<LittleBox>& out_boxes) {
    for (const auto& [blockstate_key, tag] : tiles_compound.entries) {
        if (out_boxes.size() >= kMaxBoxesPerLittleTilesBlock) {
            break;
        }
        const auto* list = tag.as_list();
        if (list == nullptr || list->items.empty()) {
            continue;
        }

        std::size_t mat_idx = 0;
        if (auto it = material_index_map.find(blockstate_key); it != material_index_map.end()) {
            mat_idx = it->second;
        } else {
            LittleMaterialEntry entry{};
            entry.state = detail::parse_blockstate_string(blockstate_key);
            entry.faces = detail::resolve_material_faces(ctx, entry.state);
            mat_idx = materials.size();
            materials.push_back(std::move(entry));
            material_index_map.emplace(blockstate_key, mat_idx);
        }

        std::array<std::uint8_t, 4> active_tint = {255, 255, 255, 255};
        for (const auto& item : list->items) {
            if (out_boxes.size() >= kMaxBoxesPerLittleTilesBlock) {
                break;
            }
            const auto* ia = item.as_int_array();
            if (ia == nullptr || ia->empty()) {
                continue;
            }
            if (ia->size() == 1) {
                active_tint = decode_little_argb((*ia)[0]);
                continue;
            }

            std::int32_t x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
            if (ia->size() == 6) {
                // Classic LittleTiles box: [minX, minY, minZ, maxX, maxY, maxZ]
                x0 = (*ia)[0]; y0 = (*ia)[1]; z0 = (*ia)[2];
                x1 = (*ia)[3]; y1 = (*ia)[4]; z1 = (*ia)[5];
            } else if (ia->size() >= 7) {
                // LittleTiles v1.6+ box: [packed_flags, minX, minY, minZ, maxX, maxY, maxZ, ...]
                // (or older transformable box with [minX..maxZ, extra...])
                const bool shifted_valid =
                    (*ia)[1] >= 0 && (*ia)[2] >= 0 && (*ia)[3] >= 0 &&
                    (*ia)[1] < (*ia)[4] && (*ia)[2] < (*ia)[5] && (*ia)[3] < (*ia)[6] &&
                    (*ia)[4] <= grid && (*ia)[5] <= grid && (*ia)[6] <= grid;
                if (shifted_valid) {
                    x0 = (*ia)[1]; y0 = (*ia)[2]; z0 = (*ia)[3];
                    x1 = (*ia)[4]; y1 = (*ia)[5]; z1 = (*ia)[6];
                } else {
                    x0 = (*ia)[0]; y0 = (*ia)[1]; z0 = (*ia)[2];
                    x1 = (*ia)[3]; y1 = (*ia)[4]; z1 = (*ia)[5];
                }
            } else {
                continue;
            }

            x0 = std::clamp<std::int32_t>(x0, 0, grid);
            y0 = std::clamp<std::int32_t>(y0, 0, grid);
            z0 = std::clamp<std::int32_t>(z0, 0, grid);
            x1 = std::clamp<std::int32_t>(x1, 0, grid);
            y1 = std::clamp<std::int32_t>(y1, 0, grid);
            z1 = std::clamp<std::int32_t>(z1, 0, grid);
            if (x0 >= x1 || y0 >= y1 || z0 >= z1) {
                continue;
            }

            LittleBox box{};
            box.min_x = x0; box.min_y = y0; box.min_z = z0;
            box.max_x = x1; box.max_y = y1; box.max_z = z1;
            box.material_idx = mat_idx;
            box.tint_rgba = active_tint;
            out_boxes.push_back(box);
        }
    }
}

void walk_little_content(
    const nbt::NbtCompound& content,
    std::int32_t grid,
    const ModCodecContext& ctx,
    std::vector<LittleMaterialEntry>& materials,
    std::unordered_map<std::string, std::size_t>& material_index_map,
    std::vector<LittleBox>& out_boxes,
    int depth) {
    if (depth > kMaxLittleTilesChildDepth || out_boxes.size() >= kMaxBoxesPerLittleTilesBlock) {
        return;
    }
    if (const auto* tiles = content.get_compound("tiles")) {
        collect_tiles_compound(*tiles, grid, ctx, materials, material_index_map, out_boxes);
    }
    if (const auto* children = content.get_list("children")) {
        for (const auto& child_tag : children->items) {
            if (out_boxes.size() >= kMaxBoxesPerLittleTilesBlock) {
                break;
            }
            if (const auto* child_comp = child_tag.as_compound()) {
                std::int32_t child_grid = grid;
                if (auto g = child_comp->get_int("grid"); g.has_value() && *g >= 1 && *g <= 256) {
                    child_grid = *g;
                }
                if (const auto* sub_content = child_comp->get_compound("content")) {
                    walk_little_content(
                        *sub_content, child_grid, ctx, materials, material_index_map, out_boxes, depth + 1);
                } else {
                    walk_little_content(
                        *child_comp, child_grid, ctx, materials, material_index_map, out_boxes, depth + 1);
                }
            }
        }
    }
}

class LittleTilesCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "littletiles"; }
    int priority() const noexcept override { return 100; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("littletiles:tiles")) {
            return true;
        }
        return block_entity != nullptr && block_entity->id.starts_with("littletiles:tiles");
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("littletiles:tiles")) {
            // Sub-voxel blocks are rarely full 16x16x16 opaque cubes; never cull adjacent solid blocks.
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.block_entity == nullptr || ctx.block_entity->raw_nbt.empty()) {
            return true; // Empty LittleTiles placeholder has no geometry to fall back to
        }

        auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt);
        if (!parsed.ok()) {
            return true;
        }
        const auto* root = parsed.value().tag.as_compound();
        if (root == nullptr) {
            return true;
        }

        std::int32_t grid = 16;
        if (auto g = root->get_int("grid"); g.has_value() && *g >= 1 && *g <= 256) {
            grid = *g;
        } else if (auto gb = root->get_byte("grid"); gb.has_value() && *gb >= 1) {
            grid = static_cast<std::int32_t>(*gb);
        }

        std::vector<LittleMaterialEntry> materials;
        std::unordered_map<std::string, std::size_t> material_index_map;
        std::vector<LittleBox> boxes;

        if (const auto* content = root->get_compound("content")) {
            walk_little_content(*content, grid, ctx, materials, material_index_map, boxes, 0);
        }
        if (boxes.empty()) {
            // Legacy LittleTiles layout with `tiles` directly at BlockEntity root
            if (const auto* root_tiles = root->get_compound("tiles")) {
                collect_tiles_compound(*root_tiles, grid, ctx, materials, material_index_map, boxes);
            }
        }
        if (boxes.empty()) {
            return true;
        }

        // Precompute full-opaque neighbor occlusion flags for faces flush against the 0..grid cell boundary
        std::array<bool, 6> opaque_neighbor = {false, false, false, false, false, false};
        if (ctx.face_culling) {
            for (int di = 0; di < 6; ++di) {
                const auto dir = static_cast<assets::Direction>(di);
                if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
                    opaque_neighbor[static_cast<std::size_t>(di)] = true;
                    continue;
                }
                const auto off = detail::dir_offset(dir);
                const auto n_sid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                if (n_sid != world::kAirStateId && ctx.is_full_opaque_neighbor(n_sid)) {
                    opaque_neighbor[static_cast<std::size_t>(di)] = true;
                }
            }
        }

        // Plane-bucketed O(N) internal sibling-box face culling for opaque sub-boxes.
        // Key: (axis 0=X,1=Y,2=Z, side 0=min_plane,1=max_plane, plane_coord) -> list of box indices.
        struct PlaneKey {
            std::uint8_t axis = 0;
            std::uint8_t is_max = 0;
            std::int32_t coord = 0;
            bool operator==(const PlaneKey&) const noexcept = default;
        };
        struct PlaneKeyHash {
            std::size_t operator()(const PlaneKey& k) const noexcept {
                return (static_cast<std::size_t>(k.coord) << 3U) ^
                       (static_cast<std::size_t>(k.axis) << 1U) ^
                       static_cast<std::size_t>(k.is_max);
            }
        };
        std::unordered_map<PlaneKey, std::vector<std::size_t>, PlaneKeyHash> opaque_planes;
        if (ctx.face_culling && boxes.size() > 1) {
            opaque_planes.reserve(boxes.size() * 2);
            for (std::size_t i = 0; i < boxes.size(); ++i) {
                const auto& b = boxes[i];
                if (!materials[b.material_idx].faces.is_opaque) {
                    continue;
                }
                opaque_planes[{0, 0, b.min_x}].push_back(i);
                opaque_planes[{0, 1, b.max_x}].push_back(i);
                opaque_planes[{1, 0, b.min_y}].push_back(i);
                opaque_planes[{1, 1, b.max_y}].push_back(i);
                opaque_planes[{2, 0, b.min_z}].push_back(i);
                opaque_planes[{2, 1, b.max_z}].push_back(i);
            }
        }

        auto is_internally_covered = [&](std::size_t idx, assets::Direction dir) -> bool {
            if (!ctx.face_culling || opaque_planes.empty()) {
                return false;
            }
            const auto& b = boxes[idx];
            PlaneKey opp{};
            switch (dir) {
                case assets::Direction::West:  opp = {0, 1, b.min_x}; break;
                case assets::Direction::East:  opp = {0, 0, b.max_x}; break;
                case assets::Direction::Down:  opp = {1, 1, b.min_y}; break;
                case assets::Direction::Up:    opp = {1, 0, b.max_y}; break;
                case assets::Direction::North: opp = {2, 1, b.min_z}; break;
                case assets::Direction::South: opp = {2, 0, b.max_z}; break;
            }
            auto it = opaque_planes.find(opp);
            if (it == opaque_planes.end()) {
                return false;
            }
            for (const std::size_t other_idx : it->second) {
                if (other_idx == idx) continue;
                const auto& o = boxes[other_idx];
                switch (dir) {
                    case assets::Direction::West:
                    case assets::Direction::East:
                        if (o.min_y <= b.min_y && o.max_y >= b.max_y &&
                            o.min_z <= b.min_z && o.max_z >= b.max_z) return true;
                        break;
                    case assets::Direction::Down:
                    case assets::Direction::Up:
                        if (o.min_x <= b.min_x && o.max_x >= b.max_x &&
                            o.min_z <= b.min_z && o.max_z >= b.max_z) return true;
                        break;
                    case assets::Direction::North:
                    case assets::Direction::South:
                        if (o.min_x <= b.min_x && o.max_x >= b.max_x &&
                            o.min_y <= b.min_y && o.max_y >= b.max_y) return true;
                        break;
                }
            }
            return false;
        };

        const float inv_grid = 1.0f / static_cast<float>(grid);
        const float bx = ctx.local_base[0];
        const float by = ctx.local_base[1];
        const float bz = ctx.local_base[2];

        for (std::size_t bi = 0; bi < boxes.size(); ++bi) {
            const auto& b = boxes[bi];
            const auto& mat = materials[b.material_idx];
            const detail::Vec3 lo{
                static_cast<float>(b.min_x) * inv_grid,
                static_cast<float>(b.min_y) * inv_grid,
                static_cast<float>(b.min_z) * inv_grid,
            };
            const detail::Vec3 hi{
                static_cast<float>(b.max_x) * inv_grid,
                static_cast<float>(b.max_y) * inv_grid,
                static_cast<float>(b.max_z) * inv_grid,
            };

            const bool is_leaf_mat = mat.state.id.ends_with("_leaves");
            std::optional<assets::AlphaClass> alpha_ov = mat.faces.alpha_override;
            if (!alpha_ov.has_value() && is_leaf_mat && ctx.solid_leaves) {
                alpha_ov = assets::AlphaClass::Opaque;
            }

            for (int di = 0; di < 6; ++di) {
                const auto dir = static_cast<assets::Direction>(di);
                // Cull flush outer faces against solid neighbor world blocks
                if (opaque_neighbor[static_cast<std::size_t>(di)]) {
                    const bool on_outer =
                        (dir == assets::Direction::Down  && b.min_y == 0) ||
                        (dir == assets::Direction::Up    && b.max_y == grid) ||
                        (dir == assets::Direction::North && b.min_z == 0) ||
                        (dir == assets::Direction::South && b.max_z == grid) ||
                        (dir == assets::Direction::West  && b.min_x == 0) ||
                        (dir == assets::Direction::East  && b.max_x == grid);
                    if (on_outer) {
                        continue;
                    }
                }
                if (is_internally_covered(bi, dir)) {
                    continue;
                }

                const std::string& tex_id = mat.faces.face_textures[static_cast<std::size_t>(di)];
                auto corners = detail::build_box_face_corners(lo, hi, dir);
                for (auto& p : corners) {
                    p[0] += bx;
                    p[1] += by;
                    p[2] += bz;
                }
                const auto off = detail::dir_offset(dir);
                ModQuad q{};
                q.texture_id = tex_id;
                q.alpha_override = alpha_ov;
                q.corners = corners;
                q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                q.uvs = detail::build_box_face_uvs(lo, hi, dir);
                q.color = detail::resolve_face_color(
                    ctx,
                    mat.state,
                    tex_id,
                    mat.faces.tint_kind,
                    mat.faces.face_tint_index[static_cast<std::size_t>(di)],
                    b.tint_rgba);
                q.emissive = 0;
                out.emit_quad(q);
            }
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_little_tiles_codec() {
    return std::make_unique<LittleTilesCodec>();
}

} // namespace mmep::mod_codecs
