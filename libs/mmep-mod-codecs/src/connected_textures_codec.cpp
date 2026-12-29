// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"
#include "ctm_helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace mmep::mod_codecs {
namespace {

struct CreateConnectedVfsIndex {
    std::uint64_t vfs_instance_id = 0;
    std::uint64_t vfs_revision = 0;
    // Normalized texture IDs (e.g. "create:block/andesite_casing_connected") present in VFS.
    std::unordered_set<std::string> connected_textures;
};

std::shared_ptr<const CreateConnectedVfsIndex> get_create_connected_index(const assets::AssetVfs& vfs) {
    static std::shared_mutex s_mutex;
    static std::vector<std::shared_ptr<const CreateConnectedVfsIndex>> s_cache;

    const std::uint64_t vid = vfs.instance_id();
    const std::uint64_t vrev = vfs.revision();
    {
        std::shared_lock rlock(s_mutex);
        for (const auto& e : s_cache) {
            if (e && e->vfs_instance_id == vid && e->vfs_revision == vrev) {
                return e;
            }
        }
    }

    auto built = std::make_shared<CreateConnectedVfsIndex>();
    built->vfs_instance_id = vid;
    built->vfs_revision = vrev;

    const auto paths = vfs.list_paths("assets/", "_connected.png");
    constexpr std::string_view kPrefix = "assets/";
    constexpr std::string_view kTexMid = "/textures/";
    constexpr std::string_view kExt = ".png";
    for (const auto& p : paths) {
        const std::string_view sv(p);
        if (!sv.starts_with(kPrefix) || !sv.ends_with(kExt)) continue;
        const std::size_t tpos = sv.find(kTexMid, kPrefix.size());
        if (tpos == std::string_view::npos || tpos == kPrefix.size()) continue;
        const std::string_view ns = sv.substr(kPrefix.size(), tpos - kPrefix.size());
        if (ns.find('/') != std::string_view::npos) continue;
        const std::size_t rstart = tpos + kTexMid.size();
        if (rstart >= sv.size() - kExt.size()) continue;
        const std::string_view rel = sv.substr(rstart, sv.size() - kExt.size() - rstart);
        std::string tex_id(ns);
        tex_id.push_back(':');
        tex_id.append(rel);
        built->connected_textures.insert(std::move(tex_id));
    }

    std::unique_lock wlock(s_mutex);
    for (auto& e : s_cache) {
        if (e && e->vfs_instance_id == vid) {
            e = built;
            return built;
        }
    }
    if (s_cache.size() >= 8) {
        s_cache.erase(s_cache.begin());
    }
    s_cache.push_back(built);
    return built;
}

std::pair<int, int> select_grid_tile(
    const assets::SpriteSheetMeta& sheet,
    std::int32_t wx,
    std::int32_t wy,
    std::int32_t wz,
    assets::Direction dir,
    const detail::Neighbor8& n) noexcept {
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
            return {detail::positive_mod(u, cols), detail::positive_mod(v, rows)};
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
                return detail::fusion_full_8x8_tile(detail::canonical_ctm_mask8(n));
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

std::string_view get_prop(const world::BlockState& st, std::string_view key, std::string_view fallback) {
    auto it = st.properties.find(std::string(key));
    return (it != st.properties.end()) ? std::string_view(it->second) : fallback;
}

bool emit_create_item_vault(
    const ModCodecContext& ctx,
    std::optional<assets::AlphaClass> block_alpha_ov,
    ModQuadEmitter& out) {
    const std::string_view axis = get_prop(*ctx.state, "axis", "z");
    const bool axis_x = (axis == "x");

    auto same_vault = [&](std::int32_t x, std::int32_t y, std::int32_t z) -> bool {
        const auto sid = ctx.get_block(x, y, z);
        if (sid == world::kAirStateId || ctx.block_interner == nullptr || sid >= ctx.block_interner->size()) {
            return false;
        }
        const auto& nst = ctx.block_interner->get(sid);
        if (nst.id != "create:item_vault") return false;
        return get_prop(nst, "axis", "z") == axis;
    };

    // Determine contiguous cross-section width (1=small, 2=medium, 3=large) perpendicular to vault axis
    const int perp_dx = axis_x ? 0 : 1;
    const int perp_dz = axis_x ? 1 : 0;
    auto count_span = [&](int step_x, int step_y, int step_z) -> int {
        int neg = 0;
        while (neg < 2 && same_vault(ctx.pos.x - (neg + 1) * step_x, ctx.pos.y - (neg + 1) * step_y, ctx.pos.z - (neg + 1) * step_z)) {
            ++neg;
        }
        int pos = 0;
        while (pos < 2 && same_vault(ctx.pos.x + (pos + 1) * step_x, ctx.pos.y + (pos + 1) * step_y, ctx.pos.z + (pos + 1) * step_z)) {
            ++pos;
        }
        return std::min(3, 1 + neg + pos);
    };
    const int span_h = count_span(perp_dx, 0, perp_dz);
    const int span_v = count_span(0, 1, 0);
    const int diameter = std::max(span_h, span_v);
    const std::string_view size_suffix = (diameter >= 3) ? "large" : ((diameter == 2) ? "medium" : "small");

    auto pick_vault_tex = [&](std::string_view part_name,
                              const detail::Neighbor8& nb,
                              bool use_rect) -> std::string {
        const std::string sheet = "create:block/vault/vault_" + std::string(part_name) + "_" + std::string(size_suffix);
        if (!use_rect || size_suffix == "small") {
            if (ctx.textures->load_texture(sheet).ok()) {
                return sheet;
            }
            return "create:block/vault/vault_" + std::string(part_name) + "_small";
        }
        const auto [tx, ty] = detail::create_rect_4x4_tile(nb);
        if (auto res = ctx.textures->load_grid_tile(sheet, 4, 4, tx, ty)) {
            return res.value()->id;
        }
        return "create:block/vault/vault_" + std::string(part_name) + "_small";
    };

    // Require at least one vault texture in VFS before claiming the block
    if (!ctx.textures->load_texture("create:block/vault/vault_front_small").ok()) {
        return false;
    }

    constexpr detail::Vec3 kLo{0.0f, 0.0f, 0.0f};
    constexpr detail::Vec3 kHi{1.0f, 1.0f, 1.0f};
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        const auto off = detail::dir_offset(dir);
        if (ctx.face_culling) {
            if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) continue;
            const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
            if (nsid != world::kAirStateId && ctx.is_full_opaque_neighbor(nsid)) continue;
        }

        const bool is_front = axis_x
            ? (dir == assets::Direction::East || dir == assets::Direction::West)
            : (dir == assets::Direction::North || dir == assets::Direction::South);
        const bool is_top = (dir == assets::Direction::Up);
        const bool is_bottom = (dir == assets::Direction::Down);

        detail::Neighbor8 nb = detail::sample_neighbor8(ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, same_vault);
        int uv_rot = 0;
        if ((is_top || is_bottom) && axis_x) {
            // Rotate top/bottom UV & neighbor orientation 90 deg when barrel runs along X
            detail::Neighbor8 rnb{};
            rnb.left = nb.up;
            rnb.right = nb.down;
            rnb.up = nb.right;
            rnb.down = nb.left;
            nb = rnb;
            uv_rot = 90;
        }

        std::string tex_id;
        if (is_front) {
            tex_id = pick_vault_tex("front", nb, diameter >= 2);
        } else if (is_top) {
            tex_id = pick_vault_tex("top", nb, diameter >= 2 || nb.up || nb.down || nb.left || nb.right);
        } else if (is_bottom) {
            tex_id = pick_vault_tex("bottom", nb, diameter >= 2 || nb.up || nb.down || nb.left || nb.right);
        } else {
            tex_id = pick_vault_tex("side", nb, diameter >= 2 || nb.up || nb.down || nb.left || nb.right);
        }

        auto corners = detail::build_box_face_corners(kLo, kHi, dir);
        for (auto& p : corners) {
            p[0] += ctx.local_base[0];
            p[1] += ctx.local_base[1];
            p[2] += ctx.local_base[2];
        }
        ModQuad q{};
        q.texture_id = std::move(tex_id);
        q.alpha_override = block_alpha_ov;
        q.corners = corners;
        q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
        q.uvs = detail::build_model_face_uvs({0.0f, 0.0f, 16.0f, 16.0f}, uv_rot);
        q.color = {255, 255, 255, 255};
        q.emissive = 0;
        out.emit_quad(q);
    }
    return true;
}

