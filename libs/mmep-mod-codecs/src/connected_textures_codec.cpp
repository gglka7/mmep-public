// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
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

int positive_mod(std::int64_t v, int m) noexcept {
    if (m <= 1) return 0;
    const std::int64_t r = v % static_cast<std::int64_t>(m);
    return static_cast<int>((r < 0) ? (r + m) : r);
}

struct Neighbor8 {
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
    bool up_left = false;
    bool up_right = false;
    bool down_left = false;
    bool down_right = false;
};

// Computes canonical 8-bit connected-texture bitmask (corners only matter when both adjacent cardinals connect).
std::uint8_t canonical_ctm_mask8(const Neighbor8& n) noexcept {
    std::uint8_t m = 0;
    if (n.up)    m |= 0x01U;
    if (n.right) m |= 0x02U;
    if (n.down)  m |= 0x04U;
    if (n.left)  m |= 0x08U;
    if (n.up && n.right && n.up_right)     m |= 0x10U;
    if (n.down && n.right && n.down_right) m |= 0x20U;
    if (n.down && n.left && n.down_left)   m |= 0x40U;
    if (n.up && n.left && n.up_left)       m |= 0x80U;
    return m;
}

// Maps 8-bit canonical mask (U=1, R=2, D=4, L=8, UR=16, DR=32, DL=64, UL=128) to standard Fusion 8x8 (47-tile) grid.
std::pair<int, int> fusion_full_8x8_tile(std::uint8_t mask) noexcept {
    switch (mask) {
        case 0x00: return {0, 0}; // isolated
        case 0x02: return {1, 0}; // R
        case 0x0A: return {2, 0}; // L+R
        case 0x08: return {3, 0}; // L
        case 0x04: return {0, 1}; // D
        case 0x05: return {0, 2}; // U+D
        case 0x01: return {0, 3}; // U
        // Corners (L-shapes)
        case 0x06: return {4, 0}; // R+D (no DR)
        case 0x26: return {1, 1}; // R+D+DR
        case 0x0C: return {5, 0}; // L+D (no DL)
        case 0x4C: return {3, 1}; // L+D+DL
        case 0x03: return {4, 1}; // U+R (no UR)
        case 0x13: return {1, 3}; // U+R+UR
        case 0x09: return {5, 1}; // U+L (no UL)
        case 0x89: return {3, 3}; // U+L+UL
        // T-junctions
        case 0x0E: return {6, 0}; // L+R+D (no corners)
        case 0x2E: return {6, 1}; // L+R+D+DR
        case 0x4E: return {7, 1}; // L+R+D+DL
        case 0x6E: return {2, 1}; // L+R+D+DR+DL
        case 0x0B: return {6, 2}; // L+R+U (no corners)
        case 0x1B: return {6, 3}; // L+R+U+UR
        case 0x8B: return {7, 3}; // L+R+U+UL
        case 0x9B: return {2, 3}; // L+R+U+UR+UL
        case 0x07: return {4, 2}; // U+D+R (no corners)
        case 0x17: return {4, 3}; // U+D+R+UR
        case 0x27: return {5, 3}; // U+D+R+DR
        case 0x37: return {1, 2}; // U+D+R+UR+DR
        case 0x0D: return {5, 2}; // U+D+L (no corners)
        case 0x8D: return {4, 4}; // U+D+L+UL
        case 0x4D: return {5, 4}; // U+D+L+DL
        case 0xCD: return {3, 2}; // U+D+L+UL+DL
        // All 4 cardinals (crosses & inner-corner variations)
        case 0xFF: return {2, 2}; // all 8 connected (open interior)
        case 0x0F: return {7, 0}; // cross, 0 corners
        case 0x1F: return {6, 4}; // UR only
        case 0x2F: return {7, 4}; // DR only
        case 0x4F: return {6, 5}; // DL only
        case 0x8F: return {7, 5}; // UL only
        case 0x3F: return {4, 5}; // UR+DR
        case 0x6F: return {5, 5}; // DR+DL
        case 0xCF: return {0, 4}; // DL+UL
        case 0x9F: return {1, 4}; // UL+UR
        case 0x5F: return {2, 4}; // UR+DL (diagonal)
        case 0xAF: return {3, 4}; // UL+DR (diagonal)
        case 0x7F: return {0, 5}; // missing UL
        case 0xBF: return {1, 5}; // missing DL
        case 0xDF: return {2, 5}; // missing DR
        case 0xEF: return {3, 5}; // missing UR
        default:   return {0, 0};
    }
}

