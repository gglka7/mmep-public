// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

#include <optional>
#include <string>

namespace mmep::mod_codecs {
namespace {

std::optional<world::BlockState> parse_nbt_blockstate_compound(const nbt::NbtCompound& comp) {
    const std::string* name = comp.get_string("Name");
    if (name == nullptr || name->empty()) {
        name = comp.get_string("id");
    }
    if (name == nullptr || name->empty()) {
        return std::nullopt;
    }
    world::BlockState bs{};
    bs.id = *name;
    if (bs.id.find(':') == std::string::npos) {
        bs.id.insert(0, "minecraft:");
    }
    if (bs.id == "minecraft:air" || bs.id == "minecraft:cave_air" || bs.id == "minecraft:void_air") {
        return std::nullopt;
    }
    const auto* props = comp.get_compound("Properties");
    if (props == nullptr) {
        props = comp.get_compound("properties");
    }
    if (props != nullptr) {
        for (const auto& [k, v] : props->entries) {
            if (const auto* s = v.as_string()) {
                bs.properties[k] = *s;
            }
        }
    }
    return bs;
}

bool is_supplementaries_mimic_frame(std::string_view block_id) noexcept {
    return block_id == "supplementaries:timber_frame" ||
           block_id == "supplementaries:timber_brace" ||
           block_id == "supplementaries:timber_cross_brace" ||
           block_id == "supplementaries:daub_frame" ||
           block_id == "supplementaries:daub_brace" ||
           block_id == "supplementaries:daub_cross_brace";
}

std::optional<world::BlockState> extract_framed_camo(const nbt::NbtCompound& root) {
    // FramedBlocks 1.20/1.21+: `camo` -> { `state`: { Name, Properties } } or `camo` -> { Name, Properties }
    // Supplementaries timber frames: `Mimic` -> { Name, Properties }
    for (const char* key : {"camo", "camo_state", "camo_one", "Mimic", "mimic"}) {
        if (const auto* camo = root.get_compound(key)) {
            if (const auto* st = camo->get_compound("state")) {
                if (auto bs = parse_nbt_blockstate_compound(*st)) {
                    return bs;
                }
            }
            if (auto bs = parse_nbt_blockstate_compound(*camo)) {
                return bs;
            }
        }
    }
    // FramedBlocks double-block secondary slot fallback
    if (const auto* camo2 = root.get_compound("camo_two")) {
        if (const auto* st = camo2->get_compound("state")) {
            if (auto bs = parse_nbt_blockstate_compound(*st)) {
                return bs;
            }
        }
        if (auto bs = parse_nbt_blockstate_compound(*camo2)) {
            return bs;
        }
    }
    return std::nullopt;
}

class FramedBlocksCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "framedblocks"; }
    int priority() const noexcept override { return 90; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (!block_id.starts_with("framedblocks:") && !is_supplementaries_mimic_frame(block_id)) {
            return false;
        }
        return block_entity != nullptr && !block_entity->raw_nbt.empty() &&
               appearance != nullptr && !appearance->parts.empty();
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("framedblocks:") || is_supplementaries_mimic_frame(block_id)) {
            // NBT camouflage may be glass/leaves/ice; never cache as unconditional opaque occluder.
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.block_entity == nullptr || ctx.appearance == nullptr) {
            return false;
        }
        auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt);
        if (!parsed.ok()) {
            return false;
        }
        const auto* root = parsed.value().tag.as_compound();
        if (root == nullptr) {
            return false;
        }
        const auto camo_opt = extract_framed_camo(*root);
        if (!camo_opt.has_value()) {
            return false; // No camouflage placed — let default wooden FramedBlocks wireframe render!
        }

        const auto& camo_state = *camo_opt;
        const auto camo_faces = detail::resolve_material_faces(ctx, camo_state);
        const bool is_supp_frame = (ctx.state != nullptr) && is_supplementaries_mimic_frame(ctx.state->id);
        const float bx = ctx.local_base[0];
        const float by = ctx.local_base[1];
        const float bz = ctx.local_base[2];
        bool emitted_any = false;

        for (const auto& part : ctx.appearance->parts) {
            if (!part.model) continue;
            for (std::size_t elem_idx = 0; elem_idx < part.model->elements.size(); ++elem_idx) {
                const auto& elem = part.model->elements[elem_idx];
                const detail::Vec3 lo{elem.from[0] / 16.0f, elem.from[1] / 16.0f, elem.from[2] / 16.0f};
                const detail::Vec3 hi{elem.to[0] / 16.0f, elem.to[1] / 16.0f, elem.to[2] / 16.0f};
                for (int di = 0; di < 6; ++di) {
                    const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                    if (!fopt.has_value()) continue;
                    const auto& face = *fopt;
                    const auto base_dir = static_cast<assets::Direction>(di);
                    if (!detail::box_face_is_non_degenerate(lo, hi, base_dir)) continue;

                    auto corners = detail::build_box_face_corners(lo, hi, base_dir);
                    if (elem.rotation.has_value()) {
                        const auto& rot = *elem.rotation;
                        const detail::Vec3 orig{rot.origin[0] / 16.0f, rot.origin[1] / 16.0f, rot.origin[2] / 16.0f};
                        for (auto& p : corners) {
                            if (rot.is_euler) {
                                p = detail::rotate_around_axis_deg(p, orig, 'x', rot.euler_deg[0], rot.rescale);
                                p = detail::rotate_around_axis_deg(p, orig, 'y', rot.euler_deg[1], rot.rescale);
                                p = detail::rotate_around_axis_deg(p, orig, 'z', rot.euler_deg[2], rot.rescale);
                            } else {
                                p = detail::rotate_around_axis_deg(p, orig, rot.axis, rot.angle, rot.rescale);
                            }
                        }
                    }
                    for (auto& p : corners) {
                        p = detail::rotate_variant_point(p, part.rot_x, part.rot_y, part.rot_z);
                    }

                    const auto normal = detail::compute_quad_normal(corners);
                    const int overlay_layer = detail::coplanar_overlay_layer_index(part.model->elements, elem_idx, di);
                    const float push = static_cast<float>(overlay_layer) * 0.001f;
                    for (auto& p : corners) {
                        p[0] += bx + normal[0] * push;
                        p[1] += by + normal[1] * push;
                        p[2] += bz + normal[2] * push;
                    }

                    // Determine dominant world face direction to pick matching top/bottom/side camo texture
                    const int world_di = detail::dominant_world_direction(normal, di);

                    const bool is_frame_tex = is_supp_frame
                        ? (face.texture.empty() ||
                           face.texture.find("daub") != std::string::npos ||
                           face.texture.find("mimic") != std::string::npos ||
                           (part.model->elements.size() > 1 && elem_idx == 0) ||
                           (part.model->elements.size() == 1 && face.texture.starts_with("supplementaries:")))
                        : (face.texture.empty() || face.texture.starts_with("framedblocks:"));
                    std::string tex_id = is_frame_tex
                        ? camo_faces.face_textures[static_cast<std::size_t>(world_di)]
                        : face.texture;
                    if (!is_frame_tex && ctx.adapters != nullptr && !tex_id.empty()) {
                        if (auto alias_tex = ctx.adapters->find_texture_alias(tex_id)) {
                            tex_id = std::string(*alias_tex);
                        }
                    }

                    auto uvs = detail::build_model_face_uvs(face.uv, face.rotation);
                    if (part.uvlock && (part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0)) {
                        detail::apply_uvlock_to_face_uvs(uvs, base_dir, part.rot_x, part.rot_y, part.rot_z);
                    }

                    ModQuad q{};
                    q.texture_id = tex_id;
                    q.alpha_override = is_frame_tex ? camo_faces.alpha_override : std::nullopt;
                    q.corners = corners;
                    q.normal = normal;
                    q.uvs = uvs;
                    q.color = is_frame_tex
                        ? detail::resolve_face_color(
                              ctx,
                              camo_state,
                              tex_id,
                              camo_faces.tint_kind,
                              camo_faces.face_tint_index[static_cast<std::size_t>(world_di)])
                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                    q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));
                    out.emit_quad(q);
                    emitted_any = true;
                }
            }
        }
        return emitted_any;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_framed_blocks_codec() {
    return std::make_unique<FramedBlocksCodec>();
}

} // namespace mmep::mod_codecs
