// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace mmep::mod_codecs {
namespace {

struct FaceAxes {
    detail::DirOffset right;
    detail::DirOffset down; // +V direction on the face
};

FaceAxes face_tangent_axes(assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::North: return {{-1, 0, 0}, {0, -1, 0}};
        case assets::Direction::South: return {{ 1, 0, 0}, {0, -1, 0}};
        case assets::Direction::West:  return {{ 0, 0, 1}, {0, -1, 0}};
        case assets::Direction::East:  return {{ 0, 0,-1}, {0, -1, 0}};
        case assets::Direction::Up:    return {{ 1, 0, 0}, {0,  0, 1}};
        case assets::Direction::Down:  return {{ 1, 0, 0}, {0,  0,-1}};
    }
    return {{1, 0, 0}, {0, -1, 0}};
}

int positive_mod(std::int32_t v, int m) noexcept {
    if (m <= 1) return 0;
    const int r = v % m;
    return (r < 0) ? (r + m) : r;
}

std::pair<int, int> select_connected_tile(
    const assets::SpriteSheetMeta& sheet,
    std::int32_t wx,
    std::int32_t wy,
    std::int32_t wz,
    assets::Direction dir,
    bool conn_left,
    bool conn_right,
    bool conn_up,
    bool conn_down) noexcept {
    const int cols = std::max(1, sheet.cols);
    const int rows = std::max(1, sheet.rows);

    switch (sheet.kind) {
        case assets::SpriteSheetKind::CtmPattern: {
            int u = 0;
            int v = 0;
            switch (dir) {
                case assets::Direction::North: u = -wx; v = -wy; break;
                case assets::Direction::South: u =  wx; v = -wy; break;
                case assets::Direction::West:  u =  wz; v = -wy; break;
                case assets::Direction::East:  u = -wz; v = -wy; break;
                case assets::Direction::Up:    u =  wx; v =  wz; break;
                case assets::Direction::Down:  u =  wx; v = -wz; break;
            }
            return {positive_mod(u, cols), positive_mod(v, rows)};
        }
        case assets::SpriteSheetKind::CtmRandom:
        case assets::SpriteSheetKind::FusionRandom: {
            const std::uint64_t h = assets::hash_block_position(wx, wy, wz) ^
                                    (static_cast<std::uint64_t>(dir) * 0x9E3779B97F4A7C15ULL);
            const int total = std::max(1, cols * rows);
            const int idx = static_cast<int>(h % static_cast<std::uint64_t>(total));
            return {idx % cols, idx / cols};
        }
        case assets::SpriteSheetKind::CtmHorizontal: {
            // Horizontal strip / 2x2: 0=isolated, 1=left-end (conn_right), 2=middle (both), 3=right-end (conn_left)
            int idx = 0;
            if (conn_left && conn_right) idx = 2;
            else if (conn_right) idx = 1;
            else if (conn_left) idx = 3;
            if (cols == 4 && rows == 1) return {idx, 0};
            if (cols == 2 && rows == 2) return {idx % 2, idx / 2};
            return {0, 0};
        }
        case assets::SpriteSheetKind::CtmVertical: {
            int idx = 0;
            if (conn_up && conn_down) idx = 2;
            else if (conn_down) idx = 1;
            else if (conn_up) idx = 3;
            if (cols == 1 && rows == 4) return {0, idx};
            if (cols == 2 && rows == 2) return {idx % 2, idx / 2};
            return {0, 0};
        }
        case assets::SpriteSheetKind::FusionConnecting: {
            if (cols == 4 && rows == 1) {
                // horizontal layout: [isolated, left-end (conn_right), middle, right-end (conn_left)]
                int idx = 0;
                if (conn_left && conn_right) idx = 2;
                else if (conn_right) idx = 1;
                else if (conn_left) idx = 3;
                return {idx, 0};
            }
            if (cols == 1 && rows == 4) {
                // vertical layout: [isolated, top-end (conn_down), middle, bottom-end (conn_up)]
                int idx = 0;
                if (conn_up && conn_down) idx = 2;
                else if (conn_down) idx = 1;
                else if (conn_up) idx = 3;
                return {0, idx};
            }
            if (cols == 5 && rows == 1) {
                // pieced layout: [0=isolated, 1=all-4, 2=horiz, 3=vert, 4=inner]
                if (conn_left && conn_right && conn_up && conn_down) return {1, 0};
                if ((conn_left || conn_right) && !(conn_up || conn_down)) return {2, 0};
                if ((conn_up || conn_down) && !(conn_left || conn_right)) return {3, 0};
                return {0, 0};
            }
            if (cols == 4 && rows == 4) {
                // Fusion `simple` 4x4 layout: columns = (none, right, left+right, left), rows = (none, down, up+down, up)
                int col = 0;
                if (conn_left && conn_right) col = 2;
                else if (conn_right) col = 1;
                else if (conn_left) col = 3;
                int row = 0;
                if (conn_up && conn_down) row = 2;
                else if (conn_down) row = 1;
                else if (conn_up) row = 3;
                return {col, row};
            }
            if (cols == 8 && rows == 8) {
                // Fusion `full` 8x8 standard 47-tile layout (top-left 4x4 block holds the 16 cardinal masks!)
                int col = 0;
                if (conn_left && conn_right) col = 2;
                else if (conn_right) col = 1;
                else if (conn_left) col = 3;
                int row = 0;
                if (conn_up && conn_down) row = 2;
                else if (conn_down) row = 1;
                else if (conn_up) row = 3;
                return {col, row};
            }
            return {0, 0};
        }
        case assets::SpriteSheetKind::CtmSimple:
        case assets::SpriteSheetKind::None:
            return {0, 0};
    }
    return {0, 0};
}