bool emit_create_fluid_tank(
    const ModCodecContext& ctx,
    std::optional<assets::AlphaClass> block_alpha_ov,
    ModQuadEmitter& out) {
    const bool is_creative = (ctx.state->id == "create:creative_fluid_tank");
    const std::string base_side = is_creative ? "create:block/creative_fluid_tank" : "create:block/fluid_tank";
    const std::string side_conn = base_side + "_connected";
    const std::string top_base = "create:block/fluid_tank_top";
    const std::string top_conn = "create:block/fluid_tank_top_connected";
    const std::string win_tex = is_creative ? "create:block/creative_fluid_tank_window" : "create:block/fluid_tank_window";
    const std::string win_single = is_creative ? "create:block/creative_fluid_tank_window_single" : "create:block/fluid_tank_window_single";

    if (!ctx.textures->load_texture(side_conn).ok()) {
        return false;
    }

    const bool is_window = (get_prop(*ctx.state, "shape", "plain") == "window");
    const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
    auto same_tank = [&](std::int32_t x, std::int32_t y, std::int32_t z) -> bool {
        const auto sid = ctx.get_block(x, y, z);
        if (sid == world::kAirStateId) return false;
        if (sid == self_sid) return true;
        if (ctx.block_interner != nullptr && sid < ctx.block_interner->size()) {
            return ctx.block_interner->get(sid).id == ctx.state->id;
        }
        return false;
    };

    constexpr detail::Vec3 kLo{0.0f, 0.0f, 0.0f};
    constexpr detail::Vec3 kHi{1.0f, 1.0f, 1.0f};
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        const auto off = detail::dir_offset(dir);
        if (ctx.face_culling) {
            if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) continue;
            const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
            if (nsid != world::kAirStateId && (ctx.is_full_opaque_neighbor(nsid) || same_tank(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz))) {
                continue;
            }
        }

        const auto nb = detail::sample_neighbor8(ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, same_tank);
        std::string tex_id = base_side;
        if (dir == assets::Direction::Up || dir == assets::Direction::Down) {
            if ((nb.left || nb.right || nb.up || nb.down) && ctx.textures->load_texture(top_conn).ok()) {
                const auto [tx, ty] = detail::create_rect_4x4_tile(nb);
                // Guard against empty transparent slots on 1-wide rows in fluid_tank_top_connected
                const bool has_2d_corner = (nb.left || nb.right) && (nb.up || nb.down);
                if (has_2d_corner) {
                    if (auto r = ctx.textures->load_grid_tile(top_conn, 4, 4, tx, ty)) {
                        tex_id = r.value()->id;
                    } else {
                        tex_id = top_base;
                    }
                } else {
                    tex_id = top_base;
                }
            } else {
                tex_id = top_base;
            }
        } else {
            if (is_window && !nb.left && !nb.right) {
                tex_id = (!nb.up && !nb.down && ctx.textures->load_texture(win_single).ok())
                    ? win_single
                    : (ctx.textures->load_texture(win_tex).ok() ? win_tex : base_side);
            } else if (nb.left || nb.right || nb.up || nb.down) {
                const auto [tx, ty] = detail::create_rect_4x4_tile(nb);
                if (auto r = ctx.textures->load_grid_tile(side_conn, 4, 4, tx, ty)) {
                    tex_id = r.value()->id;
                }
            }
        }

        auto corners = detail::build_box_face_corners(kLo, kHi, dir);
        for (auto& p : corners) {
            p[0] += ctx.local_base[0];
            p[1] += ctx.local_base[1];
            p[2] += ctx.local_base[2];
        }
        ModQuad q{};
        q.texture_id = std::move(tex_id);
        q.alpha_override = block_alpha_ov;
        q.corners = corners;
        q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
        q.uvs = detail::build_box_face_uvs(kLo, kHi, dir);
        q.color = {255, 255, 255, 255};
        q.emissive = 0;
        out.emit_quad(q);
    }
    return true;
}

class ConnectedTexturesCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "connected_textures"; }
    int priority() const noexcept override { return 50; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (appearance == nullptr) {
            return false;
        }
        if (block_id == "create:item_vault" ||
            block_id == "create:fluid_tank" ||
            block_id == "create:creative_fluid_tank") {
            return true;
        }
        if (appearance->parts.empty()) {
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
        if (block_id == "create:fluid_tank" || block_id == "create:creative_fluid_tank") {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.state == nullptr || ctx.textures == nullptr) {
            return false;
        }

        std::optional<assets::AlphaClass> block_alpha_ov;
        if (ctx.adapters != nullptr) {
            block_alpha_ov = ctx.adapters->find_alpha_override(ctx.state->id);
        }
        if (!block_alpha_ov.has_value() && ctx.solid_leaves && assets::is_leaves_block_id(ctx.state->id)) {
            block_alpha_ov = assets::AlphaClass::Opaque;
        }

        // 0. Create multiblock Item Vault & Fluid Tank connected textures
        if (ctx.state->id == "create:item_vault") {
            if (emit_create_item_vault(ctx, block_alpha_ov, out)) {
                return true;
            }
        } else if (ctx.state->id == "create:fluid_tank" || ctx.state->id == "create:creative_fluid_tank") {
            if (emit_create_fluid_tank(ctx, block_alpha_ov, out)) {
                return true;
            }
        }

        if (ctx.appearance == nullptr || ctx.appearance->parts.empty()) {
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

        // 2. Fusion, CTM & Create `*_connected.png` connected/pattern/random/pillar/proxy cubes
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

        const auto create_idx = get_create_connected_index(ctx.textures->vfs());

        enum class CreateSheetMode : std::uint8_t { None = 0, Omni8x8, Rect4x4, Horiz2x2, Vert2x2 };
        struct ResolvedFaceTex {
            std::string active_tex_id;
            std::shared_ptr<const assets::DecodedTexture> decoded;
            bool is_ctm_companion = false;
            bool is_linear_companion = false;
            std::string companion_sheet_id;
            int companion_cols = 2;
            int companion_rows = 2;
            CreateSheetMode create_mode = CreateSheetMode::None;
            std::string create_sheet_id;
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
                } else if (create_idx && !create_idx->connected_textures.empty()) {
                    // Create CTSpriteShifter companion (`<tex>_connected.png`) without .mcmeta
                    const std::string conn_id = cur_id + "_connected";
                    if (create_idx->connected_textures.contains(conn_id)) {
                        if (auto cdec = ctx.textures->load_texture(conn_id)) {
                            const int cw = cdec.value()->full_width;
                            const int ch = cdec.value()->full_height;
                            if (cw == ch && cw >= 128 && (cw % 8) == 0) {
                                info.create_mode = CreateSheetMode::Omni8x8;
                                info.create_sheet_id = conn_id;
                                has_any_sheet = true;
                            } else if (cw == ch && cw >= 64 && (cw % 4) == 0) {
                                info.create_mode = CreateSheetMode::Rect4x4;
                                info.create_sheet_id = conn_id;
                                has_any_sheet = true;
                            } else if (cw == ch && cw >= 32 && (cw % 2) == 0) {
                                const bool is_vert =
                                    (cur_id.find("window") != std::string::npos ||
                                     cur_id.find("vertical") != std::string::npos ||
                                     cur_id.find("pillar") != std::string::npos ||
                                     ctx.state->id.find("window") != std::string::npos) &&
                                    cur_id.find("horizontal") == std::string::npos;
                                info.create_mode = is_vert ? CreateSheetMode::Vert2x2 : CreateSheetMode::Horiz2x2;
                                info.create_sheet_id = conn_id;
                                has_any_sheet = true;
                            }
                        }
                    }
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
                        finfo.create_mode != CreateSheetMode::None ||
                        sheet.kind == assets::SpriteSheetKind::FusionConnecting ||
                        sheet.kind == assets::SpriteSheetKind::CtmHorizontal ||
                        sheet.kind == assets::SpriteSheetKind::CtmVertical;

                    detail::Neighbor8 nb{};
                    if (needs_neighbors) {
                        nb = detail::sample_neighbor8(ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, same_block_at);
                    }

                    if (finfo.create_mode != CreateSheetMode::None) {
                        int cols = 8, rows = 8;
                        std::pair<int, int> tile{0, 0};
                        switch (finfo.create_mode) {
                            case CreateSheetMode::Omni8x8:
                                cols = 8; rows = 8;
                                tile = detail::create_omni_8x8_tile(detail::canonical_ctm_mask8(nb));
                                break;
                            case CreateSheetMode::Rect4x4:
                                cols = 4; rows = 4;
                                tile = detail::create_rect_4x4_tile(nb);
                                break;
                            case CreateSheetMode::Horiz2x2:
                                cols = 2; rows = 2;
                                tile = detail::create_horiz_2x2_tile(nb);
                                break;
                            case CreateSheetMode::Vert2x2:
                                cols = 2; rows = 2;
                                tile = detail::create_vert_2x2_tile(nb);
                                break;
                            case CreateSheetMode::None:
                                break;
                        }
                        if (auto tile_res = ctx.textures->load_grid_tile(
                                finfo.create_sheet_id, cols, rows, tile.first, tile.second)) {
                            chosen_tex = tile_res.value()->id;
                        }
                    } else {
                        const bool is_fusion_pieced =
                            (sheet.kind == assets::SpriteSheetKind::FusionConnecting && sheet.cols == 5 && sheet.rows == 1);
                        if (is_fusion_pieced || finfo.is_ctm_companion) {
                            const std::uint8_t mask8 = detail::canonical_ctm_mask8(nb);
                            if (mask8 != 0) {
                                char tagbuf[16];
                                std::snprintf(tagbuf, sizeof(tagbuf), "m%02x", static_cast<unsigned>(mask8));
                                const auto qtiles = detail::select_quadrant_tiles(nb, is_fusion_pieced);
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
