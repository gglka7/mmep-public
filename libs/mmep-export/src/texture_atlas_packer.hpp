// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::exporter::detail {

struct ResolvedTextureImage {
    int width = 16;
    int height = 16;
    std::vector<std::uint8_t> rgba;
    std::array<std::uint8_t, 4> average_rgba = {255, 255, 255, 255};
};

struct AtlasTileInput {
    std::uint32_t key_id = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

struct PackedAtlasTile {
    std::uint32_t key_id = 0;
    int width = 0;
    int height = 0;
    int atlas_x = 0;
    int atlas_y = 0;
};

struct PackedAtlasResult {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    std::vector<PackedAtlasTile> tiles_by_key;
};

[[nodiscard]] std::uint32_t fnv1a_32(std::string_view sv) noexcept;
[[nodiscard]] std::string sanitize_identifier(std::string_view raw, std::string_view fallback = "mmep_missing");
[[nodiscard]] std::string sanitize_png_filename(std::string_view raw);
[[nodiscard]] std::string percent_encode_uri_component(std::string_view s);
[[nodiscard]] std::string make_material_base_name(std::string_view raw_tex_id, assets::AlphaClass bucket, bool tinted);

[[nodiscard]] float srgb_u8_to_linear_f32(std::uint8_t c) noexcept;
[[nodiscard]] std::uint16_t srgb_u8_to_linear_u16(std::uint8_t c) noexcept;

[[nodiscard]] std::vector<std::uint8_t> make_barrier_fallback_rgba();

// Loads a texture from TextureRegistry or synthesizes MMEP built-in fallback images
// ("mmep:solid_fallback", "mmep:barrier_fallback", "mmep:missing").
[[nodiscard]] ResolvedTextureImage resolve_texture_image(
    const std::string& tex_id,
    assets::TextureRegistry& textures);

// Shelf-packs RGBA tiles into a power-of-two atlas (up to 16384x16384) with extruded gutters.
[[nodiscard]] io::Result<PackedAtlasResult> pack_rgba_atlas(
    std::vector<AtlasTileInput> tiles,
    std::size_t key_table_size,
    int gutter_px);

} // namespace mmep::exporter::detail
