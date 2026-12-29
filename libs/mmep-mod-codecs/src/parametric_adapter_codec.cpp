// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::mod_codecs {
namespace {

constexpr float kPi = 3.14159265358979323846f;

float facing_or_rotation_yaw_deg(const world::BlockState& st) noexcept {
    if (auto it = st.properties.find("facing"); it != st.properties.end()) {
        const std::string_view f = it->second;
        if (f == "east")  return 90.0f;
        if (f == "south") return 180.0f;
        if (f == "west")  return 270.0f;
        return 0.0f; // north (canonical)
    }
    if (auto rit = st.properties.find("rotation"); rit != st.properties.end()) {
        int r = 0;
        const std::string_view sv = rit->second;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), r);
        if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
            // Minecraft standing sign/banner rotation=0 faces South (+Z), local front faces North (-Z)
            return 180.0f + static_cast<float>(r & 15) * 22.5f;
        }
    }
    return 0.0f;
}

std::array<std::uint8_t, 4> resolve_prim_color(
    const ModCodecContext& ctx,
    const assets::ParametricPrimitive& prim) {
    const assets::AdapterTintSpec* spec = prim.tint ? &(*prim.tint) : nullptr;
    if (spec == nullptr && ctx.adapters != nullptr && ctx.state != nullptr) {
        spec = ctx.adapters->find_block_tint(ctx.state->id);
    }
    if (spec == nullptr) {
        return {255, 255, 255, 255};
    }
    switch (spec->kind) {
        case assets::AdapterTintKind::Grass:
            return ctx.sample_biome_tint(assets::BlockTintKind::Grass, ctx.state, 0);
        case assets::AdapterTintKind::Foliage:
            return ctx.sample_biome_tint(assets::BlockTintKind::Foliage, ctx.state, 0);
        case assets::AdapterTintKind::Water:
            return ctx.sample_biome_tint(assets::BlockTintKind::Water, ctx.state, 0);
        case assets::AdapterTintKind::Fixed:
            return spec->fixed_rgba;
        case assets::AdapterTintKind::None:
            return {255, 255, 255, 255};
    }
    return {255, 255, 255, 255};
}

std::string resolve_texture_id_with_alias(
    const ModCodecContext& ctx,
    std::string_view raw_tex) {
    if (raw_tex.empty()) {
        return "mmep:solid_fallback";
    }
    if (ctx.adapters != nullptr) {
        if (auto alias = ctx.adapters->find_texture_alias(raw_tex)) {
            return std::string(*alias);
        }
    }
    return std::string(raw_tex);
}

std::array<std::string, 6> resolve_prim_face_textures(
    const ModCodecContext& ctx,
    const assets::ParametricPrimitive& prim) {
    const std::string base_tex = resolve_texture_id_with_alias(ctx, prim.texture);
    std::array<std::string, 6> out{};
    for (std::size_t i = 0; i < 6; ++i) {
        if (!prim.face_textures[i].empty()) {
            out[i] = resolve_texture_id_with_alias(ctx, prim.face_textures[i]);
        } else {
            out[i] = base_tex;
        }
    }
    return out;
}

struct PrimTransform {
    detail::Vec3 prim_origin = {0.5f, 0.5f, 0.5f};
    std::array<float, 3> prim_rot_deg = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> rule_rot_deg = {0.0f, 0.0f, 0.0f};
    float facing_yaw_deg = 0.0f;
    std::array<float, 3> base = {0.0f, 0.0f, 0.0f};
};

detail::Vec3 apply_euler_deg(
    detail::Vec3 p,
    const detail::Vec3& pivot,
    const std::array<float, 3>& rot_deg) noexcept {
    if (std::fabs(rot_deg[0]) > 1e-4f) {
        p = detail::rotate_around_axis_deg(p, pivot, 'x', rot_deg[0]);
    }
    if (std::fabs(rot_deg[1]) > 1e-4f) {
        // CW viewed from +Y, matching Minecraft blockstate facing/rotation convention
        p = detail::rotate_around_axis_deg(p, pivot, 'y', -rot_deg[1]);
    }
    if (std::fabs(rot_deg[2]) > 1e-4f) {
        p = detail::rotate_around_axis_deg(p, pivot, 'z', rot_deg[2]);
    }
    return p;
}

