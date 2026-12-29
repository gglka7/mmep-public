// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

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
constexpr float kInv16 = 1.0f / 16.0f;
constexpr detail::Vec3 kBlockCenter = {0.5f, 0.5f, 0.5f};

std::string_view get_prop(const world::BlockState& st, std::string_view key, std::string_view fallback) {
    auto it = st.properties.find(std::string(key));
    return (it != st.properties.end()) ? std::string_view(it->second) : fallback;
}

bool has_prop(const world::BlockState& st, std::string_view key) {
    return st.properties.find(std::string(key)) != st.properties.end();
}

int facing_yaw_cw_deg(std::string_view facing) noexcept {
    if (facing == "south") return 0;
    if (facing == "west")  return 90;
    if (facing == "north") return 180;
    if (facing == "east")  return 270;
    return 0;
}

// Proper rigid rotation (det = +1) mapping canonical +Y axis to the target world axis ("x", "y", "z").
detail::Vec3 orient_from_y_axis(detail::Vec3 p, std::string_view axis) noexcept {
    if (axis == "z") {
        return detail::rotate_around_axis_deg(p, kBlockCenter, 'x', 90.0f);
    }
    if (axis == "x") {
        return detail::rotate_around_axis_deg(p, kBlockCenter, 'z', -90.0f);
    }
    return p;
}

// Proper rigid rotation (det = +1) mapping canonical +Y direction to any 6-way facing.
detail::Vec3 orient_from_up_facing(detail::Vec3 p, std::string_view facing) noexcept {
    if (facing == "down")  return detail::rotate_around_axis_deg(p, kBlockCenter, 'x', 180.0f);
    if (facing == "south") return detail::rotate_around_axis_deg(p, kBlockCenter, 'x', 90.0f);
    if (facing == "north") return detail::rotate_around_axis_deg(p, kBlockCenter, 'x', -90.0f);
    if (facing == "east")  return detail::rotate_around_axis_deg(p, kBlockCenter, 'z', -90.0f);
    if (facing == "west")  return detail::rotate_around_axis_deg(p, kBlockCenter, 'z', 90.0f);
    return p; // "up"
}

std::string pick_existing_tex(const ModCodecContext& ctx, std::string_view preferred, std::string_view fallback) {
    if (ctx.textures != nullptr && ctx.textures->load_texture(preferred).ok()) {
        return std::string(preferred);
    }
    if (ctx.textures != nullptr && ctx.textures->load_texture(fallback).ok()) {
        return std::string(fallback);
    }
    return "mmep:solid_fallback";
}

std::string pick_existing_tex3(
    const ModCodecContext& ctx,
    std::string_view p1,
    std::string_view p2,
    std::string_view p3) {
    if (ctx.textures != nullptr && ctx.textures->load_texture(p1).ok()) {
        return std::string(p1);
    }
    return pick_existing_tex(ctx, p2, p3);
}

std::array<std::string, 6> uniform_faces(const std::string& tex) {
    return {tex, tex, tex, tex, tex, tex};
}

std::array<std::string, 6> capped_y_faces(const std::string& side_tex, const std::string& cap_tex) {
    return {cap_tex, cap_tex, side_tex, side_tex, side_tex, side_tex};
}

void emit_rotated_box_per_face_color(
    const detail::Vec3& lo,
    const detail::Vec3& hi,
    float yaw_deg,
    float pitch_deg,
    const std::array<std::string, 6>& face_tex,
    const std::array<std::array<std::uint8_t, 4>, 6>& face_colors,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        if (!detail::box_face_is_non_degenerate(lo, hi, dir)) continue;
        auto corners = detail::build_box_face_corners(lo, hi, dir);
        for (auto& p : corners) {
            if (std::fabs(pitch_deg) > 1e-4f) {
                p = detail::rotate_around_axis_deg(p, kBlockCenter, 'x', pitch_deg);
            }
            if (std::fabs(yaw_deg) > 1e-4f) {
                p = detail::rotate_around_axis_deg(p, kBlockCenter, 'y', -yaw_deg);
            }
            p[0] += base[0];
            p[1] += base[1];
            p[2] += base[2];
        }
        ModQuad q{};
        q.texture_id = face_tex[static_cast<std::size_t>(di)];
        q.alpha_override = alpha_ov;
        q.corners = corners;
        q.normal = detail::compute_quad_normal(corners);
        q.uvs = detail::build_box_face_uvs(lo, hi, dir);
        q.color = face_colors[static_cast<std::size_t>(di)];
        q.emissive = 0;
        out.emit_quad(q);
    }
}

void emit_rotated_box(
    const detail::Vec3& lo,
    const detail::Vec3& hi,
    float yaw_deg,
    float pitch_deg,
    const std::array<std::string, 6>& face_tex,
    const std::array<std::uint8_t, 4>& color,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    const std::array<std::array<std::uint8_t, 4>, 6> uniform_col{color, color, color, color, color, color};
    emit_rotated_box_per_face_color(lo, hi, yaw_deg, pitch_deg, face_tex, uniform_col, alpha_ov, base, out);
}

// Emits a canonical Y-space box [from16..to16], spins it around Y by `spin_y_deg`,
// then applies a proper orientation transform (axis or 6-way facing) preserving outward CCW winding.
template <typename OrientFn>
void emit_canonical_box(
    std::array<float, 3> from16,
    std::array<float, 3> to16,
    float spin_y_deg,
    OrientFn&& orient_fn,
    const std::array<std::string, 6>& face_tex,
    const std::array<std::uint8_t, 4>& color,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    const detail::Vec3 lo{
        std::min(from16[0], to16[0]) * kInv16,
        std::min(from16[1], to16[1]) * kInv16,
        std::min(from16[2], to16[2]) * kInv16,
    };
    const detail::Vec3 hi{
        std::max(from16[0], to16[0]) * kInv16,
        std::max(from16[1], to16[1]) * kInv16,
        std::max(from16[2], to16[2]) * kInv16,
    };
    if ((hi[0] - lo[0]) < 1e-4f || (hi[1] - lo[1]) < 1e-4f || (hi[2] - lo[2]) < 1e-4f) {
        return;
    }
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        auto corners = detail::build_box_face_corners(lo, hi, dir);
        for (auto& p : corners) {
            if (std::fabs(spin_y_deg) > 1e-4f) {
                p = detail::rotate_around_axis_deg(p, kBlockCenter, 'y', spin_y_deg);
            }
            p = orient_fn(p);
            p[0] += base[0];
            p[1] += base[1];
            p[2] += base[2];
        }
        ModQuad q{};
        q.texture_id = face_tex[static_cast<std::size_t>(di)];
        q.alpha_override = alpha_ov;
        q.corners = corners;
        q.normal = detail::compute_quad_normal(corners);
        q.uvs = detail::build_box_face_uvs(lo, hi, dir);
        q.color = color;
        q.emissive = 0;
        out.emit_quad(q);
    }
}

