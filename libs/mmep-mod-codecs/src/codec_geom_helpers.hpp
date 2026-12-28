// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/world/block_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace mmep::mod_codecs::detail {

using Vec2 = std::array<float, 2>;
using Vec3 = std::array<float, 3>;

struct DirOffset {
    std::int32_t dx = 0;
    std::int32_t dy = 0;
    std::int32_t dz = 0;
};

[[nodiscard]] inline constexpr DirOffset dir_offset(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Down:  return {0, -1, 0};
        case assets::Direction::Up:    return {0, 1, 0};
        case assets::Direction::North: return {0, 0, -1};
        case assets::Direction::South: return {0, 0, 1};
        case assets::Direction::West:  return {-1, 0, 0};
        case assets::Direction::East:  return {1, 0, 0};
    }
    return {0, 0, 0};
}

[[nodiscard]] inline std::array<Vec3, 4> build_box_face_corners(
    const Vec3& lo,
    const Vec3& hi,
    assets::Direction dir) noexcept {
    // Counter-clockwise outward-facing vertex order (Top-Left, Bottom-Left, Bottom-Right, Top-Right),
    // matching mmep-mesher's build_face_corners() so back-face culling never hides mod geometry.
    switch (dir) {
        case assets::Direction::Down: // -Y
            return {{{lo[0], lo[1], hi[2]}, {lo[0], lo[1], lo[2]}, {hi[0], lo[1], lo[2]}, {hi[0], lo[1], hi[2]}}};
        case assets::Direction::Up: // +Y
            return {{{lo[0], hi[1], lo[2]}, {lo[0], hi[1], hi[2]}, {hi[0], hi[1], hi[2]}, {hi[0], hi[1], lo[2]}}};
        case assets::Direction::North: // -Z
            return {{{hi[0], hi[1], lo[2]}, {hi[0], lo[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], hi[1], lo[2]}}};
        case assets::Direction::South: // +Z
            return {{{lo[0], hi[1], hi[2]}, {lo[0], lo[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], hi[1], hi[2]}}};
        case assets::Direction::West: // -X
            return {{{lo[0], hi[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], lo[1], hi[2]}, {lo[0], hi[1], hi[2]}}};
        case assets::Direction::East: // +X
            return {{{hi[0], hi[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], lo[1], lo[2]}, {hi[0], hi[1], lo[2]}}};
    }
    return {};
}

// Computes Minecraft-compatible proportional face UVs [0..1] for a sub-box [lo..hi] in [0..1]^3.
// Matches (Top-Left, Bottom-Left, Bottom-Right, Top-Right) order of build_box_face_corners().
[[nodiscard]] inline std::array<Vec2, 4> build_box_face_uvs(
    const Vec3& lo,
    const Vec3& hi,
    assets::Direction dir) noexcept {
    float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
    switch (dir) {
        case assets::Direction::Down:
            u1 = lo[0]; v1 = 1.0f - hi[2]; u2 = hi[0]; v2 = 1.0f - lo[2];
            break;
        case assets::Direction::Up:
            u1 = lo[0]; v1 = lo[2]; u2 = hi[0]; v2 = hi[2];
            break;
        case assets::Direction::North:
            u1 = 1.0f - hi[0]; v1 = 1.0f - hi[1]; u2 = 1.0f - lo[0]; v2 = 1.0f - lo[1];
            break;
        case assets::Direction::South:
            u1 = lo[0]; v1 = 1.0f - hi[1]; u2 = hi[0]; v2 = 1.0f - lo[1];
            break;
        case assets::Direction::West:
            u1 = lo[2]; v1 = 1.0f - hi[1]; u2 = hi[2]; v2 = 1.0f - lo[1];
            break;
        case assets::Direction::East:
            u1 = 1.0f - hi[2]; v1 = 1.0f - hi[1]; u2 = 1.0f - lo[2]; v2 = 1.0f - lo[1];
            break;
    }
    u1 = std::clamp(u1, 0.0f, 1.0f);
    v1 = std::clamp(v1, 0.0f, 1.0f);
    u2 = std::clamp(u2, 0.0f, 1.0f);
    v2 = std::clamp(v2, 0.0f, 1.0f);
    return {{{u1, v1}, {u1, v2}, {u2, v2}, {u2, v1}}};
}

[[nodiscard]] inline std::array<Vec2, 4> build_model_face_uvs(
    const std::array<float, 4>& uv16,
    int rotation_deg) noexcept {
    const float u1 = uv16[0] / 16.0f;
    const float v1 = uv16[1] / 16.0f;
    const float u2 = uv16[2] / 16.0f;
    const float v2 = uv16[3] / 16.0f;
    std::array<Vec2, 4> uvs = {{{u1, v1}, {u1, v2}, {u2, v2}, {u2, v1}}};
    const int steps = ((rotation_deg / 90) % 4 + 4) % 4;
    if (steps == 0) {
        return uvs;
    }
    std::array<Vec2, 4> rot{};
    for (int i = 0; i < 4; ++i) {
        rot[static_cast<std::size_t>(i)] = uvs[static_cast<std::size_t>((i + steps) % 4)];
    }
    return rot;
}