detail::Vec3 apply_prim_transform(
    detail::Vec3 p,
    const PrimTransform& xform) noexcept {
    constexpr detail::Vec3 kBlockCenter{0.5f, 0.5f, 0.5f};
    p = apply_euler_deg(p, xform.prim_origin, xform.prim_rot_deg);
    p = apply_euler_deg(p, kBlockCenter, xform.rule_rot_deg);
    if (std::fabs(xform.facing_yaw_deg) > 1e-4f) {
        p = detail::rotate_around_axis_deg(p, kBlockCenter, 'y', -xform.facing_yaw_deg);
    }
    return {p[0] + xform.base[0], p[1] + xform.base[1], p[2] + xform.base[2]};
}

void emit_prim_quad(
    std::array<detail::Vec3, 4> corners,
    const std::array<detail::Vec2, 4>& uvs,
    const PrimTransform& xform,
    const std::string& tex_id,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    std::uint8_t emissive,
    ModQuadEmitter& out) {
    for (auto& p : corners) {
        p = apply_prim_transform(p, xform);
    }
    ModQuad q{};
    q.texture_id = tex_id;
    q.alpha_override = alpha_ov;
    q.corners = corners;
    q.normal = detail::compute_quad_normal(corners);
    q.uvs = uvs;
    q.color = color;
    q.emissive = emissive;
    out.emit_quad(q);
}

bool box_face_is_non_degenerate(const detail::Vec3& lo, const detail::Vec3& hi, assets::Direction dir) noexcept {
    const float dx = hi[0] - lo[0];
    const float dy = hi[1] - lo[1];
    const float dz = hi[2] - lo[2];
    switch (dir) {
        case assets::Direction::Down:
        case assets::Direction::Up:
            return dx > 1e-4f && dz > 1e-4f;
        case assets::Direction::North:
        case assets::Direction::South:
            return dx > 1e-4f && dy > 1e-4f;
        case assets::Direction::West:
        case assets::Direction::East:
            return dy > 1e-4f && dz > 1e-4f;
    }
    return false;
}

void emit_box_primitive(
    const assets::ParametricPrimitive& prim,
    const PrimTransform& xform,
    const std::array<std::string, 6>& face_tex,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    ModQuadEmitter& out) {
    const detail::Vec3 lo{
        std::min(prim.from[0], prim.to[0]) / 16.0f,
        std::min(prim.from[1], prim.to[1]) / 16.0f,
        std::min(prim.from[2], prim.to[2]) / 16.0f,
    };
    const detail::Vec3 hi{
        std::max(prim.from[0], prim.to[0]) / 16.0f,
        std::max(prim.from[1], prim.to[1]) / 16.0f,
        std::max(prim.from[2], prim.to[2]) / 16.0f,
    };
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        if (!box_face_is_non_degenerate(lo, hi, dir)) {
            continue;
        }
        emit_prim_quad(
            detail::build_box_face_corners(lo, hi, dir),
            detail::build_box_face_uvs(lo, hi, dir),
            xform,
            face_tex[static_cast<std::size_t>(di)],
            alpha_ov,
            color,
            prim.emissive,
            out);
    }
}

assets::Direction dominant_cardinal_dir(const detail::Vec3& v) noexcept {
    const float ax = std::fabs(v[0]);
    const float ay = std::fabs(v[1]);
    const float az = std::fabs(v[2]);
    if (ax >= ay && ax >= az) {
        return v[0] >= 0.0f ? assets::Direction::East : assets::Direction::West;
    }
    if (ay >= ax && ay >= az) {
        return v[1] >= 0.0f ? assets::Direction::Up : assets::Direction::Down;
    }
    return v[2] >= 0.0f ? assets::Direction::South : assets::Direction::North;
}

