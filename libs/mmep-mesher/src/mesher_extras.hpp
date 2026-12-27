// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/world/chunk.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace mmep::mesher::detail {

struct ResolvedPlayerHeadSkin {
    std::string texture_id;
    float tex_w = 64.0f;
    float tex_h = 64.0f;
};

struct SignFaceText {
    std::array<std::string, 4> lines;
    std::string color_name = "black";
    bool glowing = false;

    [[nodiscard]] bool has_any_text() const noexcept;
};

struct DecodedSignText {
    SignFaceText front;
    SignFaceText back;
};

// Clean-room Base64 decoder (ignores ASCII whitespace).
[[nodiscard]] std::string decode_base64_ascii(std::string_view input);

// Resolves a player_head / player_wall_head skin across all 4 Minecraft NBT formats:
//   1.8-1.12 (Owner), 1.13-1.20.4 (SkullOwner), 1.20.5-1.21.8 (profile.properties),
//   1.21.9+ (profile.texture direct VFS resourcepack texture).
// Offline cascade: VFS resourcepack -> local launcher assets/skins/<h[0..1]>/<h> (with hat overlay, <=256 cap) -> Steve/Alex.
[[nodiscard]] ResolvedPlayerHeadSkin resolve_player_head_skin(
    const world::RawBlockEntity* skull_be,
    assets::TextureRegistry& textures);

// Parses sign text across <=1.19.4 (Text1..Text4), 1.20-1.21.4 (JSON front_text/back_text),
// and 1.21.5-26.4+ (direct NBT/SNBT text component compounds).
[[nodiscard]] DecodedSignText decode_sign_text_from_nbt(const world::RawBlockEntity& sign_be);

// Bakes a crisp Cutout RGBA8 text overlay texture (96x48 regular, 64x48 hanging) using ascii.png
// + clean-room ASCII/Cyrillic bitmap fallback, § formatting, glowing outline, and <=512 slot cap.
[[nodiscard]] std::string bake_sign_text_overlay_texture(
    const SignFaceText& face,
    bool is_hanging,
    assets::TextureRegistry& textures);

} // namespace mmep::mesher::detail