// Emits a closed watertight regular N-gon prism (N must be even >= 4) centered at (8, [y0..y1], 8) along Y,
// then applies a proper orientation transform (det = +1) so every quad is strictly outward CCW with area2 > 1e-5.
template <typename OrientFn>
void emit_canonical_prism(
    float y0_16,
    float y1_16,
    float radius_16,
    int segments,
    OrientFn&& orient_fn,
    const std::string& side_tex,
    const std::string& cap_tex,
    const std::array<std::uint8_t, 4>& color,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    const int n = std::max(4, (segments & ~1)); // force even >= 4 so cap fan has zero degenerate tris
    const float y0 = std::min(y0_16, y1_16) * kInv16;
    const float y1 = std::max(y0_16, y1_16) * kInv16;
    const float r = std::max(0.01f, radius_16 * kInv16);
    if ((y1 - y0) < 1e-4f) {
        return;
    }

    std::vector<detail::Vec3> ring_lo(static_cast<std::size_t>(n));
    std::vector<detail::Vec3> ring_hi(static_cast<std::size_t>(n));
    std::vector<detail::Vec2> cap_uv(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(n);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        detail::Vec3 plo{0.5f + r * ca, y0, 0.5f + r * sa};
        detail::Vec3 phi{0.5f + r * ca, y1, 0.5f + r * sa};
        plo = orient_fn(plo);
        phi = orient_fn(phi);
        plo[0] += base[0]; plo[1] += base[1]; plo[2] += base[2];
        phi[0] += base[0]; phi[1] += base[1]; phi[2] += base[2];
        ring_lo[static_cast<std::size_t>(i)] = plo;
        ring_hi[static_cast<std::size_t>(i)] = phi;
        cap_uv[static_cast<std::size_t>(i)] = {
            std::clamp(0.5f + 0.5f * ca, 0.0f, 1.0f),
            std::clamp(0.5f + 0.5f * sa, 0.0f, 1.0f),
        };
    }

    auto push_quad = [&](const std::array<detail::Vec3, 4>& c,
                         const std::array<detail::Vec2, 4>& uvs,
                         const std::string& tex) {
        ModQuad q{};
        q.texture_id = tex;
        q.alpha_override = alpha_ov;
        q.corners = c;
        q.normal = detail::compute_quad_normal(c);
        q.uvs = uvs;
        q.color = color;
        q.emissive = 0;
        out.emit_quad(q);
    };

    // Outward CCW side quads: hi[next] -> lo[next] -> lo[i] -> hi[i]
    for (int i = 0; i < n; ++i) {
        const int next = (i + 1) % n;
        const float u0 = static_cast<float>(i) / static_cast<float>(n);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(n);
        push_quad(
            {ring_hi[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(next)],
             ring_lo[static_cast<std::size_t>(i)],
             ring_hi[static_cast<std::size_t>(i)]},
            {{{u1, 0.0f}, {u1, 1.0f}, {u0, 1.0f}, {u0, 0.0f}}},
            side_tex);
    }

    // Outward CCW end caps using paired non-degenerate chord fan (n is even)
    auto emit_cap = [&](const std::vector<detail::Vec3>& ring, bool reverse_ccw) {
        auto idx = [&](int k) -> std::size_t {
            return static_cast<std::size_t>(reverse_ccw ? ((n - k) % n) : (k % n));
        };
        const std::size_t i0 = idx(0);
        for (int k = 1; k + 2 < n; k += 2) {
            const std::size_t ia = idx(k);
            const std::size_t ib = idx(k + 1);
            const std::size_t ic = idx(k + 2);
            push_quad(
                {ring[i0], ring[ia], ring[ib], ring[ic]},
                {cap_uv[i0], cap_uv[ia], cap_uv[ib], cap_uv[ic]},
                cap_tex);
        }
    };

    emit_cap(ring_hi, true);  // +Y cap
    emit_cap(ring_lo, false); // -Y cap
}

// Emits a single straight Create track segment (twin steel rails + two wooden sleepers)
// oriented by yaw (CW deg) and optional ascending pitch (-45 deg for ascending slopes).
void emit_track_segment(
    float yaw_deg,
    float pitch_deg,
    float z_min16,
    float z_max16,
    float y_offset16,
    const std::string& rail_tex,
    const std::string& tie_tex,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    const std::array<std::uint8_t, 4> white{255, 255, 255, 255};
    const auto rail_faces = uniform_faces(rail_tex);
    const auto tie_faces = uniform_faces(tie_tex);

    // For sloped tracks (pitch != 0), center vertical elevation around y=8 so a -45 deg X rotation
    // seamlessly bridges from (y=0, z=0) up to (y=16, z=16).
    const float y_base = (std::fabs(pitch_deg) > 1e-4f) ? (8.0f + y_offset16) : y_offset16;
    const float tie_y0 = y_base;
    const float tie_y1 = y_base + 2.1f;
    const float rail_y0 = y_base + 2.1f;
    const float rail_y1 = y_base + 5.4f;

    // Two wide wooden sleepers/ties matching Create's 3-block gauge [-14..+30]
    const float z_span = z_max16 - z_min16;
    const float t1_lo = z_min16 + z_span * 0.14f;
    const float t1_hi = t1_lo + 3.6f;
    const float t2_hi = z_max16 - z_span * 0.14f;
    const float t2_lo = t2_hi - 3.6f;

    emit_rotated_box(
        {-14.0f * kInv16, tie_y0 * kInv16, t1_lo * kInv16},
        {30.0f * kInv16,  tie_y1 * kInv16, t1_hi * kInv16},
        yaw_deg, pitch_deg, tie_faces, white, std::nullopt, base, out);
    emit_rotated_box(
        {-14.0f * kInv16, tie_y0 * kInv16, t2_lo * kInv16},
        {30.0f * kInv16,  tie_y1 * kInv16, t2_hi * kInv16},
        yaw_deg, pitch_deg, tie_faces, white, std::nullopt, base, out);

    // Twin steel rails sitting atop the sleepers at Create's exact rail gauge [-9.5..-5.5] & [21.5..25.5]
    emit_rotated_box(
        {-9.5f * kInv16, rail_y0 * kInv16, z_min16 * kInv16},
        {-5.5f * kInv16, rail_y1 * kInv16, z_max16 * kInv16},
        yaw_deg, pitch_deg, rail_faces, white, std::nullopt, base, out);
    emit_rotated_box(
        {21.5f * kInv16, rail_y0 * kInv16, z_min16 * kInv16},
        {25.5f * kInv16, rail_y1 * kInv16, z_max16 * kInv16},
        yaw_deg, pitch_deg, rail_faces, white, std::nullopt, base, out);
}