void emit_cylinder_primitive(
    const assets::ParametricPrimitive& prim,
    const PrimTransform& xform,
    const std::array<std::string, 6>& face_tex,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    ModQuadEmitter& out) {
    const int n = std::clamp(prim.segments, 4, 24);
    const float r = std::max(0.003f, prim.radius / 16.0f);
    const float half_h = std::max(0.003f, (prim.height * 0.5f) / 16.0f);
    const detail::Vec3 ctr{prim.center[0] / 16.0f, prim.center[1] / 16.0f, prim.center[2] / 16.0f};

    // Proper right-handed basis (e1, e_ax, e2) with det = +1 so CCW winding is outward on every axis
    detail::Vec3 e1{1.0f, 0.0f, 0.0f};
    detail::Vec3 e_ax{0.0f, 1.0f, 0.0f};
    detail::Vec3 e2{0.0f, 0.0f, 1.0f};
    assets::Direction pos_cap_dir = assets::Direction::Up;
    assets::Direction neg_cap_dir = assets::Direction::Down;
    if (prim.axis == 'x') {
        e1 = {0.0f, 0.0f, 1.0f};
        e_ax = {1.0f, 0.0f, 0.0f};
        e2 = {0.0f, 1.0f, 0.0f};
        pos_cap_dir = assets::Direction::East;
        neg_cap_dir = assets::Direction::West;
    } else if (prim.axis == 'z') {
        e1 = {0.0f, 1.0f, 0.0f};
        e_ax = {0.0f, 0.0f, 1.0f};
        e2 = {1.0f, 0.0f, 0.0f};
        pos_cap_dir = assets::Direction::South;
        neg_cap_dir = assets::Direction::North;
    }

    std::vector<detail::Vec3> ring_lo(static_cast<std::size_t>(n));
    std::vector<detail::Vec3> ring_hi(static_cast<std::size_t>(n));
    std::vector<detail::Vec2> cap_uv(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(n);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        for (std::size_t k = 0; k < 3; ++k) {
            const float rad_off = r * (ca * e1[k] + sa * e2[k]);
            ring_lo[static_cast<std::size_t>(i)][k] = ctr[k] + rad_off - half_h * e_ax[k];
            ring_hi[static_cast<std::size_t>(i)][k] = ctr[k] + rad_off + half_h * e_ax[k];
        }
        cap_uv[static_cast<std::size_t>(i)] = {
            std::clamp(0.5f + 0.5f * ca, 0.0f, 1.0f),
            std::clamp(0.5f + 0.5f * sa, 0.0f, 1.0f),
        };
    }

    // Side quads (CCW outward: hi[next] -> lo[next] -> lo[i] -> hi[i])
    for (int i = 0; i < n; ++i) {
        const int next = (i + 1) % n;
        const float u0 = static_cast<float>(i) / static_cast<float>(n);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(n);
        const float ang_mid = (2.0f * kPi * (static_cast<float>(i) + 0.5f)) / static_cast<float>(n);
        const float cm = std::cos(ang_mid);
        const float sm = std::sin(ang_mid);
        const detail::Vec3 radial{
            cm * e1[0] + sm * e2[0],
            cm * e1[1] + sm * e2[1],
            cm * e1[2] + sm * e2[2],
        };
        const auto side_dir = dominant_cardinal_dir(radial);
        emit_prim_quad(
            {ring_hi[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(i)],
             ring_hi[static_cast<std::size_t>(i)]},
            {{{u1, 0.0f}, {u1, 1.0f}, {u0, 1.0f}, {u0, 0.0f}}},
            xform,
            face_tex[static_cast<std::size_t>(side_dir)],
            alpha_ov,
            color,
            prim.emissive,
            out);
    }

    // Non-degenerate convex cap quads via chord fan (pairing 2 adjacent triangles per quad).
    // If n is odd, split the closing edge at its midpoint so zero degenerate triangles are emitted.
    auto emit_cap = [&](const std::vector<detail::Vec3>& ring, bool reverse_ccw, assets::Direction cap_dir) {
        const std::string& cap_tex = face_tex[static_cast<std::size_t>(cap_dir)];
        auto idx = [&](int k) -> std::size_t {
            return static_cast<std::size_t>(reverse_ccw ? ((n - k) % n) : (k % n));
        };
        const std::size_t i0 = idx(0);
        int k = 1;
        while (k + 2 < n) {
            const std::size_t ia = idx(k);
            const std::size_t ib = idx(k + 1);
            const std::size_t ic = idx(k + 2);
            emit_prim_quad(
                {ring[i0], ring[ia], ring[ib], ring[ic]},
                {cap_uv[i0], cap_uv[ia], cap_uv[ib], cap_uv[ic]},
                xform,
                cap_tex,
                alpha_ov,
                color,
                prim.emissive,
                out);
            k += 2;
        }
        if (k + 1 < n) {
            // Remaining single triangle (when n is odd): split opposite edge (ia, ib) at midpoint -> 2 positive-area tris
            const std::size_t ia = idx(k);
            const std::size_t ib = idx(k + 1);
            const detail::Vec3 mid{
                0.5f * (ring[ia][0] + ring[ib][0]),
                0.5f * (ring[ia][1] + ring[ib][1]),
                0.5f * (ring[ia][2] + ring[ib][2]),
            };
            const detail::Vec2 mid_uv{
                0.5f * (cap_uv[ia][0] + cap_uv[ib][0]),
                0.5f * (cap_uv[ia][1] + cap_uv[ib][1]),
            };
            emit_prim_quad(
                {ring[i0], ring[ia], mid, ring[ib]},
                {cap_uv[i0], cap_uv[ia], mid_uv, cap_uv[ib]},
                xform,
                cap_tex,
                alpha_ov,
                color,
                prim.emissive,
                out);
        }
    };

    emit_cap(ring_hi, true, pos_cap_dir);  // +axis cap
    emit_cap(ring_lo, false, neg_cap_dir); // -axis cap
}

