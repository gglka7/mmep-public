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

namespace mmep::mod_codecs {
namespace {

std::string_view get_prop(const world::BlockState& st, std::string_view key, std::string_view fallback) noexcept {
    auto it = st.properties.find(std::string(key));
    return (it != st.properties.end()) ? std::string_view(it->second) : fallback;
}

int facing_yaw_cw_deg(std::string_view facing) noexcept {
    if (facing == "south") return 0;
    if (facing == "west")  return 90;
    if (facing == "north") return 180;
    if (facing == "east")  return 270;
    return 0;
}

void emit_rotated_box(
    const detail::Vec3& lo,
    const detail::Vec3& hi,
    int yaw_deg,
    int pitch_deg,
    const std::array<std::string, 6>& face_tex,
    const std::array<std::uint8_t, 4>& color,
    std::optional<assets::AlphaClass> alpha_ov,
    const std::array<float, 3>& base,
    ModQuadEmitter& out) {
    constexpr detail::Vec3 kCenter = {0.5f, 0.5f, 0.5f};
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        auto corners = detail::build_box_face_corners(lo, hi, dir);
        for (auto& p : corners) {
            if (pitch_deg != 0) {
                p = detail::rotate_around_axis_deg(p, kCenter, 'x', static_cast<float>(pitch_deg));
            }
            if (yaw_deg != 0) {
                p = detail::rotate_around_axis_deg(p, kCenter, 'y', -static_cast<float>(yaw_deg));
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
        q.color = color;
        q.emissive = 0;
        out.emit_quad(q);
    }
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

std::string pick_existing_tex(const ModCodecContext& ctx, std::string_view preferred, std::string_view fallback) {
    if (ctx.textures != nullptr && ctx.textures->load_texture(preferred).ok()) {
        return std::string(preferred);
    }
    if (ctx.textures != nullptr && ctx.textures->load_texture(fallback).ok()) {
        return std::string(fallback);
    }
    return "mmep:solid_fallback";
}

class CreateCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "create_mechanical"; }
    int priority() const noexcept override { return 92; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        return block_id == "create:belt" ||
               block_id == "create:copycat_panel" ||
               block_id == "create:copycat_step" ||
               block_id.starts_with("copycats:");
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id == "create:belt" ||
            block_id == "create:copycat_panel" ||
            block_id == "create:copycat_step") {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.state == nullptr) {
            return false;
        }
        const std::string_view bid = ctx.state->id;

        // 1. Create Conveyor Belt (`create:belt` — JSON model is empty particle-only!)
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

            const std::array<std::string, 6> belt_faces{belt_tex, belt_tex, belt_tex, belt_tex, belt_tex, belt_tex};
            const std::array<std::string, 6> shaft_faces{shaft_tex, shaft_tex, shaft_tex, shaft_tex, shaft_tex, shaft_tex};
            const std::array<std::string, 6> casing_faces{casing_tex, casing_tex, casing_tex, casing_tex, casing_tex, casing_tex};
            const std::array<std::uint8_t, 4> white{255, 255, 255, 255};
            const int yaw = facing_yaw_cw_deg(facing);

            if (slope == "vertical") {
                // Vertical belt column along Y
                emit_rotated_box(
                    {1.0f / 16.0f, 0.0f, 3.0f / 16.0f},
                    {15.0f / 16.0f, 1.0f, 13.0f / 16.0f},
                    yaw, 0, belt_faces, white, std::nullopt, ctx.local_base, out);
            } else if (slope == "sideways") {
                // Sideways belt standing on its edge
                emit_rotated_box(
                    {3.0f / 16.0f, 1.0f / 16.0f, 0.0f},
                    {13.0f / 16.0f, 15.0f / 16.0f, 1.0f},
                    yaw, 0, belt_faces, white, std::nullopt, ctx.local_base, out);
            } else if (slope == "upward" || slope == "downward") {
                // 45-degree diagonal conveyor ramp (elongated along travel Z so diagonal meets neighbors seamlessly)
                const int pitch = (slope == "upward") ? -45 : 45;
                emit_rotated_box(
                    {1.0f / 16.0f, 3.0f / 16.0f, -3.5f / 16.0f},
                    {15.0f / 16.0f, 13.0f / 16.0f, 19.5f / 16.0f},
                    yaw, pitch, belt_faces, white, std::nullopt, ctx.local_base, out);
            } else {
                // Standard horizontal belt slab
                const float z0 = (part == "start") ? (2.0f / 16.0f) : 0.0f;
                const float z1 = (part == "end")   ? (14.0f / 16.0f) : 1.0f;
                emit_rotated_box(
                    {1.0f / 16.0f, 3.0f / 16.0f, z0},
                    {15.0f / 16.0f, 13.0f / 16.0f, z1},
                    yaw, 0, belt_faces, white, std::nullopt, ctx.local_base, out);
            }

            // Pulley shaft rod on start / end / pulley segments
            if (part == "start" || part == "end" || part == "pulley") {
                emit_rotated_box(
                    {0.0f, 6.0f / 16.0f, 6.0f / 16.0f},
                    {1.0f, 10.0f / 16.0f, 10.0f / 16.0f},
                    yaw, 0, shaft_faces, white, std::nullopt, ctx.local_base, out);
            }

            // Encased belt frame when casing=true
            if (has_casing) {
                emit_rotated_box(
                    {0.0f, 0.0f, 0.0f},
                    {1.0f, 10.0f / 16.0f, 1.0f},
                    yaw, 0, casing_faces, white, std::nullopt, ctx.local_base, out);
            }
            return true;
        }

