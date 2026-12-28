// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::mod_codecs {
namespace {

constexpr float kPi = 3.14159265358979323846f;

int facing_rot_y_cw_deg(const world::BlockState& st) noexcept {
    auto it = st.properties.find("facing");
    if (it == st.properties.end()) {
        return 0;
    }
    const std::string_view f = it->second;
    if (f == "east")  return 90;
    if (f == "south") return 180;
    if (f == "west")  return 270;
    return 0; // north (canonical)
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

std::string resolve_prim_texture(
    const ModCodecContext& ctx,
    const assets::ParametricPrimitive& prim) {
    if (prim.texture.empty()) {
        return "mmep:solid_fallback";
    }
    if (ctx.adapters != nullptr) {
        if (auto alias = ctx.adapters->find_texture_alias(prim.texture)) {
            return std::string(*alias);
        }
    }
    return prim.texture;
}

detail::Vec3 apply_facing_and_base(
    detail::Vec3 p,
    int yaw_deg,
    const std::array<float, 3>& base) noexcept {
    if (yaw_deg != 0) {
        constexpr detail::Vec3 kCenter{0.5f, 0.5f, 0.5f};
        p = detail::rotate_around_axis_deg(p, kCenter, 'y', -static_cast<float>(yaw_deg));
    }
    return {p[0] + base[0], p[1] + base[1], p[2] + base[2]};
}

void emit_prim_quad(
    std::array<detail::Vec3, 4> corners,
    const std::array<detail::Vec2, 4>& uvs,
    int yaw_deg,
    const std::array<float, 3>& base,
    const std::string& tex_id,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<std::uint8_t, 4>& color,
    std::uint8_t emissive,
    ModQuadEmitter& out) {
    for (auto& p : corners) {
        p = apply_facing_and_base(p, yaw_deg, base);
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

void emit_box_primitive(
    const assets::ParametricPrimitive& prim,
    int yaw_deg,
    const std::array<float, 3>& base,
    const std::string& tex_id,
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
    if ((hi[0] - lo[0]) < 1e-4f && (hi[1] - lo[1]) < 1e-4f && (hi[2] - lo[2]) < 1e-4f) {
        return;
    }
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        emit_prim_quad(
            detail::build_box_face_corners(lo, hi, dir),
            detail::build_box_face_uvs(lo, hi, dir),
            yaw_deg,
            base,
            tex_id,
            alpha_ov,
            color,
            prim.emissive,
            out);
    }
}

void emit_cylinder_primitive(
    const assets::ParametricPrimitive& prim,
    int yaw_deg,
    const std::array<float, 3>& base,
    const std::string& tex_id,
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
    if (prim.axis == 'x') {
        e1 = {0.0f, 0.0f, 1.0f};
        e_ax = {1.0f, 0.0f, 0.0f};
        e2 = {0.0f, 1.0f, 0.0f};
    } else if (prim.axis == 'z') {
        e1 = {0.0f, 1.0f, 0.0f};
        e_ax = {0.0f, 0.0f, 1.0f};
        e2 = {1.0f, 0.0f, 0.0f};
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
        emit_prim_quad(
            {ring_hi[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(i)],
             ring_hi[static_cast<std::size_t>(i)]},
            {{{u1, 0.0f}, {u1, 1.0f}, {u0, 1.0f}, {u0, 0.0f}}},
            yaw_deg,
            base,
            tex_id,
            alpha_ov,
            color,
            prim.emissive,
            out);
    }

    // Non-degenerate convex cap quads via chord fan (pairing 2 adjacent triangles per quad).
    // If n is odd, split the closing edge at its midpoint so zero degenerate triangles are emitted.
    auto emit_cap = [&](const std::vector<detail::Vec3>& ring, bool reverse_ccw) {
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
                yaw_deg,
                base,
                tex_id,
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
                yaw_deg,
                base,
                tex_id,
                alpha_ov,
                color,
                prim.emissive,
                out);
        }
    };

    emit_cap(ring_hi, true);  // +axis cap
    emit_cap(ring_lo, false); // -axis cap
}

void emit_sloped_roof_primitive(
    const assets::ParametricPrimitive& prim,
    int yaw_deg,
    const std::array<float, 3>& base,
    const std::string& tex_id,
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
        yaw_deg, base, tex_id, alpha_ov, color, prim.emissive, out);

    // 2. Back vertical ridge wall (-Z / North)
    emit_prim_quad(
        detail::build_box_face_corners(lo, hi, assets::Direction::North),
        detail::build_box_face_uvs(lo, hi, assets::Direction::North),
        yaw_deg, base, tex_id, alpha_ov, color, prim.emissive, out);

    // 3. Sloped roof plane rising from (y=lo[1], z=hi[2]) up to (y=hi[1], z=lo[2])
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
    emit_prim_quad(slope_c, slope_uv, yaw_deg, base, tex_id, alpha_ov, color, prim.emissive, out);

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
        yaw_deg, base, tex_id, alpha_ov, color, prim.emissive, out);

    // East gable (+X)
    emit_prim_quad(
        {{{hi[0], lo[1], hi[2]}, {hi[0], lo[1], lo[2]}, {hi[0], mid_y, lo[2]}, {hi[0], hi[1], lo[2]}}},
        {{{1.0f - uz1, v_hi}, {1.0f - uz0, v_hi}, {1.0f - uz0, v_mid}, {1.0f - uz0, v_lo}}},
        yaw_deg, base, tex_id, alpha_ov, color, prim.emissive, out);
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

        const int yaw = rule->facing_rotate ? facing_rot_y_cw_deg(*ctx.state) : 0;
        const std::optional<assets::AlphaClass> block_alpha = ctx.adapters->find_alpha_override(ctx.state->id);

        for (const auto& prim : rule->primitives) {
            const std::string tex_id = resolve_prim_texture(ctx, prim);
            const auto color = resolve_prim_color(ctx, prim);
            const auto alpha_ov = prim.alpha.has_value() ? prim.alpha : block_alpha;
            switch (prim.kind) {
                case assets::ParametricPrimitiveKind::Box:
                    emit_box_primitive(prim, yaw, ctx.local_base, tex_id, alpha_ov, color, out);
                    break;
                case assets::ParametricPrimitiveKind::Cylinder:
                    emit_cylinder_primitive(prim, yaw, ctx.local_base, tex_id, alpha_ov, color, out);
                    break;
                case assets::ParametricPrimitiveKind::SlopedRoof:
                    emit_sloped_roof_primitive(prim, yaw, ctx.local_base, tex_id, alpha_ov, color, out);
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