[[nodiscard]] inline Vec3 rotate_around_axis_deg(
    const Vec3& p,
    const Vec3& origin,
    char axis,
    float deg,
    bool rescale = false) noexcept {
    if (std::fabs(deg) < 1e-4f) {
        return p;
    }
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float rad = deg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float scale = (rescale && std::fabs(c) > 0.1f) ? (1.0f / std::max(std::fabs(c), std::fabs(s))) : 1.0f;
    const float x = p[0] - origin[0];
    const float y = p[1] - origin[1];
    const float z = p[2] - origin[2];
    float rx = x, ry = y, rz = z;
    if (axis == 'x') {
        ry = (y * c - z * s) * scale;
        rz = (y * s + z * c) * scale;
    } else if (axis == 'y') {
        rx = (x * c + z * s) * scale;
        rz = (-x * s + z * c) * scale;
    } else if (axis == 'z') {
        rx = (x * c - y * s) * scale;
        ry = (x * s + y * c) * scale;
    }
    return {rx + origin[0], ry + origin[1], rz + origin[2]};
}

[[nodiscard]] inline Vec3 rotate_variant_point(const Vec3& p, int rot_x, int rot_y, int rot_z) noexcept {
    constexpr Vec3 kCenter = {0.5f, 0.5f, 0.5f};
    Vec3 r = p;
    if (rot_x != 0) r = rotate_around_axis_deg(r, kCenter, 'x', -static_cast<float>(rot_x));
    if (rot_y != 0) r = rotate_around_axis_deg(r, kCenter, 'y', -static_cast<float>(rot_y));
    if (rot_z != 0) r = rotate_around_axis_deg(r, kCenter, 'z', -static_cast<float>(rot_z));
    return r;
}

[[nodiscard]] inline Vec3 compute_quad_normal(const std::array<Vec3, 4>& c) noexcept {
    const float ax = c[1][0] - c[0][0];
    const float ay = c[1][1] - c[0][1];
    const float az = c[1][2] - c[0][2];
    const float bx = c[2][0] - c[0][0];
    const float by = c[2][1] - c[0][1];
    const float bz = c[2][2] - c[0][2];
    float nx = ay * bz - az * by;
    float ny = az * bx - ax * bz;
    float nz = ax * by - ay * bx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-6f) {
        nx /= len; ny /= len; nz /= len;
        return {nx, ny, nz};
    }
    return {0.0f, 1.0f, 0.0f};
}

// Parses a Minecraft blockstate string like "minecraft:oak_leaves[distance=7,persistent=false]".
[[nodiscard]] inline world::BlockState parse_blockstate_string(std::string_view raw) {
    world::BlockState bs{};
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.remove_suffix(1);
    const auto lb = raw.find('[');
    if (lb == std::string_view::npos) {
        bs.id = std::string(raw);
    } else {
        bs.id = std::string(raw.substr(0, lb));
        const auto rb = raw.rfind(']');
        const std::string_view inner = (rb != std::string_view::npos && rb > lb)
            ? raw.substr(lb + 1, rb - lb - 1)
            : raw.substr(lb + 1);
        std::size_t pos = 0;
        while (pos < inner.size()) {
            std::size_t comma = inner.find(',', pos);
            if (comma == std::string_view::npos) comma = inner.size();
            const std::string_view pair = inner.substr(pos, comma - pos);
            pos = (comma < inner.size()) ? comma + 1 : comma;
            const auto eq = pair.find('=');
            if (eq != std::string_view::npos) {
                bs.properties.emplace(std::string(pair.substr(0, eq)), std::string(pair.substr(eq + 1)));
            }
        }
    }
    if (!bs.id.empty() && bs.id.find(':') == std::string::npos) {
        bs.id.insert(0, "minecraft:");
    }
    return bs;
}

struct ResolvedFaceMaterial {
    std::array<std::string, 6> face_textures;
    std::array<int, 6> face_tint_index = {-1, -1, -1, -1, -1, -1};
    std::optional<assets::AlphaClass> alpha_override;
    assets::BlockTintKind tint_kind = assets::BlockTintKind::None;
    bool is_opaque = true;
};