bool is_pane_connectable_neighbor(const ModCodecContext& ctx, std::int32_t x, std::int32_t y, std::int32_t z) noexcept {
    const auto sid = ctx.get_block(x, y, z);
    if (sid == world::kAirStateId) {
        return false;
    }
    if (ctx.is_full_opaque_neighbor(sid)) {
        return true;
    }
    if (ctx.block_interner != nullptr) {
        const auto& nst = ctx.block_interner->get(sid);
        if (nst.id.find("pane") != std::string::npos ||
            nst.id.find("iron_bars") != std::string::npos ||
            nst.id.find("wall") != std::string::npos ||
            nst.id.find("glass") != std::string::npos) {
            return true;
        }
    }
    return false;
}

void emit_pane_box(
    const detail::Vec3& lo,
    const detail::Vec3& hi,
    const std::string& side_tex,
    const std::string& edge_tex,
    const std::array<float, 3>& base,
    std::array<bool, 6> skip_face,
    ModQuadEmitter& out) {
    for (int di = 0; di < 6; ++di) {
        if (skip_face[static_cast<std::size_t>(di)]) continue;
        const auto dir = static_cast<assets::Direction>(di);
        auto corners = detail::build_box_face_corners(lo, hi, dir);
        for (auto& p : corners) {
            p[0] += base[0];
            p[1] += base[1];
            p[2] += base[2];
        }
        const auto off = detail::dir_offset(dir);
        ModQuad q{};
        q.texture_id = (dir == assets::Direction::Up || dir == assets::Direction::Down) ? edge_tex : side_tex;
        q.corners = corners;
        q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
        q.uvs = detail::build_box_face_uvs(lo, hi, dir);
        q.color = {255, 255, 255, 255};
        q.emissive = 0;
        out.emit_quad(q);
    }
}

class ConnectedTexturesCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "connected_textures"; }
    int priority() const noexcept override { return 50; }

    bool handles_block(
        std::string_view /*block_id*/,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* appearance) const noexcept override {
        if (appearance == nullptr || appearance->parts.empty()) {
            return false;
        }
        for (const auto& part : appearance->parts) {
            if (!part.model) continue;
            if (part.model->custom_loader == "buildersdelight:connectedpaneloader") {
                return true;
            }
            if (part.model->custom_loader == "fusion:model") {
                return true;
            }
            // Fast check for non-vanilla simple cubes whose textures might have CTM/Fusion .png.mcmeta
            if (part.model->elements.size() == 1 && !part.model->id.starts_with("minecraft:")) {
                const auto& elem = part.model->elements[0];
                if (!elem.rotation.has_value() &&
                    elem.from[0] == 0.0f && elem.from[1] == 0.0f && elem.from[2] == 0.0f &&
                    elem.to[0] == 16.0f && elem.to[1] == 16.0f && elem.to[2] == 16.0f) {
                    return true;
                }
            }
        }
        return false;
    }

    std::optional<bool> occluder_override(std::string_view block_id) const noexcept override {
        if (block_id.starts_with("buildersdelight:") && block_id.find("pane") != std::string_view::npos) {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.appearance == nullptr || ctx.appearance->parts.empty() || ctx.state == nullptr || ctx.textures == nullptr) {
            return false;
        }

        // 1. BuildersDelight connected glass panes (`buildersdelight:connectedpaneloader`)
        for (const auto& part : ctx.appearance->parts) {
            if (part.model && part.model->custom_loader == "buildersdelight:connectedpaneloader") {
                std::string pane_tex = "mmep:solid_fallback";
                std::string edge_tex = pane_tex;
                if (auto it = part.model->textures.find("pane"); it != part.model->textures.end()) {
                    pane_tex = it->second;
                } else if (auto ait = part.model->textures.find("all"); ait != part.model->textures.end()) {
                    pane_tex = ait->second;
                }
                if (auto eit = part.model->textures.find("edge"); eit != part.model->textures.end()) {
                    edge_tex = eit->second;
                } else {
                    edge_tex = pane_tex;
                }

                auto prop_true = [&](const char* k) -> bool {
                    auto it = ctx.state->properties.find(k);
                    return it != ctx.state->properties.end() && it->second == "true";
                };
                const bool cn = prop_true("north") || is_pane_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y, ctx.pos.z - 1);
                const bool cs = prop_true("south") || is_pane_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y, ctx.pos.z + 1);
                const bool cw = prop_true("west")  || is_pane_connectable_neighbor(ctx, ctx.pos.x - 1, ctx.pos.y, ctx.pos.z);
                const bool ce = prop_true("east")  || is_pane_connectable_neighbor(ctx, ctx.pos.x + 1, ctx.pos.y, ctx.pos.z);

                constexpr float p0 = 7.0f / 16.0f;
                constexpr float p1 = 9.0f / 16.0f;
                // Center post
                emit_pane_box({p0, 0.0f, p0}, {p1, 1.0f, p1}, pane_tex, edge_tex, ctx.local_base,
                              {false, false, cn, cs, cw, ce}, out);
                if (cn) {
                    emit_pane_box({p0, 0.0f, 0.0f}, {p1, 1.0f, p0}, pane_tex, edge_tex, ctx.local_base,
                                  {false, false, false, true, false, false}, out);
                }
                if (cs) {
                    emit_pane_box({p0, 0.0f, p1}, {p1, 1.0f, 1.0f}, pane_tex, edge_tex, ctx.local_base,
                                  {false, false, true, false, false, false}, out);
                }
                if (cw) {
                    emit_pane_box({0.0f, 0.0f, p0}, {p0, 1.0f, p1}, pane_tex, edge_tex, ctx.local_base,
                                  {false, false, false, false, false, true}, out);
                }
                if (ce) {
                    emit_pane_box({p1, 0.0f, p0}, {1.0f, 1.0f, p1}, pane_tex, edge_tex, ctx.local_base,
                                  {false, false, false, false, true, false}, out);
                }
                return true;
            }
        }

        // 2. Fusion & CTM connected / pattern / random cubes
        if (ctx.appearance->parts.size() != 1) {
            return false;
        }
        const auto& part = ctx.appearance->parts[0];
        if (!part.model || part.model->elements.size() != 1) {
            return false;
        }
        const auto& elem = part.model->elements[0];
        if (elem.rotation.has_value() ||
            elem.from[0] != 0.0f || elem.from[1] != 0.0f || elem.from[2] != 0.0f ||
            elem.to[0] != 16.0f || elem.to[1] != 16.0f || elem.to[2] != 16.0f ||
            part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0) {
            return false;
        }

        // Verify at least one face actually uses a Fusion/CTM multi-tile spritesheet before taking ownership
        std::array<std::shared_ptr<const assets::DecodedTexture>, 6> face_decoded{};
        bool has_any_sheet = false;
        for (int di = 0; di < 6; ++di) {
            const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
            if (!fopt.has_value() || fopt->texture.empty()) continue;
            if (auto loaded = ctx.textures->load_texture(fopt->texture)) {
                face_decoded[static_cast<std::size_t>(di)] = loaded.value();
                if (loaded.value()->sprite_sheet.kind != assets::SpriteSheetKind::None &&
                    (loaded.value()->sprite_sheet.cols > 1 || loaded.value()->sprite_sheet.rows > 1)) {
                    has_any_sheet = true;
                }
            }
        }
        if (!has_any_sheet) {
            return false; // Standard non-CTM block: fall back to normal world_mesher path with zero overhead!
        }

        const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
        auto same_block_at = [&](std::int32_t nx, std::int32_t ny, std::int32_t nz) -> bool {
            const auto nsid = ctx.get_block(nx, ny, nz);
            if (nsid == world::kAirStateId) return false;
            if (nsid == self_sid) return true;
            if (ctx.block_interner != nullptr) {
                return ctx.block_interner->get(nsid).id == ctx.state->id;
            }
            return false;
        };

        const auto tint_kind = assets::classify_block_tint(ctx.state->id);
        const detail::Vec3 lo{0.0f, 0.0f, 0.0f};
        const detail::Vec3 hi{1.0f, 1.0f, 1.0f};

        for (int di = 0; di < 6; ++di) {
            const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
            if (!fopt.has_value()) continue;
            const auto& face = *fopt;
            const auto dir = static_cast<assets::Direction>(di);
            const auto off = detail::dir_offset(dir);

            if (ctx.face_culling) {
                if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
                    continue;
                }
                const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                if (nsid != world::kAirStateId) {
                    const bool n_opaque = ctx.is_full_opaque_neighbor(nsid);
                    const bool same_trans =
                        (nsid == self_sid) &&
                        face_decoded[static_cast<std::size_t>(di)] &&
                        face_decoded[static_cast<std::size_t>(di)]->alpha_class != assets::AlphaClass::Opaque;
                    if (n_opaque || same_trans) {
                        continue;
                    }
                }
            }

            std::string chosen_tex = face.texture;
            const auto& dec = face_decoded[static_cast<std::size_t>(di)];
            if (dec && dec->sprite_sheet.kind != assets::SpriteSheetKind::None &&
                (dec->sprite_sheet.cols > 1 || dec->sprite_sheet.rows > 1)) {
                const auto axes = face_tangent_axes(dir);
                const bool c_right = same_block_at(ctx.pos.x + axes.right.dx, ctx.pos.y + axes.right.dy, ctx.pos.z + axes.right.dz);
                const bool c_left  = same_block_at(ctx.pos.x - axes.right.dx, ctx.pos.y - axes.right.dy, ctx.pos.z - axes.right.dz);
                const bool c_down  = same_block_at(ctx.pos.x + axes.down.dx,  ctx.pos.y + axes.down.dy,  ctx.pos.z + axes.down.dz);
                const bool c_up    = same_block_at(ctx.pos.x - axes.down.dx,  ctx.pos.y - axes.down.dy,  ctx.pos.z - axes.down.dz);
                const auto [tx, ty] = select_connected_tile(
                    dec->sprite_sheet, ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, c_left, c_right, c_up, c_down);
                if (tx != 0 || ty != 0) {
                    if (auto tile_res = ctx.textures->load_texture_tile(face.texture, tx, ty)) {
                        chosen_tex = tile_res.value()->id;
                    }
                }
            }

            auto corners = detail::build_box_face_corners(lo, hi, dir);
            for (auto& p : corners) {
                p[0] += ctx.local_base[0];
                p[1] += ctx.local_base[1];
                p[2] += ctx.local_base[2];
            }

            ModQuad q{};
            q.texture_id = std::move(chosen_tex);
            q.corners = corners;
            q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
            q.uvs = detail::build_model_face_uvs(face.uv, face.rotation);
            q.color = detail::resolve_face_color(ctx, *ctx.state, face.texture, tint_kind, face.tintindex);
            q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));
            out.emit_quad(q);
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_connected_textures_codec() {
    return std::make_unique<ConnectedTexturesCodec>();
}

} // namespace mmep::mod_codecs