void emit_sloped_roof_primitive(
    const assets::ParametricPrimitive& prim,
    const PrimTransform& xform,
    const std::array<std::string, 6>& face_tex,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    ModQuadEmitter& out) {
    const detail::Vec3 lo{
        std::min(prim.from[0], prim.to[0]) / 16.0f,
        std::min(prim.from[1], prim.to[1]) / 16.0f,
        std::min(prim.from[2], prim.to[2]) / 16.0f,
    };
    const detail::Vec3 hi{
        std::max(prim.from[0], prim.to[0]) / 16.0f,
        std::max(prim.from[1], prim.to[1]) / 16.0f,
        std::max(prim.from[2], prim.to[2]) / 16.0f,
    };
    if ((hi[0] - lo[0]) < 1e-4f || (hi[1] - lo[1]) < 1e-4f || (hi[2] - lo[2]) < 1e-4f) {
        return;
    }

    // 1. Bottom face (-Y)
    emit_prim_quad(
        detail::build_box_face_corners(lo, hi, assets::Direction::Down),
        detail::build_box_face_uvs(lo, hi, assets::Direction::Down),
        xform, face_tex[static_cast<std::size_t>(assets::Direction::Down)], alpha_ov, color, prim.emissive, out);

    // 2. Back vertical ridge wall (-Z / North)
    emit_prim_quad(
        detail::build_box_face_corners(lo, hi, assets::Direction::North),
        detail::build_box_face_uvs(lo, hi, assets::Direction::North),
        xform, face_tex[static_cast<std::size_t>(assets::Direction::North)], alpha_ov, color, prim.emissive, out);

    // 3. Sloped roof plane rising from (y=lo[1], z=hi[2]) up to (y=hi[1], z=lo[2])
    const std::string& slope_tex =
        !prim.face_textures[static_cast<std::size_t>(assets::Direction::Up)].empty()
            ? face_tex[static_cast<std::size_t>(assets::Direction::Up)]
            : face_tex[static_cast<std::size_t>(assets::Direction::South)];
    const std::array<detail::Vec3, 4> slope_c{{
        {lo[0], hi[1], lo[2]}, // Top-Left (ridge west)
        {lo[0], lo[1], hi[2]}, // Bottom-Left (eave west)
        {hi[0], lo[1], hi[2]}, // Bottom-Right (eave east)
        {hi[0], hi[1], lo[2]}, // Top-Right (ridge east)
    }};
    const std::array<detail::Vec2, 4> slope_uv{{
        {std::clamp(lo[0], 0.0f, 1.0f), std::clamp(lo[2], 0.0f, 1.0f)},
        {std::clamp(lo[0], 0.0f, 1.0f), std::clamp(hi[2], 0.0f, 1.0f)},
        {std::clamp(hi[0], 0.0f, 1.0f), std::clamp(hi[2], 0.0f, 1.0f)},
        {std::clamp(hi[0], 0.0f, 1.0f), std::clamp(lo[2], 0.0f, 1.0f)},
    }};
    emit_prim_quad(slope_c, slope_uv, xform, slope_tex, alpha_ov, color, prim.emissive, out);

    // 4 & 5. West (-X) and East (+X) triangular gable walls, split cleanly at vertical back midpoint
    // so both triangles (0,1,2) and (0,2,3) have strictly positive area and exact outward normals.
    const float mid_y = 0.5f * (lo[1] + hi[1]);
    const float v_lo = std::clamp(1.0f - hi[1], 0.0f, 1.0f);
    const float v_mid = std::clamp(1.0f - mid_y, 0.0f, 1.0f);
    const float v_hi = std::clamp(1.0f - lo[1], 0.0f, 1.0f);
    const float uz0 = std::clamp(lo[2], 0.0f, 1.0f);
    const float uz1 = std::clamp(hi[2], 0.0f, 1.0f);

    // West gable (-X)
    emit_prim_quad(
        {{{lo[0], lo[1], hi[2]}, {lo[0], hi[1], lo[2]}, {lo[0], mid_y, lo[2]}, {lo[0], lo[1], lo[2]}}},
        {{{uz1, v_hi}, {uz0, v_lo}, {uz0, v_mid}, {uz0, v_hi}}},
        xform, face_tex[static_cast<std::size_t>(assets::Direction::West)], alpha_ov, color, prim.emissive, out);

    // East gable (+X)
    emit_prim_quad(
        {{{hi[0], lo[1], hi[2]}, {hi[0], lo[1], lo[2]}, {hi[0], mid_y, lo[2]}, {hi[0], hi[1], lo[2]}}},
        {{{1.0f - uz1, v_hi}, {1.0f - uz0, v_hi}, {1.0f - uz0, v_mid}, {1.0f - uz0, v_lo}}},
        xform, face_tex[static_cast<std::size_t>(assets::Direction::East)], alpha_ov, color, prim.emissive, out);
}

