// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace mmep::mod_codecs {
namespace {

constexpr std::size_t kMaxYuushyaShowEntries = 64;

std::array<float, 3> read_nbt_vec3(const nbt::NbtCompound& comp, const char* key, std::array<float, 3> fallback) {
    const auto* list = comp.get_list(key);
    if (list == nullptr || list->items.size() < 3) {
        return fallback;
    }
    std::array<float, 3> out = fallback;
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& item = list->items[i];
        float v = fallback[i];
        if (auto f = item.as_float()) v = *f;
        else if (auto d = item.as_double()) v = static_cast<float>(*d);
        else if (auto iv = item.as_int()) v = static_cast<float>(*iv);
        if (std::isfinite(v)) {
            out[i] = v;
        }
    }
    return out;
}

class YuushyaModellingCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "yuushya_modelling"; }
    int priority() const noexcept override { return 95; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id == "yuushya:showblock" || block_id == "yuushya:show_block") {
            return true;
        }
        return block_entity != nullptr &&
               (block_entity->id == "yuushya:showblock" || block_entity->id == "yuushya:show_block");
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id == "yuushya:showblock" || block_id == "yuushya:show_block") {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.block_entity == nullptr || ctx.block_entity->raw_nbt.empty() || ctx.models == nullptr) {
            return true;
        }
        auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt);
        if (!parsed.ok()) {
            return true;
        }
        const auto* root = parsed.value().tag.as_compound();
        if (root == nullptr) {
            return true;
        }
        const auto* blocks_list = root->get_list("Blocks");
        if (blocks_list == nullptr || blocks_list->items.empty()) {
            return true;
        }

        const float bx = ctx.local_base[0];
        const float by = ctx.local_base[1];
        const float bz = ctx.local_base[2];
        constexpr detail::Vec3 kCenter = {0.5f, 0.5f, 0.5f};

        const std::size_t count = std::min(blocks_list->items.size(), kMaxYuushyaShowEntries);
        for (std::size_t idx = 0; idx < count; ++idx) {
            const auto* entry = blocks_list->items[idx].as_compound();
            if (entry == nullptr) continue;

            if (auto shown = entry->get_byte("isShown"); shown.has_value() && *shown == 0) {
                continue;
            }
            const auto* bs_comp = entry->get_compound("BlockState");
            if (bs_comp == nullptr) continue;
            const std::string* bname = bs_comp->get_string("Name");
            if (bname == nullptr || bname->empty() || *bname == "minecraft:air") continue;

            world::BlockState sub_state{};
            sub_state.id = *bname;
            if (sub_state.id.find(':') == std::string::npos) {
                sub_state.id.insert(0, "minecraft:");
            }
            if (const auto* props = bs_comp->get_compound("Properties")) {
                for (const auto& [pk, pv] : props->entries) {
                    if (const auto* ps = pv.as_string()) {
                        sub_state.properties[pk] = *ps;
                    }
                }
            }

            // ShowPos is in 1/16-block pixel offsets, ShowRotation in degrees, ShowScales as XYZ scale factors
            const auto pos_px = read_nbt_vec3(*entry, "ShowPos", {0.0f, 0.0f, 0.0f});
            const auto rot_deg = read_nbt_vec3(*entry, "ShowRotation", {0.0f, 0.0f, 0.0f});
            const auto scale_raw = read_nbt_vec3(*entry, "ShowScales", {1.0f, 1.0f, 1.0f});
            const std::array<float, 3> sc{
                std::clamp(scale_raw[0], 0.01f, 16.0f),
                std::clamp(scale_raw[1], 0.01f, 16.0f),
                std::clamp(scale_raw[2], 0.01f, 16.0f),
            };
            const std::array<float, 3> shift{
                std::clamp(pos_px[0] / 16.0f, -8.0f, 8.0f),
                std::clamp(pos_px[1] / 16.0f, -8.0f, 8.0f),
                std::clamp(pos_px[2] / 16.0f, -8.0f, 8.0f),
            };

            std::string resolve_id = sub_state.id;
            std::map<std::string, std::string> resolve_props = sub_state.properties;
            std::optional<assets::AlphaClass> alpha_ov;
            if (ctx.adapters != nullptr) {
                if (const auto* alias = ctx.adapters->find_block_alias(sub_state.id)) {
                    resolve_id = alias->target_block_id;
                    for (const auto& [pk, pv] : alias->property_overrides) {
                        resolve_props[pk] = pv;
                    }
                }
                alpha_ov = ctx.adapters->find_alpha_override(sub_state.id);
            }
            if (!alpha_ov.has_value() && ctx.solid_leaves && assets::is_leaves_block_id(sub_state.id)) {
                alpha_ov = assets::AlphaClass::Opaque;
            }

            const auto app = ctx.models->resolve(resolve_id, resolve_props, 0);
            if (app.is_missing_fallback || app.parts.empty()) continue;

            const auto tint_kind = assets::classify_block_tint(sub_state.id);
            for (const auto& part : app.parts) {
                if (!part.model) continue;
                for (const auto& elem : part.model->elements) {
                    const detail::Vec3 lo{elem.from[0] / 16.0f, elem.from[1] / 16.0f, elem.from[2] / 16.0f};
                    const detail::Vec3 hi{elem.to[0] / 16.0f, elem.to[1] / 16.0f, elem.to[2] / 16.0f};
                    for (int di = 0; di < 6; ++di) {
                        const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                        if (!fopt.has_value() || fopt->texture.empty()) continue;
                        const auto& face = *fopt;
                        const auto base_dir = static_cast<assets::Direction>(di);
                        if (!detail::box_face_is_non_degenerate(lo, hi, base_dir)) continue;

                        auto corners = detail::build_box_face_corners(lo, hi, base_dir);
                        if (elem.rotation.has_value()) {
                            const auto& erot = *elem.rotation;
                            const detail::Vec3 orig{
                                erot.origin[0] / 16.0f, erot.origin[1] / 16.0f, erot.origin[2] / 16.0f};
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
                            // Apply Yuushya Modelling scale -> XYZ rotation -> translation around block center
                            p[0] = (p[0] - 0.5f) * sc[0] + 0.5f;
                            p[1] = (p[1] - 0.5f) * sc[1] + 0.5f;
                            p[2] = (p[2] - 0.5f) * sc[2] + 0.5f;
                            p = detail::rotate_around_axis_deg(p, kCenter, 'x', rot_deg[0]);
                            p = detail::rotate_around_axis_deg(p, kCenter, 'y', rot_deg[1]);
                            p = detail::rotate_around_axis_deg(p, kCenter, 'z', rot_deg[2]);
                            p[0] += bx + shift[0];
                            p[1] += by + shift[1];
                            p[2] += bz + shift[2];
                        }

                        std::string tex_id = face.texture;
                        if (ctx.adapters != nullptr) {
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
                        q.alpha_override = alpha_ov;
                        q.corners = corners;
                        q.normal = detail::compute_quad_normal(corners);
                        q.uvs = uvs;
                        q.color = detail::resolve_face_color(
                            ctx, sub_state, tex_id, tint_kind, face.tintindex);
                        q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));
                        out.emit_quad(q);
                    }
                }
            }
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_yuushya_modelling_codec() {
    return std::make_unique<YuushyaModellingCodec>();
}

} // namespace mmep::mod_codecs