bool is_fluid_pipe_connectable_neighbor(
    const ModCodecContext& ctx,
    std::int32_t x,
    std::int32_t y,
    std::int32_t z) {
    if (ctx.block_interner == nullptr) {
        return false;
    }
    const auto sid = ctx.get_block(x, y, z);
    if (sid == world::kAirStateId || sid >= ctx.block_interner->size()) {
        return false;
    }
    const std::string_view nid = ctx.block_interner->get(sid).id;
    return nid == "create:fluid_pipe" ||
           nid == "create:glass_fluid_pipe" ||
           nid == "create:encased_fluid_pipe" ||
           nid == "create:mechanical_pump" ||
           nid == "create:smart_fluid_pipe" ||
           nid == "create:fluid_valve" ||
           nid == "create:fluid_tank" ||
           nid == "create:creative_fluid_tank" ||
           nid == "create:hose_pulley" ||
           nid == "create:spout" ||
           nid == "create:item_drain" ||
           nid == "create:steam_engine";
}

std::optional<world::BlockState> extract_copycat_material(const world::RawBlockEntity* be) {
    if (be == nullptr || be->raw_nbt.empty()) {
        return std::nullopt;
    }
    auto parsed = nbt::parse_nbt_raw(be->raw_nbt);
    if (!parsed.ok()) return std::nullopt;
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) return std::nullopt;

    const nbt::NbtCompound* mat = root->get_compound("Material");
    if (mat == nullptr) mat = root->get_compound("material");
    if (mat == nullptr) return std::nullopt;

    const std::string* name = mat->get_string("Name");
    if (name == nullptr || name->empty()) return std::nullopt;
    world::BlockState bs{};
    bs.id = *name;
    if (bs.id.find(':') == std::string::npos) {
        bs.id.insert(0, "minecraft:");
    }
    if (bs.id == "minecraft:air" || bs.id == "create:copycat_base") {
        return std::nullopt;
    }
    if (const auto* props = mat->get_compound("Properties")) {
        for (const auto& [k, v] : props->entries) {
            if (const auto* s = v.as_string()) {
                bs.properties[k] = *s;
            }
        }
    }
    return bs;
}

bool is_create_mechanical_part(std::string_view block_id) noexcept {
    return block_id == "create:belt" ||
           block_id == "create:shaft" ||
           block_id == "create:cogwheel" ||
           block_id == "create:large_cogwheel" ||
           block_id == "create:water_wheel" ||
           block_id == "create:large_water_wheel" ||
           block_id == "create:crushing_wheel" ||
           block_id == "create:fluid_pipe" ||
           block_id == "create:glass_fluid_pipe" ||
           block_id == "create:mechanical_pump" ||
           block_id == "create:track" ||
           block_id == "create:copycat_panel" ||
           block_id == "create:copycat_step";
}

class CreateCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "create_mechanical"; }
    int priority() const noexcept override { return 92; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (is_create_mechanical_part(block_id)) {
            return true;
        }
        if (block_id.starts_with("copycats:")) {
            return block_entity != nullptr && !block_entity->raw_nbt.empty() &&
                   appearance != nullptr && !appearance->parts.empty();
        }
        return false;
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (is_create_mechanical_part(block_id) || block_id.starts_with("copycats:")) {
            // Mechanical parts are non-full; copycats:* may hold translucent/cutout NBT Material.
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.state == nullptr) {
            return false;
        }
        const std::string_view bid = ctx.state->id;
        constexpr std::array<std::uint8_t, 4> kWhite{255, 255, 255, 255};

        // 1. Create Kinetic Shaft (`create:shaft`)
        if (bid == "create:shaft") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const std::string side_tex = pick_existing_tex(ctx, "create:block/axis", "minecraft:block/andesite");
            const std::string top_tex = pick_existing_tex(ctx, "create:block/axis_top", side_tex);
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(side_tex, top_tex), kWhite, std::nullopt, ctx.local_base, out);
            return true;
        }

        // 2. Create Small Cogwheel (`create:cogwheel`)
        if (bid == "create:cogwheel") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const std::string shaft_side = pick_existing_tex3(ctx, "create:block/cogwheel_axis", "create:block/axis", "minecraft:block/andesite");
            const std::string shaft_top = pick_existing_tex(ctx, "create:block/axis_top", shaft_side);
            const std::string cog_tex = pick_existing_tex(ctx, "create:block/cogwheel", "minecraft:block/spruce_planks");
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };

            // Central kinetic shaft
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(shaft_side, shaft_top), kWhite, std::nullopt, ctx.local_base, out);
            // Wooden gear hub disc (8-segment prism)
            emit_canonical_prism(
                6.0f, 10.0f, 6.0f, 8, orient,
                cog_tex, cog_tex, kWhite, std::nullopt, ctx.local_base, out);
            // 8 radial gear teeth spaced every 45 deg (protruding cleanly to radius 9.2/16)
            const auto tooth_faces = uniform_faces(cog_tex);
            for (int i = 0; i < 8; ++i) {
                emit_canonical_box(
                    {6.75f, 6.5f, 13.0f}, {9.25f, 9.5f, 17.2f},
                    static_cast<float>(i) * 45.0f, orient,
                    tooth_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 3. Create Large Cogwheel (`create:large_cogwheel`)
        if (bid == "create:large_cogwheel") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const std::string shaft_side = pick_existing_tex3(ctx, "create:block/cogwheel_axis", "create:block/axis", "minecraft:block/andesite");
            const std::string shaft_top = pick_existing_tex(ctx, "create:block/axis_top", shaft_side);
            const std::string gear_tex = pick_existing_tex3(ctx, "create:block/large_cogwheel", "create:block/cogwheel", "minecraft:block/spruce_planks");
            const std::string hub_tex = pick_existing_tex(ctx, "create:block/andesite_casing", shaft_side);
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };

            // Central kinetic shaft + raised metallic hub collar
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(shaft_side, shaft_top), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_prism(
                5.5f, 10.5f, 4.2f, 8, orient,
                hub_tex, hub_tex, kWhite, std::nullopt, ctx.local_base, out);
            // Large 12-segment wooden gear disc (radius 11.5/16)
            emit_canonical_prism(
                6.0f, 10.0f, 11.5f, 12, orient,
                gear_tex, gear_tex, kWhite, std::nullopt, ctx.local_base, out);
            // 12 radial gear teeth spaced every 30 deg extending out to radius 14.5/16
            const auto tooth_faces = uniform_faces(gear_tex);
            for (int i = 0; i < 12; ++i) {
                emit_canonical_box(
                    {6.7f, 6.5f, 18.8f}, {9.3f, 9.5f, 22.5f},
                    static_cast<float>(i) * 30.0f, orient,
                    tooth_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 4. Create Water Wheel (`create:water_wheel` — JSON has only small hub; wheel is BER!)
        if (bid == "create:water_wheel") {
            const std::string_view facing = has_prop(*ctx.state, "facing")
                ? get_prop(*ctx.state, "facing", "north")
                : (get_prop(*ctx.state, "axis", "z") == "x" ? "east"
                   : (get_prop(*ctx.state, "axis", "z") == "y" ? "up" : "north"));
            const std::string shaft_side = pick_existing_tex(ctx, "create:block/axis", "minecraft:block/andesite");
            const std::string shaft_top = pick_existing_tex(ctx, "create:block/axis_top", shaft_side);
            const std::string metal_tex = pick_existing_tex3(ctx, "create:block/waterwheel_metal", "create:block/gearbox", shaft_side);
            const std::string plank_tex = pick_existing_tex(ctx, "minecraft:block/oak_planks", "create:block/cogwheel");
            const std::string log_tex = pick_existing_tex(ctx, "minecraft:block/oak_log", plank_tex);
            auto orient = [facing](detail::Vec3 p) noexcept { return orient_from_up_facing(p, facing); };

            // Central shaft + metal hub collar
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(shaft_side, shaft_top), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_prism(
                3.0f, 13.0f, 5.2f, 8, orient,
                metal_tex, metal_tex, kWhite, std::nullopt, ctx.local_base, out);

            // 4 diametral wooden cross spokes + 8 rim chord beams + 8 radial water paddles
            const auto log_faces = uniform_faces(log_tex);
            const auto plank_faces = uniform_faces(plank_tex);
            for (int i = 0; i < 4; ++i) {
                emit_canonical_box(
                    {7.0f, 5.5f, -3.5f}, {9.0f, 10.5f, 19.5f},
                    static_cast<float>(i) * 45.0f, orient,
                    log_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            for (int i = 0; i < 8; ++i) {
                const float deg = static_cast<float>(i) * 45.0f;
                // Dual outer wooden rim bands (front & back rings)
                emit_canonical_box(
                    {3.2f, 1.0f, 18.2f}, {12.8f, 3.2f, 20.6f},
                    deg, orient, log_faces, kWhite, std::nullopt, ctx.local_base, out);
                emit_canonical_box(
                    {3.2f, 12.8f, 18.2f}, {12.8f, 15.0f, 20.6f},
                    deg, orient, log_faces, kWhite, std::nullopt, ctx.local_base, out);
                // Wide water scoop paddle spanning [1.5..14.5] along wheel axis
                emit_canonical_box(
                    {6.8f, 1.5f, 18.0f}, {9.2f, 14.5f, 24.0f},
                    deg, orient, plank_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 5. Create Large Water Wheel (`create:large_water_wheel` — 3-block diameter mill wheel)
        if (bid == "create:large_water_wheel") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const bool is_ext = (get_prop(*ctx.state, "extension", "false") == "true");
            const std::string shaft_side = pick_existing_tex(ctx, "create:block/axis", "minecraft:block/andesite");
            const std::string shaft_top = pick_existing_tex(ctx, "create:block/axis_top", shaft_side);
            const std::string metal_tex = pick_existing_tex3(ctx, "create:block/waterwheel_metal", "create:block/andesite_casing", shaft_side);
            const std::string plank_tex = pick_existing_tex(ctx, "minecraft:block/oak_planks", "create:block/large_cogwheel");
            const std::string log_tex = pick_existing_tex(ctx, "minecraft:block/oak_log", plank_tex);
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };

            // Central shaft + heavy 12-segment metal hub
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(shaft_side, shaft_top), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_prism(
                1.5f, 14.5f, 6.8f, 12, orient,
                metal_tex, metal_tex, kWhite, std::nullopt, ctx.local_base, out);

            const auto log_faces = uniform_faces(log_tex);
            const auto plank_faces = uniform_faces(plank_tex);
            const float pad_y0 = is_ext ? 1.0f : 0.5f;
            const float pad_y1 = is_ext ? 15.0f : 15.5f;

            // 4 diametral heavy timber spokes spanning from hub out to rim (r = 21/16)
            for (int i = 0; i < 4; ++i) {
                emit_canonical_box(
                    {6.5f, 5.0f, -12.5f}, {9.5f, 11.0f, 28.5f},
                    static_cast<float>(i) * 45.0f, orient,
                    log_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            // 12-segment outer timber rim ring + 12 wide mill paddles (full 3-block diameter: r = 24/16)
            for (int i = 0; i < 12; ++i) {
                const float deg = static_cast<float>(i) * 30.0f;
                emit_canonical_box(
                    {2.4f, 1.0f, 26.2f}, {13.6f, 3.6f, 29.2f},
                    deg, orient, log_faces, kWhite, std::nullopt, ctx.local_base, out);
                emit_canonical_box(
                    {2.4f, 12.4f, 26.2f}, {13.6f, 15.0f, 29.2f},
                    deg, orient, log_faces, kWhite, std::nullopt, ctx.local_base, out);
                emit_canonical_box(
                    {6.6f, pad_y0, 26.0f}, {9.4f, pad_y1, 32.0f},
                    deg, orient, plank_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 6. Create Crushing Wheel (`create:crushing_wheel` — 3-block diameter industrial grinder)
        if (bid == "create:crushing_wheel") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const std::string shaft_side = pick_existing_tex(ctx, "create:block/axis", "minecraft:block/andesite");
            const std::string shaft_top = pick_existing_tex(ctx, "create:block/axis_top", shaft_side);
            const std::string plates_tex = pick_existing_tex3(
                ctx, "create:block/crushing_wheel_plates", "create:block/palettes/stone_types/cut/andesite_cut", "minecraft:block/andesite");
            const std::string insert_tex = pick_existing_tex3(
                ctx, "create:block/crushing_wheel_insert", "minecraft:block/spruce_log_top", plates_tex);
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };

            // Central kinetic shaft
            emit_canonical_box(
                {6.0f, 0.0f, 6.0f}, {10.0f, 16.0f, 10.0f}, 0.0f, orient,
                capped_y_faces(shaft_side, shaft_top), kWhite, std::nullopt, ctx.local_base, out);
            // Thick inner insert hub + heavy outer stone grinding drum (12-segment prisms)
            emit_canonical_prism(
                1.0f, 15.0f, 12.5f, 12, orient,
                insert_tex, insert_tex, kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_prism(
                1.5f, 14.5f, 20.5f, 12, orient,
                plates_tex, insert_tex, kWhite, std::nullopt, ctx.local_base, out);
            // 12 industrial crushing blade ridges protruding to radius 24/16 (3-block diameter)
            const auto blade_faces = uniform_faces(plates_tex);
            for (int i = 0; i < 12; ++i) {
                emit_canonical_box(
                    {6.2f, 1.8f, 27.5f}, {9.8f, 14.2f, 32.0f},
                    static_cast<float>(i) * 30.0f, orient,
                    blade_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 7. Create Copper Fluid Pipe (`create:fluid_pipe`)
        if (bid == "create:fluid_pipe") {
            const std::string pipe_tex = pick_existing_tex3(ctx, "create:block/pipes", "create:block/copper_casing", "minecraft:block/copper_block");
            const std::string rim_tex = pick_existing_tex3(ctx, "create:block/copper_casing", "create:block/pipes", "minecraft:block/copper_block");
            const auto pipe_faces = uniform_faces(pipe_tex);
            const auto rim_faces = uniform_faces(rim_tex);
            auto identity = [](detail::Vec3 p) noexcept { return p; };

            const bool any_dir_prop =
                has_prop(*ctx.state, "north") || has_prop(*ctx.state, "south") ||
                has_prop(*ctx.state, "east")  || has_prop(*ctx.state, "west")  ||
                has_prop(*ctx.state, "up")    || has_prop(*ctx.state, "down");

            bool cn = false, cs = false, cw = false, ce = false, cu = false, cd = false;
            if (any_dir_prop) {
                cn = (get_prop(*ctx.state, "north", "false") == "true");
                cs = (get_prop(*ctx.state, "south", "false") == "true");
                cw = (get_prop(*ctx.state, "west",  "false") == "true");
                ce = (get_prop(*ctx.state, "east",  "false") == "true");
                cu = (get_prop(*ctx.state, "up",    "false") == "true");
                cd = (get_prop(*ctx.state, "down",  "false") == "true");
            } else {
                cn = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y, ctx.pos.z - 1);
                cs = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y, ctx.pos.z + 1);
                cw = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x - 1, ctx.pos.y, ctx.pos.z);
                ce = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x + 1, ctx.pos.y, ctx.pos.z);
                cu = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y + 1, ctx.pos.z);
                cd = is_fluid_pipe_connectable_neighbor(ctx, ctx.pos.x, ctx.pos.y - 1, ctx.pos.z);
            }

            const bool straight_x = (cw && ce && !cn && !cs && !cu && !cd);
            const bool straight_y = (cu && cd && !cn && !cs && !cw && !ce);
            const bool straight_z = (cn && cs && !cw && !ce && !cu && !cd);

            if (straight_x || straight_y || straight_z) {
                const std::string_view ax = straight_x ? "x" : (straight_z ? "z" : "y");
                auto orient = [ax](detail::Vec3 p) noexcept { return orient_from_y_axis(p, ax); };
                // Trim inner pipe body cleanly between collars [2..14] to eliminate coplanar end-cap Z-fighting
                emit_canonical_box(
                    {4.0f, 2.0f, 4.0f}, {12.0f, 14.0f, 12.0f}, 0.0f, orient,
                    pipe_faces, kWhite, std::nullopt, ctx.local_base, out);
                emit_canonical_box(
                    {3.0f, 0.0f, 3.0f}, {13.0f, 2.0f, 13.0f}, 0.0f, orient,
                    rim_faces, kWhite, std::nullopt, ctx.local_base, out);
                emit_canonical_box(
                    {3.0f, 14.0f, 3.0f}, {13.0f, 16.0f, 13.0f}, 0.0f, orient,
                    rim_faces, kWhite, std::nullopt, ctx.local_base, out);
            } else {
                // Central junction sphere/hub + flanged arms toward every connected direction
                emit_canonical_box(
                    {3.5f, 3.5f, 3.5f}, {12.5f, 12.5f, 12.5f}, 0.0f, identity,
                    rim_faces, kWhite, std::nullopt, ctx.local_base, out);
                auto emit_arm = [&](std::string_view dir_facing) {
                    auto orient = [dir_facing](detail::Vec3 p) noexcept { return orient_from_up_facing(p, dir_facing); };
                    emit_canonical_box(
                        {4.0f, 12.5f, 4.0f}, {12.0f, 14.2f, 12.0f}, 0.0f, orient,
                        pipe_faces, kWhite, std::nullopt, ctx.local_base, out);
                    emit_canonical_box(
                        {3.0f, 14.2f, 3.0f}, {13.0f, 16.0f, 13.0f}, 0.0f, orient,
                        rim_faces, kWhite, std::nullopt, ctx.local_base, out);
                };
                if (cn) emit_arm("north");
                if (cs) emit_arm("south");
                if (cw) emit_arm("west");
                if (ce) emit_arm("east");
                if (cu) emit_arm("up");
                if (cd) emit_arm("down");
            }
            return true;
        }

        // 8. Create Glass Fluid Pipe (`create:glass_fluid_pipe`)
        if (bid == "create:glass_fluid_pipe") {
            const std::string_view axis = get_prop(*ctx.state, "axis", "y");
            const std::string glass_tex = pick_existing_tex(ctx, "create:block/glass_fluid_pipe", "minecraft:block/glass");
            const std::string rim_tex = pick_existing_tex3(ctx, "create:block/pipes", "create:block/copper_casing", "minecraft:block/copper_block");
            auto orient = [axis](detail::Vec3 p) noexcept { return orient_from_y_axis(p, axis); };

            // Copper end collars + central glass pipe window
            emit_canonical_box(
                {3.0f, 0.0f, 3.0f}, {13.0f, 2.5f, 13.0f}, 0.0f, orient,
                uniform_faces(rim_tex), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_box(
                {3.0f, 13.5f, 3.0f}, {13.0f, 16.0f, 13.0f}, 0.0f, orient,
                uniform_faces(rim_tex), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_box(
                {4.0f, 2.5f, 4.0f}, {12.0f, 13.5f, 12.0f}, 0.0f, orient,
                uniform_faces(glass_tex), kWhite, std::nullopt, ctx.local_base, out);
            return true;
        }

        // 9. Create Mechanical Pump (`create:mechanical_pump` — pipe + directional collar + BER cog!)
        if (bid == "create:mechanical_pump") {
            const std::string_view facing = get_prop(*ctx.state, "facing", "north");
            const std::string pump_tex = pick_existing_tex3(ctx, "create:block/pump", "create:block/pipes", "minecraft:block/copper_block");
            const std::string pipe_tex = pick_existing_tex(ctx, "create:block/pipes", pump_tex);
            const std::string cog_tex = pick_existing_tex3(ctx, "create:block/cogwheel", "create:block/pump", "minecraft:block/spruce_planks");
            auto orient = [facing](detail::Vec3 p) noexcept { return orient_from_up_facing(p, facing); };

            // Core pipe body (trimmed cleanly between flanges [3..13]) + heavy intake/output flanges
            emit_canonical_box(
                {4.0f, 3.0f, 4.0f}, {12.0f, 13.0f, 12.0f}, 0.0f, orient,
                uniform_faces(pipe_tex), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_box(
                {2.5f, 0.0f, 2.5f}, {13.5f, 3.0f, 13.5f}, 0.0f, orient,
                uniform_faces(pump_tex), kWhite, std::nullopt, ctx.local_base, out);
            emit_canonical_box(
                {2.5f, 13.0f, 2.5f}, {13.5f, 16.0f, 13.5f}, 0.0f, orient,
                uniform_faces(pump_tex), kWhite, std::nullopt, ctx.local_base, out);
            // Directional flow indicator collar toward the output (+facing) end
            emit_canonical_box(
                {3.2f, 10.5f, 3.2f}, {12.8f, 12.5f, 12.8f}, 0.0f, orient,
                uniform_faces(pump_tex), kWhite, std::nullopt, ctx.local_base, out);
            // BER-rendered central rotating cogwheel collar + 8 gear teeth
            emit_canonical_prism(
                5.5f, 10.5f, 6.2f, 8, orient,
                cog_tex, cog_tex, kWhite, std::nullopt, ctx.local_base, out);
            const auto tooth_faces = uniform_faces(cog_tex);
            for (int i = 0; i < 8; ++i) {
                emit_canonical_box(
                    {6.75f, 6.2f, 13.2f}, {9.25f, 9.8f, 17.0f},
                    static_cast<float>(i) * 45.0f, orient,
                    tooth_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 10. Create Train Track (`create:track` — standard 3-block gauge, slopes, diagonals, crossings & turns)
        if (bid == "create:track") {
            const std::string_view shape = get_prop(*ctx.state, "shape", "zo");
            const std::string rail_tex = pick_existing_tex(ctx, "create:block/standard_track", "minecraft:block/iron_block");
            const std::string cross_tex = pick_existing_tex(ctx, "create:block/standard_track_crossing", rail_tex);
            const std::string portal_tex = pick_existing_tex(ctx, "create:block/portal_track", rail_tex);
            const std::string tie_tex = pick_existing_tex3(
                ctx,
                "create:block/palettes/stone_types/polished/andesite_cut_polished",
                "create:block/standard_track_mip",
                "minecraft:block/spruce_planks");

            constexpr float kDiagLo = -3.3f;
            constexpr float kDiagHi = 19.3f;

            if (shape == "xo") {
                emit_track_segment(90.0f, 0.0f, 0.0f, 16.0f, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_o") {
                emit_track_segment(0.0f, 0.0f, 0.0f, 16.0f, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(90.0f, 0.0f, 0.0f, 16.0f, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "pd") {
                emit_track_segment(45.0f, 0.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "nd") {
                emit_track_segment(-45.0f, 0.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_d") {
                emit_track_segment(45.0f, 0.0f, kDiagLo, kDiagHi, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(-45.0f, 0.0f, kDiagLo, kDiagHi, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_pdx") {
                emit_track_segment(90.0f, 0.0f, 0.0f, 16.0f, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(45.0f, 0.0f, kDiagLo, kDiagHi, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_pdz") {
                emit_track_segment(0.0f, 0.0f, 0.0f, 16.0f, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(45.0f, 0.0f, kDiagLo, kDiagHi, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_ndx") {
                emit_track_segment(90.0f, 0.0f, 0.0f, 16.0f, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(-45.0f, 0.0f, kDiagLo, kDiagHi, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "cr_ndz") {
                emit_track_segment(0.0f, 0.0f, 0.0f, 16.0f, 0.0f, cross_tex, tie_tex, ctx.local_base, out);
                emit_track_segment(-45.0f, 0.0f, kDiagLo, kDiagHi, 0.04f, cross_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "as") {
                emit_track_segment(0.0f, -45.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "aw") {
                emit_track_segment(90.0f, -45.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "an") {
                emit_track_segment(180.0f, -45.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "ae") {
                emit_track_segment(270.0f, -45.0f, kDiagLo, kDiagHi, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "ts") {
                emit_track_segment(0.0f, 0.0f, 0.0f, 16.0f, 0.0f, portal_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "tw") {
                emit_track_segment(90.0f, 0.0f, 0.0f, 16.0f, 0.0f, portal_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "tn") {
                emit_track_segment(180.0f, 0.0f, 0.0f, 16.0f, 0.0f, portal_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "te") {
                emit_track_segment(270.0f, 0.0f, 0.0f, 16.0f, 0.0f, portal_tex, tie_tex, ctx.local_base, out);
            } else if (shape == "none") {
                // Curved Bezier junction anchor: emit compact central tie pad so no missing-cube appears
                emit_rotated_box(
                    {2.0f * kInv16, 0.0f, 2.0f * kInv16},
                    {14.0f * kInv16, 2.0f * kInv16, 14.0f * kInv16},
                    0.0f, 0.0f, uniform_faces(tie_tex), kWhite, std::nullopt, ctx.local_base, out);
            } else {
                // Default "zo" (North-South straight track)
                emit_track_segment(0.0f, 0.0f, 0.0f, 16.0f, 0.0f, rail_tex, tie_tex, ctx.local_base, out);
            }
            return true;
        }

        // 11. Create Conveyor Belt (`create:belt` — JSON model is empty particle-only!)
        if (bid == "create:belt") {
            const std::string_view facing = get_prop(*ctx.state, "facing", "north");
            const std::string_view slope  = get_prop(*ctx.state, "slope", "horizontal");
            const std::string_view part   = get_prop(*ctx.state, "part", "middle");
            const bool has_casing = (get_prop(*ctx.state, "casing", "false") == "true");

            const std::string belt_tex = pick_existing_tex(ctx, "create:block/belt", "create:block/belt_offset");
            const std::string shaft_tex = pick_existing_tex(ctx, "create:block/axis", belt_tex);
            std::string casing_tex = pick_existing_tex(ctx, "create:block/andesite_casing", "minecraft:block/andesite");
            if (ctx.block_entity != nullptr && !ctx.block_entity->raw_nbt.empty()) {
                if (auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt); parsed.ok()) {
                    if (const auto* r = parsed.value().tag.as_compound()) {
                        if (const auto* cs = r->get_string("Casing");
                            cs != nullptr && (*cs == "BRASS" || *cs == "brass")) {
                            casing_tex = pick_existing_tex(ctx, "create:block/brass_casing", casing_tex);
                        }
                    }
                }
            }

            const auto belt_faces = uniform_faces(belt_tex);
            const auto shaft_faces = uniform_faces(shaft_tex);
            const auto casing_faces = uniform_faces(casing_tex);
            const float yaw = static_cast<float>(facing_yaw_cw_deg(facing));

            if (slope == "vertical") {
                emit_rotated_box(
                    {1.0f * kInv16, 0.0f, 3.0f * kInv16},
                    {15.0f * kInv16, 1.0f, 13.0f * kInv16},
                    yaw, 0.0f, belt_faces, kWhite, std::nullopt, ctx.local_base, out);
            } else if (slope == "sideways") {
                emit_rotated_box(
                    {3.0f * kInv16, 1.0f * kInv16, 0.0f},
                    {13.0f * kInv16, 15.0f * kInv16, 1.0f},
                    yaw, 0.0f, belt_faces, kWhite, std::nullopt, ctx.local_base, out);
            } else if (slope == "upward" || slope == "downward") {
                const float pitch = (slope == "upward") ? -45.0f : 45.0f;
                emit_rotated_box(
                    {1.0f * kInv16, 3.0f * kInv16, -3.5f * kInv16},
                    {15.0f * kInv16, 13.0f * kInv16, 19.5f * kInv16},
                    yaw, pitch, belt_faces, kWhite, std::nullopt, ctx.local_base, out);
            } else {
                const float z0 = (part == "start") ? (2.0f * kInv16) : 0.0f;
                const float z1 = (part == "end")   ? (14.0f * kInv16) : 1.0f;
                emit_rotated_box(
                    {1.0f * kInv16, 3.0f * kInv16, z0},
                    {15.0f * kInv16, 13.0f * kInv16, z1},
                    yaw, 0.0f, belt_faces, kWhite, std::nullopt, ctx.local_base, out);
            }

            if (part == "start" || part == "end" || part == "pulley") {
                emit_rotated_box(
                    {0.0f, 6.0f * kInv16, 6.0f * kInv16},
                    {1.0f, 10.0f * kInv16, 10.0f * kInv16},
                    yaw, 0.0f, shaft_faces, kWhite, std::nullopt, ctx.local_base, out);
            }

            if (has_casing) {
                emit_rotated_box(
                    {0.0f, 0.0f, 0.0f},
                    {1.0f, 10.0f * kInv16, 1.0f},
                    yaw, 0.0f, casing_faces, kWhite, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 12. Create Copycat Panel & Step (`create:copycat_panel` / `create:copycat_step` — blockstate points to air!)
        if (bid == "create:copycat_panel" || bid == "create:copycat_step") {
            const auto mat_opt = extract_copycat_material(ctx.block_entity);
            std::array<std::string, 6> faces{};
            std::array<std::array<std::uint8_t, 4>, 6> face_colors{kWhite, kWhite, kWhite, kWhite, kWhite, kWhite};
            std::optional<assets::AlphaClass> alpha_ov;

            if (mat_opt.has_value()) {
                const auto resolved = detail::resolve_material_faces(ctx, *mat_opt);
                faces = resolved.face_textures;
                alpha_ov = resolved.alpha_override;
                for (int di = 0; di < 6; ++di) {
                    const auto u = static_cast<std::size_t>(di);
                    face_colors[u] = detail::resolve_face_color(
                        ctx, *mat_opt, faces[u], resolved.tint_kind, resolved.face_tint_index[u]);
                }
            } else {
                const std::string base = pick_existing_tex(ctx, "create:block/copycat_base", "minecraft:block/iron_block");
                faces = uniform_faces(base);
            }

            const std::string_view facing = get_prop(*ctx.state, "facing", "north");
            if (bid == "create:copycat_panel") {
                constexpr float t = 3.0f * kInv16;
                detail::Vec3 lo{0.0f, 0.0f, 0.0f};
                detail::Vec3 hi{1.0f, 1.0f, 1.0f};
                if (facing == "north")      { lo = {0.0f, 0.0f, 1.0f - t}; hi = {1.0f, 1.0f, 1.0f}; }
                else if (facing == "south") { lo = {0.0f, 0.0f, 0.0f};     hi = {1.0f, 1.0f, t}; }
                else if (facing == "west")  { lo = {1.0f - t, 0.0f, 0.0f}; hi = {1.0f, 1.0f, 1.0f}; }
                else if (facing == "east")  { lo = {0.0f, 0.0f, 0.0f};     hi = {t, 1.0f, 1.0f}; }
                else if (facing == "up")    { lo = {0.0f, 0.0f, 0.0f};     hi = {1.0f, t, 1.0f}; }
                else if (facing == "down")  { lo = {0.0f, 1.0f - t, 0.0f}; hi = {1.0f, 1.0f, 1.0f}; }
                emit_rotated_box_per_face_color(lo, hi, 0.0f, 0.0f, faces, face_colors, alpha_ov, ctx.local_base, out);
                return true;
            }

            const bool is_top = (get_prop(*ctx.state, "half", "bottom") == "top");
            const float y0 = is_top ? 0.5f : 0.0f;
            const float y1 = is_top ? 1.0f : 0.5f;
            const float yaw = static_cast<float>(facing_yaw_cw_deg(facing));
            emit_rotated_box_per_face_color(
                {0.0f, y0, 0.0f},
                {1.0f, y1, 0.5f},
                yaw, 0.0f, faces, face_colors, alpha_ov, ctx.local_base, out);
            return true;
        }

        // 13. Create: Copycats+ (`copycats:*`) re-texturing when BlockEntity carries `Material`
        if (bid.starts_with("copycats:") && ctx.appearance != nullptr && !ctx.appearance->parts.empty()) {
            const auto mat_opt = extract_copycat_material(ctx.block_entity);
            if (!mat_opt.has_value()) {
                return false;
            }
            const auto resolved = detail::resolve_material_faces(ctx, *mat_opt);
            bool emitted = false;
            for (const auto& part : ctx.appearance->parts) {
                if (!part.model) continue;
                for (const auto& elem : part.model->elements) {
                    const detail::Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                    const detail::Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};
                    for (int di = 0; di < 6; ++di) {
                        const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                        if (!fopt.has_value()) continue;
                        const auto base_dir = static_cast<assets::Direction>(di);
                        if (!detail::box_face_is_non_degenerate(lo, hi, base_dir)) continue;

                        auto corners = detail::build_box_face_corners(lo, hi, base_dir);
                        if (elem.rotation.has_value()) {
                            const auto& erot = *elem.rotation;
                            const detail::Vec3 orig{
                                erot.origin[0] * kInv16, erot.origin[1] * kInv16, erot.origin[2] * kInv16};
                            for (auto& p : corners) {
                                if (erot.is_euler) {
                                    p = detail::rotate_around_axis_deg(p, orig, 'x', erot.euler_deg[0], erot.rescale);
                                    p = detail::rotate_around_axis_deg(p, orig, 'y', erot.euler_deg[1], erot.rescale);
                                    p = detail::rotate_around_axis_deg(p, orig, 'z', erot.euler_deg[2], erot.rescale);
                                } else {
                                    p = detail::rotate_around_axis_deg(p, orig, erot.axis, erot.angle, erot.rescale);
                                }
                            }
                        }
                        for (auto& p : corners) {
                            p = detail::rotate_variant_point(p, part.rot_x, part.rot_y, part.rot_z);
                            p[0] += ctx.local_base[0];
                            p[1] += ctx.local_base[1];
                            p[2] += ctx.local_base[2];
                        }
                        const auto normal = detail::compute_quad_normal(corners);
                        const int world_di = detail::dominant_world_direction(normal, di);
                        auto uvs = detail::build_model_face_uvs(fopt->uv, fopt->rotation);
                        if (part.uvlock && (part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0)) {
                            detail::apply_uvlock_to_face_uvs(uvs, base_dir, part.rot_x, part.rot_y, part.rot_z);
                        }
                        ModQuad q{};
                        q.texture_id = resolved.face_textures[static_cast<std::size_t>(world_di)];
                        q.alpha_override = resolved.alpha_override;
                        q.corners = corners;
                        q.normal = normal;
                        q.uvs = uvs;
                        q.color = detail::resolve_face_color(
                            ctx, *mat_opt, q.texture_id, resolved.tint_kind, resolved.face_tint_index[static_cast<std::size_t>(world_di)]);
                        q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));
                        out.emit_quad(q);
                        emitted = true;
                    }
                }
            }
            return emitted;
        }

        return false;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_create_codec() {
    return std::make_unique<CreateCodec>();
}

} // namespace mmep::mod_codecs
