// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/asset_vfs.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::assets {

struct RgbColor {
    std::uint8_t r = 255;
    std::uint8_t g = 255;
    std::uint8_t b = 255;

    [[nodiscard]] friend bool operator==(const RgbColor&, const RgbColor&) noexcept = default;
};

struct BiomeColors {
    RgbColor grass{145, 189, 89};   // Default plains-like green
    RgbColor foliage{119, 171, 47};
    RgbColor water{63, 118, 228};   // 0x3F76E4 vanilla default water
};

// Resolves biome tint colors (grass, foliage, water) from:
// 1. data/<namespace>/worldgen/biome/<name>.json (vanilla datapacks & modded biomes),
// 2. assets/minecraft/textures/colormap/grass.png & foliage.png (256x256 lookup),
// 3. built-in fallback climate table for core vanilla biomes when only client.jar is mounted.
class BiomeColorRegistry {
public:
    explicit BiomeColorRegistry(const AssetVfs& vfs);
    ~BiomeColorRegistry();
    BiomeColorRegistry(const BiomeColorRegistry&) = delete;
    BiomeColorRegistry& operator=(const BiomeColorRegistry&) = delete;

    void clear_cache();

    [[nodiscard]] BiomeColors get_colors(std::string_view biome_id);

private:
    struct Colormap {
        int width = 0;
        int height = 0;
        std::vector<std::uint8_t> rgba;
        bool loaded = false;
    };

    void ensure_colormaps_locked();
    [[nodiscard]] static RgbColor sample_colormap(
        const Colormap& map,
        float temperature,
        float downfall,
        RgbColor fallback) noexcept;

    const AssetVfs& vfs_;
    mutable std::mutex mutex_;
    Colormap grass_map_;
    Colormap foliage_map_;
    std::unordered_map<std::string, BiomeColors> cache_;
};

} // namespace mmep::assets