std::pair<int, int> select_grid_tile(
    const assets::SpriteSheetMeta& sheet,
    std::int32_t wx,
    std::int32_t wy,
    std::int32_t wz,
    assets::Direction dir,
    const Neighbor8& n) noexcept {
    const int cols = std::max(1, sheet.cols);
    const int rows = std::max(1, sheet.rows);

    switch (sheet.kind) {
        case assets::SpriteSheetKind::CtmPattern: {
            std::int64_t u = 0;
            std::int64_t v = 0;
            const std::int64_t x64 = static_cast<std::int64_t>(wx);
            const std::int64_t y64 = static_cast<std::int64_t>(wy);
            const std::int64_t z64 = static_cast<std::int64_t>(wz);
            switch (dir) {
                case assets::Direction::North: u = -x64; v = -y64; break;
                case assets::Direction::South: u =  x64; v = -y64; break;
                case assets::Direction::West:  u =  z64; v = -y64; break;
                case assets::Direction::East:  u = -z64; v = -y64; break;
                case assets::Direction::Up:    u =  x64; v =  z64; break;
                case assets::Direction::Down:  u =  x64; v = -z64; break;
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
            int idx = 0;
            if (n.left && n.right) idx = 2;
            else if (n.right) idx = 1;
            else if (n.left) idx = 3;
            if (cols == 4 && rows == 1) return {idx, 0};
            if (cols == 2 && rows == 2) return {idx % 2, idx / 2};
            return {0, 0};
        }
        case assets::SpriteSheetKind::CtmVertical: {
            int idx = 0;
            if (n.up && n.down) idx = 2;
            else if (n.down) idx = 1;
            else if (n.up) idx = 3;
            if (cols == 1 && rows == 4) return {0, idx};
            if (cols == 2 && rows == 2) return {idx % 2, idx / 2};
            return {0, 0};
        }
        case assets::SpriteSheetKind::FusionConnecting: {
            if (cols == 4 && rows == 1) {
                int idx = 0;
                if (n.left && n.right) idx = 2;
                else if (n.right) idx = 1;
                else if (n.left) idx = 3;
                return {idx, 0};
            }
            if (cols == 1 && rows == 4) {
                int idx = 0;
                if (n.up && n.down) idx = 2;
                else if (n.down) idx = 1;
                else if (n.up) idx = 3;
                return {0, idx};
            }
            if (cols == 4 && rows == 4) {
                int col = 0;
                if (n.left && n.right) col = 2;
                else if (n.right) col = 1;
                else if (n.left) col = 3;
                int row = 0;
                if (n.up && n.down) row = 2;
                else if (n.down) row = 1;
                else if (n.up) row = 3;
                return {col, row};
            }
            if (cols == 8 && rows == 8) {
                return fusion_full_8x8_tile(canonical_ctm_mask8(n));
            }
            return {0, 0};
        }
        case assets::SpriteSheetKind::CtmSimple:
        case assets::SpriteSheetKind::CtmProxy:
        case assets::SpriteSheetKind::None:
            return {0, 0};
    }
    return {0, 0};
}

// Selects per-quadrant tile indices for 4-quadrant 8-neighbor compositing (Fusion `pieced` 5x1 & Chisel `ctm` 2x2).
// Mode `is_pieced_5x1`: 0=isolated, 1=open-interior, 2=horizontal, 3=vertical, 4=inner-corner.
// Mode `!is_pieced_5x1` (Chisel base + 2x2 *-ctm.png): (-1,-1)=isolated(base), (1,1)=open, (1,0)=horiz, (0,1)=vert, (0,0)=inner.
std::array<std::pair<int, int>, 4> select_quadrant_tiles(const Neighbor8& n, bool is_pieced_5x1) noexcept {
    auto pick = [&](bool h, bool v, bool d) -> std::pair<int, int> {
        if (is_pieced_5x1) {
            if (!h && !v) return {0, 0};
            if (h && !v)  return {2, 0};
            if (!h && v)  return {3, 0};
            return d ? std::pair<int, int>{1, 0} : std::pair<int, int>{4, 0};
        }
        if (!h && !v) return {-1, -1};
        if (h && !v)  return {1, 0};
        if (!h && v)  return {0, 1};
        return d ? std::pair<int, int>{1, 1} : std::pair<int, int>{0, 0};
    };
    return {{
        pick(n.left,  n.up,   n.up_left),    // TL
        pick(n.right, n.up,   n.up_right),   // TR
        pick(n.left,  n.down, n.down_left),  // BL
        pick(n.right, n.down, n.down_right), // BR
    }};
}

bool is_pane_connectable_neighbor(const ModCodecContext& ctx, std::int32_t x, std::int32_t y, std::int32_t z) {
    const auto sid = ctx.get_block(x, y, z);
    if (sid == world::kAirStateId) {
        return false;
    }
    if (ctx.is_full_opaque_neighbor(sid)) {
        return true;
    }
    if (ctx.block_interner != nullptr && sid < ctx.block_interner->size()) {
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
    std::optional<assets::AlphaClass> alpha_ov,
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
        q.alpha_override = alpha_ov;
        q.corners = corners;
        q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
        q.uvs = detail::build_box_face_uvs(lo, hi, dir);
        q.color = {255, 255, 255, 255};
        q.emissive = 0;
        out.emit_quad(q);
    }
}

bool is_near_unit_cube(const assets::ModelElement& elem) noexcept {
    return !elem.rotation.has_value() &&
           elem.from[0] >= -0.05f && elem.from[0] <= 0.05f &&
           elem.from[1] >= -0.05f && elem.from[1] <= 0.05f &&
           elem.from[2] >= -0.05f && elem.from[2] <= 0.05f &&
           elem.to[0] >= 15.95f && elem.to[0] <= 16.05f &&
           elem.to[1] >= 15.95f && elem.to[1] <= 16.05f &&
           elem.to[2] >= 15.95f && elem.to[2] <= 16.05f;
}

class ConnectedTexturesCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "connected_textures"; }
    int priority() const noexcept override { return 50; }

    bool handles_block(
        std::string_view /*block_id*/,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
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
            if ((part.model->elements.size() == 1 || part.model->elements.size() == 2) &&
                !part.model->id.starts_with("minecraft:")) {
                bool all_near_unit = true;
                for (const auto& elem : part.model->elements) {
                    if (!is_near_unit_cube(elem)) {
                        all_near_unit = false;
                        break;
                    }
                }
                if (all_near_unit) {
                    return true;
                }
            }
        }
        return false;
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("buildersdelight:") && block_id.find("pane") != std::string_view::npos) {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.appearance == nullptr || ctx.appearance->parts.empty() || ctx.state == nullptr || ctx.textures == nullptr) {
            return false;
        }

        std::optional<assets::AlphaClass> block_alpha_ov;
        if (ctx.adapters != nullptr) {
            block_alpha_ov = ctx.adapters->find_alpha_override(ctx.state->id);
        }
        if (!block_alpha_ov.has_value() && ctx.solid_leaves && assets::is_leaves_block_id(ctx.state->id)) {
            block_alpha_ov = assets::AlphaClass::Opaque;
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
                if (ctx.adapters != nullptr) {
                    if (auto at = ctx.adapters->find_texture_alias(pane_tex)) pane_tex = std::string(*at);
                    if (auto at = ctx.adapters->find_texture_alias(edge_tex)) edge_tex = std::string(*at);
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
                emit_pane_box({p0, 0.0f, p0}, {p1, 1.0f, p1}, pane_tex, edge_tex, block_alpha_ov, ctx.local_base,
                              {false, false, cn, cs, cw, ce}, out);
                if (cn) {
                    emit_pane_box({p0, 0.0f, 0.0f}, {p1, 1.0f, p0}, pane_tex, edge_tex, block_alpha_ov, ctx.local_base,
                                  {false, false, false, true, false, false}, out);
                }
                if (cs) {
                    emit_pane_box({p0, 0.0f, p1}, {p1, 1.0f, 1.0f}, pane_tex, edge_tex, block_alpha_ov, ctx.local_base,
                                  {false, false, true, false, false, false}, out);
                }
                if (cw) {
                    emit_pane_box({0.0f, 0.0f, p0}, {p0, 1.0f, p1}, pane_tex, edge_tex, block_alpha_ov, ctx.local_base,
                                  {false, false, false, false, false, true}, out);
                }
                if (ce) {
                    emit_pane_box({p1, 0.0f, p0}, {1.0f, 1.0f, p1}, pane_tex, edge_tex, block_alpha_ov, ctx.local_base,
                                  {false, false, false, false, true, false}, out);
                }
                return true;
            }
        }

        // 2. Fusion & CTM connected / pattern / random / pillar / proxy cubes (1-layer or 2-layer Chisel cubes)
        if (ctx.appearance->parts.size() != 1) {
            return false;
        }
        const auto& part = ctx.appearance->parts[0];
        if (!part.model || (part.model->elements.size() != 1 && part.model->elements.size() != 2) ||
            part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0) {
            return false;
        }
        for (const auto& el : part.model->elements) {
            if (!is_near_unit_cube(el)) {
                return false;
            }
        }

        // Resolve CTM proxy chains (e.g. Chisel `array` -> `array-2x2` pattern) and detect any active sheet
        struct ResolvedFaceTex {
            std::string active_tex_id;
            std::shared_ptr<const assets::DecodedTexture> decoded;
            bool is_ctm_companion = false;        // 4-quadrant 2x2 *-ctm.png companion
            bool is_linear_companion = false;     // Chisel pillar (-ctmv) / horizontal (-ctmh) 2x2 companion
            std::string companion_sheet_id;
            int companion_cols = 2;
            int companion_rows = 2;
        };
        std::array<std::array<ResolvedFaceTex, 6>, 2> elem_face_info{};
        bool has_any_sheet = false;

        for (std::size_t ei = 0; ei < part.model->elements.size(); ++ei) {
            const auto& elem = part.model->elements[ei];
            for (int di = 0; di < 6; ++di) {
                const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                if (!fopt.has_value() || fopt->texture.empty()) continue;
                std::string cur_id = fopt->texture;
                if (ctx.adapters != nullptr) {
                    if (auto at = ctx.adapters->find_texture_alias(cur_id)) {
                        cur_id = std::string(*at);
                    }
                }
                std::shared_ptr<const assets::DecodedTexture> cur_dec;
                // Follow up to 4 CTM proxy hops cleanly
                for (int hop = 0; hop < 4; ++hop) {
                    auto loaded = ctx.textures->load_texture(cur_id);
                    if (!loaded) break;
                    cur_dec = loaded.value();
                    if (cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmProxy &&
                        !cur_dec->sprite_sheet.ctm_proxy_texture.empty() &&
                        cur_dec->sprite_sheet.ctm_proxy_texture != cur_id) {
                        cur_id = cur_dec->sprite_sheet.ctm_proxy_texture;
                        continue;
                    }
                    break;
                }
                if (!cur_dec) continue;
                auto& info = elem_face_info[ei][static_cast<std::size_t>(di)];
                info.active_tex_id = cur_id;
                info.decoded = cur_dec;
                if (cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmSimple &&
                    !cur_dec->sprite_sheet.ctm_proxy_texture.empty()) {
                    info.is_ctm_companion = true;
                    info.companion_sheet_id = cur_dec->sprite_sheet.ctm_proxy_texture;
                    has_any_sheet = true;
                } else if ((cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmVertical ||
                            cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmHorizontal) &&
                           cur_dec->sprite_sheet.cols == 1 && cur_dec->sprite_sheet.rows == 1 &&
                           !cur_dec->sprite_sheet.ctm_proxy_texture.empty()) {
                    // Chisel `pillar` / `ctmv` / `ctmh` companion sheet (e.g. 16x16 base + 32x32 *-ctmv.png)
                    if (auto comp = ctx.textures->load_texture(cur_dec->sprite_sheet.ctm_proxy_texture)) {
                        const int cw = comp.value()->full_width;
                        const int ch = comp.value()->full_height;
                        if (cw == ch && cw >= 32 && (cw % 2) == 0) {
                            info.is_linear_companion = true;
                            info.companion_sheet_id = cur_dec->sprite_sheet.ctm_proxy_texture;
                            info.companion_cols = 2;
                            info.companion_rows = 2;
                            has_any_sheet = true;
                        } else if (cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmVertical &&
                                   ch >= cw * 4 && (ch % 4) == 0) {
                            info.is_linear_companion = true;
                            info.companion_sheet_id = cur_dec->sprite_sheet.ctm_proxy_texture;
                            info.companion_cols = 1;
                            info.companion_rows = 4;
                            has_any_sheet = true;
                        } else if (cur_dec->sprite_sheet.kind == assets::SpriteSheetKind::CtmHorizontal &&
                                   cw >= ch * 4 && (cw % 4) == 0) {
                            info.is_linear_companion = true;
                            info.companion_sheet_id = cur_dec->sprite_sheet.ctm_proxy_texture;
                            info.companion_cols = 4;
                            info.companion_rows = 1;
                            has_any_sheet = true;
                        }
                    }
                } else if (cur_dec->sprite_sheet.kind != assets::SpriteSheetKind::None &&
                           (cur_dec->sprite_sheet.cols > 1 || cur_dec->sprite_sheet.rows > 1)) {
                    has_any_sheet = true;
                }
            }
        }
        if (!has_any_sheet) {
            return false;
        }

        const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
        auto same_block_at = [&](std::int32_t nx, std::int32_t ny, std::int32_t nz) -> bool {
            const auto nsid = ctx.get_block(nx, ny, nz);
            if (nsid == world::kAirStateId) return false;
            if (nsid == self_sid) return true;
            if (ctx.block_interner != nullptr && nsid < ctx.block_interner->size()) {
                return ctx.block_interner->get(nsid).id == ctx.state->id;
            }
            return false;
        };

        const auto tint_kind = assets::classify_block_tint(ctx.state->id);

        for (std::size_t ei = 0; ei < part.model->elements.size(); ++ei) {
            const auto& elem = part.model->elements[ei];
            const detail::Vec3 lo{elem.from[0] / 16.0f, elem.from[1] / 16.0f, elem.from[2] / 16.0f};
            const detail::Vec3 hi{elem.to[0] / 16.0f, elem.to[1] / 16.0f, elem.to[2] / 16.0f};

            for (int di = 0; di < 6; ++di) {
                const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                if (!fopt.has_value()) continue;
                const auto& face = *fopt;
                const auto dir = static_cast<assets::Direction>(di);
                const auto off = detail::dir_offset(dir);
                const auto& finfo = elem_face_info[ei][static_cast<std::size_t>(di)];

                if (ctx.face_culling) {
                    if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
                        continue;
                    }
                    const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                    if (nsid != world::kAirStateId) {
                        const bool n_opaque = ctx.is_full_opaque_neighbor(nsid);
                        const bool same_trans =
                            (nsid == self_sid) && finfo.decoded &&
                            finfo.decoded->alpha_class != assets::AlphaClass::Opaque;
                        if (n_opaque || same_trans) {
                            continue;
                        }
                    }
                }

                std::string chosen_tex = !finfo.active_tex_id.empty() ? finfo.active_tex_id : face.texture;
                if (finfo.decoded) {
                    const auto& sheet = finfo.decoded->sprite_sheet;
                    const bool needs_neighbors =
                        finfo.is_ctm_companion ||
                        finfo.is_linear_companion ||
                        sheet.kind == assets::SpriteSheetKind::FusionConnecting ||
                        sheet.kind == assets::SpriteSheetKind::CtmHorizontal ||
                        sheet.kind == assets::SpriteSheetKind::CtmVertical;

                    Neighbor8 nb{};
                    if (needs_neighbors) {
                        const auto axes = face_tangent_axes(dir);
                        const auto rx = axes.right.dx, ry = axes.right.dy, rz = axes.right.dz;
                        const auto dx = axes.down.dx,  dy = axes.down.dy,  dz = axes.down.dz;
                        nb.right = same_block_at(ctx.pos.x + rx, ctx.pos.y + ry, ctx.pos.z + rz);
                        nb.left  = same_block_at(ctx.pos.x - rx, ctx.pos.y - ry, ctx.pos.z - rz);
                        nb.down  = same_block_at(ctx.pos.x + dx, ctx.pos.y + dy, ctx.pos.z + dz);
                        nb.up    = same_block_at(ctx.pos.x - dx, ctx.pos.y - dy, ctx.pos.z - dz);
                        if (nb.up && nb.left)    nb.up_left    = same_block_at(ctx.pos.x - rx - dx, ctx.pos.y - ry - dy, ctx.pos.z - rz - dz);
                        if (nb.up && nb.right)   nb.up_right   = same_block_at(ctx.pos.x + rx - dx, ctx.pos.y + ry - dy, ctx.pos.z + rz - dz);
                        if (nb.down && nb.left)  nb.down_left  = same_block_at(ctx.pos.x - rx + dx, ctx.pos.y - ry + dy, ctx.pos.z - rz + dz);
                        if (nb.down && nb.right) nb.down_right = same_block_at(ctx.pos.x + rx + dx, ctx.pos.y + ry + dy, ctx.pos.z + rz + dz);
                    }

                    const bool is_fusion_pieced =
                        (sheet.kind == assets::SpriteSheetKind::FusionConnecting && sheet.cols == 5 && sheet.rows == 1);
                    if (is_fusion_pieced || finfo.is_ctm_companion) {
                        const std::uint8_t mask8 = canonical_ctm_mask8(nb);
                        if (mask8 != 0) {
                            char tagbuf[16];
                            std::snprintf(tagbuf, sizeof(tagbuf), "m%02x", static_cast<unsigned>(mask8));
                            const auto qtiles = select_quadrant_tiles(nb, is_fusion_pieced);
                            const std::string& sheet_id = is_fusion_pieced ? finfo.active_tex_id : finfo.companion_sheet_id;
                            const int scols = is_fusion_pieced ? 5 : 2;
                            const int srows = is_fusion_pieced ? 1 : 2;
                            if (auto qres = ctx.textures->load_quadrant_tile(
                                    finfo.active_tex_id, sheet_id, scols, srows, qtiles, tagbuf)) {
                                chosen_tex = qres.value()->id;
                            }
                        }
                    } else if (finfo.is_linear_companion) {
                        assets::SpriteSheetMeta comp_meta{};
                        comp_meta.kind = sheet.kind;
                        comp_meta.cols = finfo.companion_cols;
                        comp_meta.rows = finfo.companion_rows;
                        const auto [tx, ty] = select_grid_tile(comp_meta, ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, nb);
                        // Only switch from 16x16 base when actually connected to at least one neighbor
                        const bool connected = (sheet.kind == assets::SpriteSheetKind::CtmVertical)
                            ? (nb.up || nb.down)
                            : (nb.left || nb.right);
                        if (connected) {
                            const std::array<std::pair<int, int>, 4> same_q{{{tx, ty}, {tx, ty}, {tx, ty}, {tx, ty}}};
                            char tagbuf[24];
                            std::snprintf(tagbuf, sizeof(tagbuf), "lin_%d_%d", tx, ty);
                            if (auto qres = ctx.textures->load_quadrant_tile(
                                    finfo.active_tex_id, finfo.companion_sheet_id,
                                    finfo.companion_cols, finfo.companion_rows, same_q, tagbuf)) {
                                chosen_tex = qres.value()->id;
                            }
                        }
                    } else if (sheet.kind != assets::SpriteSheetKind::None && (sheet.cols > 1 || sheet.rows > 1)) {
                        const auto [tx, ty] = select_grid_tile(sheet, ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, nb);
                        if (tx != 0 || ty != 0) {
                            if (auto tile_res = ctx.textures->load_texture_tile(finfo.active_tex_id, tx, ty)) {
                                chosen_tex = tile_res.value()->id;
                            }
                        }
                    }
                }

                auto corners = detail::build_box_face_corners(lo, hi, dir);
                const detail::Vec3 normal{
                    static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                const int overlay_layer = detail::coplanar_overlay_layer_index(part.model->elements, ei, di);
                const float push = static_cast<float>(overlay_layer) * 0.001f;
                for (auto& p : corners) {
                    p[0] += ctx.local_base[0] + normal[0] * push;
                    p[1] += ctx.local_base[1] + normal[1] * push;
                    p[2] += ctx.local_base[2] + normal[2] * push;
                }

                ModQuad q{};
                q.texture_id = std::move(chosen_tex);
                q.alpha_override = block_alpha_ov;
                q.corners = corners;
                q.normal = normal;
                q.uvs = detail::build_model_face_uvs(face.uv, face.rotation);
                q.color = detail::resolve_face_color(ctx, *ctx.state, finfo.active_tex_id, tint_kind, face.tintindex);
                q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));
                out.emit_quad(q);
            }
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_connected_textures_codec() {
    return std::make_unique<ConnectedTexturesCodec>();
}

} // namespace mmep::mod_codecs
