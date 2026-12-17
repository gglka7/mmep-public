// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace mmep::assets {

// Single source of truth for Minecraft BlockColors tint categories across 3D mesher, 2D map, and exporters.
enum class BlockTintKind : std::uint8_t {
    None = 0,
    Grass,
    Foliage,
    Water,
    SpruceFixed,
    BirchFixed,
    LilyPadFixed,
    DryFoliage,
    RedstoneWire,
    Stem,
    AttachedStem,
    FlowerbedStemOnly, // pink_petals / wildflowers: tintindex == 1 -> grass, 0 -> untinted
};

[[nodiscard]] BlockTintKind classify_block_tint(std::string_view block_id) noexcept;
[[nodiscard]] std::array<std::uint8_t, 4> redstone_power_tint(int power) noexcept;
[[nodiscard]] std::array<std::uint8_t, 4> stem_age_tint(int age) noexcept;

// Shared block classification helpers for culling, filters, and fallback rendering.
[[nodiscard]] bool is_invisible_technical_block(std::string_view block_id) noexcept;
[[nodiscard]] bool is_leaves_block_id(std::string_view block_id) noexcept;
[[nodiscard]] bool is_plant_or_foliage_block(std::string_view block_id) noexcept;
[[nodiscard]] bool is_known_non_opaque_fallback(std::string_view block_id) noexcept;

// Deterministic muted fallback color when no client.jar / texture is loaded (avoids neon emo-cubes).
[[nodiscard]] std::array<std::uint8_t, 4> procedural_fallback_block_color(
    std::string_view block_id,
    bool snowy,
    bool& out_use_biome_tint,
    BlockTintKind& out_tint) noexcept;

} // namespace mmep::assets
