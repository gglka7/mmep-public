// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace mmep::mod_codecs {
namespace {

std::string normalize_res_id(std::string_view raw) {
    if (raw.empty()) return {};
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    return "minecraft:" + std::string(raw);
}

std::string_view texture_basename(std::string_view tex) noexcept {
    if (const auto slash = tex.rfind('/'); slash != std::string_view::npos) {
        return tex.substr(slash + 1);
    }
    if (const auto colon = tex.rfind(':'); colon != std::string_view::npos) {
        return tex.substr(colon + 1);
    }
    return tex;
}

std::optional<world::BlockState> parse_material_tag(const nbt::NbtTag& tag) {
    if (const auto* s = tag.as_string()) {
        if (s->empty()) return std::nullopt;
        auto bs = detail::parse_blockstate_string(*s);
        if (bs.id == "minecraft:air" || bs.id == "minecraft:cave_air" || bs.id == "minecraft:void_air") {
            return std::nullopt;
        }
        return bs;
    }
    if (const auto* comp = tag.as_compound()) {
        const std::string* name = comp->get_string("Name");
        if (name == nullptr || name->empty()) name = comp->get_string("id");
        if (name == nullptr || name->empty()) return std::nullopt;
        world::BlockState bs{};
        bs.id = normalize_res_id(*name);
        if (bs.id == "minecraft:air" || bs.id == "minecraft:cave_air" || bs.id == "minecraft:void_air") {
            return std::nullopt;
        }
        const auto* props = comp->get_compound("Properties");
        if (props == nullptr) props = comp->get_compound("properties");
        if (props != nullptr) {
            for (const auto& [pk, pv] : props->entries) {
                if (const auto* ps = pv.as_string()) {
                    bs.properties[pk] = *ps;
                }
            }
        }
        return bs;
    }
    return std::nullopt;
}

// Extracts Domum Ornamentum's per-slot `textureData` map (placeholder texture/block ID -> real material BlockState).
std::unordered_map<std::string, world::BlockState> extract_texture_data(const nbt::NbtCompound& root) {
    std::unordered_map<std::string, world::BlockState> out;
    const nbt::NbtCompound* td = root.get_compound("textureData");
    if (td == nullptr) td = root.get_compound("TextureData");
    if (td == nullptr) td = root.get_compound("materialData");
    if (td == nullptr) {
        return out;
    }
    for (const auto& [slot_key, val_tag] : td->entries) {
        if (auto bs = parse_material_tag(val_tag)) {
            const std::string norm_key = normalize_res_id(slot_key);
            out.try_emplace(norm_key, *bs);
            // Also index `<ns>:block/<name>` <-> `<ns>:<name>` so both block-ID keys and texture-ID keys match cleanly
            const auto colon = norm_key.find(':');
            if (colon != std::string::npos) {
                const std::string ns = norm_key.substr(0, colon);
                const std::string rel = norm_key.substr(colon + 1);
                if (rel.starts_with("block/")) {
                    out.try_emplace(ns + ":" + rel.substr(6), *bs);
                } else if (rel.find('/') == std::string::npos) {
                    out.try_emplace(ns + ":block/" + rel, *bs);
                }
            }
        }
    }
    return out;
}

const world::BlockState* match_slot_material(
    const std::unordered_map<std::string, world::BlockState>& slots,
    std::string_view face_tex) noexcept {
    if (slots.empty() || face_tex.empty()) {
        return nullptr;
    }
    const std::string norm = normalize_res_id(face_tex);
    if (auto it = slots.find(norm); it != slots.end()) {
        return &it->second;
    }
    // Match by texture basename (e.g. `oak_planks` placeholder inside `domum_ornamentum:block/...`)
    const std::string_view base = texture_basename(norm);
    if (!base.empty()) {
        for (const auto& [k, bs] : slots) {
            if (texture_basename(k) == base) {
                return &bs;
            }
        }
    }
    // Single-material blocks (e.g. single-slot pillars/walls/slabs): apply when face uses a DO placeholder texture
    if (slots.size() <= 2 && norm.starts_with("domum_ornamentum:")) {
        return &slots.begin()->second;
    }
    return nullptr;
}

int dominant_world_direction(const detail::Vec3& normal, int fallback_di) noexcept {
    const float ax = std::fabs(normal[0]);
    const float ay = std::fabs(normal[1]);
    const float az = std::fabs(normal[2]);
    if (ax < 1e-5f && ay < 1e-5f && az < 1e-5f) {
        return fallback_di;
    }
    if (ay >= ax && ay >= az) {
        return (normal[1] >= 0.0f) ? static_cast<int>(assets::Direction::Up)
                                   : static_cast<int>(assets::Direction::Down);
    }
    if (az >= ax) {
        return (normal[2] >= 0.0f) ? static_cast<int>(assets::Direction::South)
                                   : static_cast<int>(assets::Direction::North);
    }
    return (normal[0] >= 0.0f) ? static_cast<int>(assets::Direction::East)
                               : static_cast<int>(assets::Direction::West);
}

class DomumOrnamentumCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "domum_ornamentum"; }
    int priority() const noexcept override { return 88; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (!block_id.starts_with("domum_ornamentum:")) {
            return false;
        }
        return block_entity != nullptr && !block_entity->raw_nbt.empty() &&
               appearance != nullptr && !appearance->parts.empty();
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
        const auto slot_map = extract_texture_data(*root);
        if (slot_map.empty()) {
            return false;
        }

        // Cache resolved face materials by BlockState ID to avoid repeated VFS resolution per face
        std::unordered_map<std::string, detail::ResolvedFaceMaterial> resolved_cache;
        auto get_resolved = [&](const world::BlockState& bs) -> const detail::ResolvedFaceMaterial& {
            auto it = resolved_cache.find(bs.id);
            if (it == resolved_cache.end()) {
                it = resolved_cache.emplace(bs.id, detail::resolve_material_faces(ctx, bs)).first;
            }
            return it->second;
        };

        const float bx = ctx.local_base[0];
        const float by = ctx.local_base[1];
        const float bz = ctx.local_base[2];
        bool emitted_any = false;

        for (const auto& part : ctx.appearance->parts) {
            if (!part.model) continue;
            for (const auto& elem : part.model->elements) {
                const detail::Vec3 lo{elem.from[0] / 16.0f, elem.from[1] / 16.0f, elem.from[2] / 16.0f};
                const detail::Vec3 hi{elem.to[0] / 16.0f, elem.to[1] / 16.0f, elem.to[2] / 16.0f};
                for (int di = 0; di < 6; ++di) {
                    const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                    if (!fopt.has_value()) continue;
                    const auto& face = *fopt;
                    const auto base_dir = static_cast<assets::Direction>(di);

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
                        p[0] += bx;
                        p[1] += by;
                        p[2] += bz;
                    }

                    const auto normal = detail::compute_quad_normal(corners);
                    const int world_di = dominant_world_direction(normal, di);
                    const world::BlockState* matched_mat = match_slot_material(slot_map, face.texture);

                    ModQuad q{};
                    q.corners = corners;
                    q.normal = normal;
                    q.uvs = detail::build_model_face_uvs(face.uv, face.rotation);
                    q.emissive = static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15));

                    if (matched_mat != nullptr) {
                        const auto& res = get_resolved(*matched_mat);
                        q.texture_id = res.face_textures[static_cast<std::size_t>(world_di)];
                        q.alpha_override = res.alpha_override;
                        q.color = detail::resolve_face_color(
                            ctx,
                            *matched_mat,
                            q.texture_id,
                            res.tint_kind,
                            res.face_tint_index[static_cast<std::size_t>(world_di)]);
                    } else {
                        q.texture_id = face.texture.empty() ? "mmep:solid_fallback" : face.texture;
                        q.color = {255, 255, 255, 255};
                    }

                    out.emit_quad(q);
                    emitted_any = true;
                }
            }
        }
        return emitted_any;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_domum_ornamentum_codec() {
    return std::make_unique<DomumOrnamentumCodec>();
}

} // namespace mmep::mod_codecs