void emit_sign_board_primitive(
    const ModCodecContext& ctx,
    const assets::ParametricPrimitive& prim,
    const PrimTransform& xform,
    const std::array<std::string, 6>& face_tex,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    ModQuadEmitter& out) {
    const detail::Vec3 lo{
        std::min(prim.from[0], prim.to[0]) / 16.0f,
        std::min(prim.from[1], prim.to[1]) / 16.0f,
        std::min(prim.from[2], prim.to[2]) / 16.0f,
    };
    const detail::Vec3 hi{
        std::max(prim.from[0], prim.to[0]) / 16.0f,
        std::max(prim.from[1], prim.to[1]) / 16.0f,
        std::max(prim.from[2], prim.to[2]) / 16.0f,
    };

    // Board faces: front (-Z North) & back (+Z South) get full [0..1]x[0..1] UVs so sign artwork
    // maps cleanly edge-to-edge without clipping; thin rim faces use proportional box UVs.
    static constexpr std::array<detail::Vec2, 4> kFullFaceUv{{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        if (!box_face_is_non_degenerate(lo, hi, dir)) {
            continue;
        }
        const auto uvs = (dir == assets::Direction::North || dir == assets::Direction::South)
            ? kFullFaceUv
            : detail::build_box_face_uvs(lo, hi, dir);
        emit_prim_quad(
            detail::build_box_face_corners(lo, hi, dir),
            uvs,
            xform,
            face_tex[static_cast<std::size_t>(di)],
            alpha_ov,
            color,
            prim.emissive,
            out);
    }

    // Optional centered support post underneath the board
    if (prim.sign_has_post && lo[1] > 1e-3f) {
        const float cx = 0.5f * (lo[0] + hi[0]);
        const float cz = 0.5f * (lo[2] + hi[2]);
        const float hw = std::clamp((prim.post_width * 0.5f) / 16.0f, 0.005f, 0.25f);
        const detail::Vec3 plo{cx - hw, 0.0f, cz - hw};
        const detail::Vec3 phi{cx + hw, lo[1], cz + hw};
        const std::string post_tex = !prim.post_texture.empty()
            ? resolve_texture_id_with_alias(ctx, prim.post_texture)
            : (!prim.texture.empty()
                   ? resolve_texture_id_with_alias(ctx, prim.texture)
                   : face_tex[static_cast<std::size_t>(assets::Direction::Down)]);
        const bool top_flush_inside_board =
            plo[0] >= lo[0] - 1e-4f && phi[0] <= hi[0] + 1e-4f &&
            plo[2] >= lo[2] - 1e-4f && phi[2] <= hi[2] + 1e-4f;
        for (int di = 0; di < 6; ++di) {
            const auto dir = static_cast<assets::Direction>(di);
            if (top_flush_inside_board && dir == assets::Direction::Up) {
                continue;
            }
            if (!box_face_is_non_degenerate(plo, phi, dir)) {
                continue;
            }
            emit_prim_quad(
                detail::build_box_face_corners(plo, phi, dir),
                detail::build_box_face_uvs(plo, phi, dir),
                xform,
                post_tex,
                alpha_ov,
                color,
                prim.emissive,
                out);
        }
    }
}

class ParametricAdapterCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "parametric_adapter_v2"; }
    int priority() const noexcept override { return 80; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* adapters) const noexcept override {
        return adapters != nullptr && adapters->find_geometry_template(block_id) != nullptr;
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* adapters) const noexcept override {
        if (adapters != nullptr) {
            if (const auto* rule = adapters->find_geometry_template(block_id)) {
                return rule->full_opaque;
            }
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.adapters == nullptr || ctx.state == nullptr) {
            return false;
        }
        const auto* rule = ctx.adapters->find_geometry_template(ctx.state->id);
        if (rule == nullptr || rule->primitives.empty()) {
            return false;
        }

        const float yaw = rule->facing_rotate ? facing_or_rotation_yaw_deg(*ctx.state) : 0.0f;
        const std::optional<assets::AlphaClass> block_alpha = ctx.adapters->find_alpha_override(ctx.state->id);

        for (const auto& prim : rule->primitives) {
            const auto face_tex = resolve_prim_face_textures(ctx, prim);
            const auto color = resolve_prim_color(ctx, prim);
            const auto alpha_ov = prim.alpha.has_value() ? prim.alpha : block_alpha;
            PrimTransform xform{};
            xform.prim_origin = {prim.origin[0] / 16.0f, prim.origin[1] / 16.0f, prim.origin[2] / 16.0f};
            xform.prim_rot_deg = prim.rotation_deg;
            xform.rule_rot_deg = rule->rotation_deg;
            xform.facing_yaw_deg = yaw;
            xform.base = ctx.local_base;
            switch (prim.kind) {
                case assets::ParametricPrimitiveKind::Box:
                    emit_box_primitive(prim, xform, face_tex, alpha_ov, color, out);
                    break;
                case assets::ParametricPrimitiveKind::Cylinder:
                    emit_cylinder_primitive(prim, xform, face_tex, alpha_ov, color, out);
                    break;
                case assets::ParametricPrimitiveKind::SlopedRoof:
                    emit_sloped_roof_primitive(prim, xform, face_tex, alpha_ov, color, out);
                    break;
                case assets::ParametricPrimitiveKind::SignBoard:
                    emit_sign_board_primitive(ctx, prim, xform, face_tex, alpha_ov, color, out);
                    break;
            }
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_parametric_adapter_codec() {
    return std::make_unique<ParametricAdapterCodec>();
}

} // namespace mmep::mod_codecs