        // 2. Create Copycat Panel & Step (`create:copycat_panel` / `create:copycat_step` — blockstate points to air!)
        if (bid == "create:copycat_panel" || bid == "create:copycat_step") {
            const auto mat_opt = extract_copycat_material(ctx.block_entity);
            std::array<std::string, 6> faces{};
            std::array<std::uint8_t, 4> color{255, 255, 255, 255};
            std::optional<assets::AlphaClass> alpha_ov;

            if (mat_opt.has_value()) {
                const auto resolved = detail::resolve_material_faces(ctx, *mat_opt);
                faces = resolved.face_textures;
                alpha_ov = resolved.alpha_override;
                color = detail::resolve_face_color(
                    ctx, *mat_opt, faces[1], resolved.tint_kind, resolved.face_tint_index[1]);
            } else {
                const std::string base = pick_existing_tex(ctx, "create:block/copycat_base", "minecraft:block/iron_block");
                faces = {base, base, base, base, base, base};
            }

            const std::string_view facing = get_prop(*ctx.state, "facing", "north");
            if (bid == "create:copycat_panel") {
                constexpr float t = 3.0f / 16.0f;
                detail::Vec3 lo{0.0f, 0.0f, 0.0f};
                detail::Vec3 hi{1.0f, 1.0f, 1.0f};
                if (facing == "north")      { lo = {0.0f, 0.0f, 1.0f - t}; hi = {1.0f, 1.0f, 1.0f}; }
                else if (facing == "south") { lo = {0.0f, 0.0f, 0.0f};     hi = {1.0f, 1.0f, t}; }
                else if (facing == "west")  { lo = {1.0f - t, 0.0f, 0.0f}; hi = {1.0f, 1.0f, 1.0f}; }
                else if (facing == "east")  { lo = {0.0f, 0.0f, 0.0f};     hi = {t, 1.0f, 1.0f}; }
                else if (facing == "up")    { lo = {0.0f, 0.0f, 0.0f};     hi = {1.0f, t, 1.0f}; }
                else if (facing == "down")  { lo = {0.0f, 1.0f - t, 0.0f}; hi = {1.0f, 1.0f, 1.0f}; }
                emit_rotated_box(lo, hi, 0, 0, faces, color, alpha_ov, ctx.local_base, out);
                return true;
            }

            // create:copycat_step (8x8x16 bar at bottom or top edge)
            const bool is_top = (get_prop(*ctx.state, "half", "bottom") == "top");
            const float y0 = is_top ? 0.5f : 0.0f;
            const float y1 = is_top ? 1.0f : 0.5f;
            const int yaw = facing_yaw_cw_deg(facing);
            emit_rotated_box(
                {0.0f, y0, 0.0f},
                {1.0f, y1, 0.5f},
                yaw, 0, faces, color, alpha_ov, ctx.local_base, out);
            return true;
        }

        // 3. Create: Copycats+ (`copycats:*`) re-texturing when BlockEntity carries `Material`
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
                    const detail::Vec3 lo{elem.from[0] / 16.0f, elem.from[1] / 16.0f, elem.from[2] / 16.0f};
                    const detail::Vec3 hi{elem.to[0] / 16.0f, elem.to[1] / 16.0f, elem.to[2] / 16.0f};
                    for (int di = 0; di < 6; ++di) {
                        const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                        if (!fopt.has_value()) continue;
                        auto corners = detail::build_box_face_corners(lo, hi, static_cast<assets::Direction>(di));
                        for (auto& p : corners) {
                            p = detail::rotate_variant_point(p, part.rot_x, part.rot_y, part.rot_z);
                            p[0] += ctx.local_base[0];
                            p[1] += ctx.local_base[1];
                            p[2] += ctx.local_base[2];
                        }
                        ModQuad q{};
                        q.texture_id = resolved.face_textures[static_cast<std::size_t>(di)];
                        q.alpha_override = resolved.alpha_override;
                        q.corners = corners;
                        q.normal = detail::compute_quad_normal(corners);
                        q.uvs = detail::build_model_face_uvs(fopt->uv, fopt->rotation);
                        q.color = detail::resolve_face_color(
                            ctx, *mat_opt, q.texture_id, resolved.tint_kind, resolved.face_tint_index[static_cast<std::size_t>(di)]);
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