// Resolves a material BlockState into 6 per-face texture IDs + alpha/tint metadata.
[[nodiscard]] inline ResolvedFaceMaterial resolve_material_faces(
    const ModCodecContext& ctx,
    const world::BlockState& mat_state) {
    ResolvedFaceMaterial out{};
    out.tint_kind = assets::classify_block_tint(mat_state.id);
    if (ctx.models == nullptr) {
        for (auto& t : out.face_textures) t = "mmep:solid_fallback";
        return out;
    }

    std::string resolve_id = mat_state.id;
    const assets::AdapterTintSpec* adapter_tint = nullptr;
    if (ctx.adapters != nullptr) {
        if (const auto* alias = ctx.adapters->find_block_alias(mat_state.id)) {
            resolve_id = alias->target_block_id;
            if (alias->tint.has_value()) adapter_tint = &(*alias->tint);
        }
        if (adapter_tint == nullptr) {
            adapter_tint = ctx.adapters->find_block_tint(mat_state.id);
        }
        out.alpha_override = ctx.adapters->find_alpha_override(mat_state.id);
    }
    if (adapter_tint != nullptr && adapter_tint->kind == assets::AdapterTintKind::None) {
        out.tint_kind = assets::BlockTintKind::None;
    }

    const auto app = ctx.models->resolve(resolve_id, mat_state.properties, 0);
    std::string fallback_tex;
    for (const auto& part : app.parts) {
        if (!part.model) continue;
        const auto& m = *part.model;
        for (const auto& elem : m.elements) {
            for (int di = 0; di < 6; ++di) {
                const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                if (!fopt.has_value() || fopt->texture.empty()) continue;
                if (out.face_textures[static_cast<std::size_t>(di)].empty()) {
                    out.face_textures[static_cast<std::size_t>(di)] = fopt->texture;
                    out.face_tint_index[static_cast<std::size_t>(di)] = fopt->tintindex;
                }
                if (fallback_tex.empty()) {
                    fallback_tex = fopt->texture;
                }
            }
        }
        if (fallback_tex.empty()) {
            if (auto it = m.textures.find("all"); it != m.textures.end()) fallback_tex = it->second;
            else if (auto pit = m.textures.find("particle"); pit != m.textures.end()) fallback_tex = pit->second;
            else if (!m.textures.empty()) fallback_tex = m.textures.begin()->second;
        }
    }
    if (fallback_tex.empty()) {
        fallback_tex = "mmep:solid_fallback";
    }
    for (int di = 0; di < 6; ++di) {
        auto& ft = out.face_textures[static_cast<std::size_t>(di)];
        if (ft.empty()) ft = fallback_tex;
        if (ctx.adapters != nullptr) {
            if (auto alias_tex = ctx.adapters->find_texture_alias(ft)) {
                ft = std::string(*alias_tex);
            }
        }
    }
    if (ctx.textures != nullptr && !out.alpha_override.has_value()) {
        if (auto loaded = ctx.textures->load_texture(out.face_textures[1])) {
            out.is_opaque = (loaded.value()->alpha_class == assets::AlphaClass::Opaque);
        }
    } else if (out.alpha_override.has_value()) {
        out.is_opaque = (*out.alpha_override == assets::AlphaClass::Opaque);
    }
    return out;
}

// Chromatic-aware tint resolver: skips default green biome tint on non-vanilla pre-colored textures!
[[nodiscard]] inline std::array<std::uint8_t, 4> resolve_face_color(
    const ModCodecContext& ctx,
    const world::BlockState& mat_state,
    std::string_view tex_id,
    assets::BlockTintKind tint_kind,
    int tint_index,
    std::array<std::uint8_t, 4> multiply_rgba = {255, 255, 255, 255}) {
    std::array<std::uint8_t, 4> color = {255, 255, 255, 255};
    const assets::AdapterTintSpec* adapter_tint = nullptr;
    if (ctx.adapters != nullptr) {
        adapter_tint = ctx.adapters->find_block_tint(mat_state.id);
    }

    if (adapter_tint != nullptr) {
        switch (adapter_tint->kind) {
            case assets::AdapterTintKind::Grass:
                color = ctx.sample_biome_tint(assets::BlockTintKind::Grass, &mat_state, tint_index);
                break;
            case assets::AdapterTintKind::Foliage:
                color = ctx.sample_biome_tint(assets::BlockTintKind::Foliage, &mat_state, tint_index);
                break;
            case assets::AdapterTintKind::Water:
                color = ctx.sample_biome_tint(assets::BlockTintKind::Water, &mat_state, tint_index);
                break;
            case assets::AdapterTintKind::Fixed:
                color = adapter_tint->fixed_rgba;
                break;
            case assets::AdapterTintKind::None:
                color = {255, 255, 255, 255};
                break;
        }
    } else if (tint_index >= 0 && tint_kind != assets::BlockTintKind::None) {
        bool allow_biome_tint = true;
        if (!mat_state.id.starts_with("minecraft:") && ctx.textures != nullptr && !tex_id.empty()) {
            if (auto loaded = ctx.textures->load_texture(tex_id)) {
                if (!loaded.value()->is_grayscale) {
                    allow_biome_tint = false;
                }
            }
        }
        if (allow_biome_tint) {
            color = ctx.sample_biome_tint(tint_kind, &mat_state, tint_index);
        }
    }

    for (std::size_t i = 0; i < 4; ++i) {
        color[i] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(color[i]) * static_cast<unsigned>(multiply_rgba[i])) / 255U);
    }
    return color;
}

} // namespace mmep::mod_codecs::detail
