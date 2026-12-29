// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/texture_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>

namespace mmep::assets {
namespace {

struct ClimateSpec {
    float temperature = 0.8f;
    float downfall = 0.4f;
    std::optional<RgbColor> grass_override;
    std::optional<RgbColor> foliage_override;
    RgbColor water{63, 118, 228};
    std::string grass_modifier;
};

std::string normalize_biome_id(std::string_view raw) {
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    return "minecraft:" + std::string(raw);
}

RgbColor rgb_from_u32(std::uint32_t hex) noexcept {
    return RgbColor{
        static_cast<std::uint8_t>((hex >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((hex >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(hex & 0xFFU)
    };
}

std::optional<RgbColor> parse_color_field(const nlohmann::json& j) {
    if (j.is_number_integer()) {
        return rgb_from_u32(static_cast<std::uint32_t>(j.get<std::int64_t>()));
    }
    if (j.is_string()) {
        const std::string str = j.get<std::string>();
        std::string_view sv = str;
        if (!sv.empty() && sv.front() == '#') {
            sv.remove_prefix(1);
        }
        std::uint32_t hex = 0;
        const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), hex, 16);
        if (res.ec == std::errc{} && res.ptr == sv.data() + sv.size()) {
            return rgb_from_u32(hex);
        }
    }
    return std::nullopt;
}

std::optional<ClimateSpec> lookup_vanilla_fallback(std::string_view biome_id) {
    if (biome_id == "minecraft:plains" || biome_id == "minecraft:sunflower_plains") {
        return ClimateSpec{0.8f, 0.4f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:forest" || biome_id == "minecraft:flower_forest") {
        return ClimateSpec{0.7f, 0.8f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:birch_forest" || biome_id == "minecraft:old_growth_birch_forest") {
        return ClimateSpec{0.6f, 0.6f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:dark_forest") {
        return ClimateSpec{0.7f, 0.8f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), "dark_forest"};
    }
    if (biome_id == "minecraft:taiga" || biome_id == "minecraft:old_growth_pine_taiga" ||
        biome_id == "minecraft:old_growth_spruce_taiga") {
        return ClimateSpec{0.25f, 0.8f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:snowy_taiga" || biome_id == "minecraft:snowy_plains" ||
        biome_id == "minecraft:ice_spikes" || biome_id == "minecraft:frozen_peaks") {
        return ClimateSpec{0.0f, 0.5f, std::nullopt, std::nullopt, rgb_from_u32(0x3D57D6), ""};
    }
    if (biome_id == "minecraft:jungle" || biome_id == "minecraft:bamboo_jungle") {
        return ClimateSpec{0.95f, 0.9f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:desert" || biome_id == "minecraft:savanna" ||
        biome_id == "minecraft:savanna_plateau") {
        return ClimateSpec{2.0f, 0.0f, std::nullopt, std::nullopt, rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:badlands" || biome_id == "minecraft:wooded_badlands") {
        return ClimateSpec{2.0f, 0.0f, rgb_from_u32(0x90814D), rgb_from_u32(0x9E814D), rgb_from_u32(0x3F76E4), ""};
    }
    if (biome_id == "minecraft:swamp") {
        return ClimateSpec{0.8f, 0.9f, std::nullopt, rgb_from_u32(0x6A7039), rgb_from_u32(0x617B64), "swamp"};
    }
    if (biome_id == "minecraft:mangrove_swamp") {
        return ClimateSpec{0.8f, 0.9f, std::nullopt, rgb_from_u32(0x8DB127), rgb_from_u32(0x3A7A6A), "swamp"};
    }
    if (biome_id == "minecraft:cherry_grove") {
        return ClimateSpec{0.5f, 0.8f, rgb_from_u32(0xB6DB61), rgb_from_u32(0xB6DB61), rgb_from_u32(0x5DB7EF), ""};
    }
    if (biome_id == "minecraft:meadow") {
        return ClimateSpec{0.5f, 0.8f, std::nullopt, std::nullopt, rgb_from_u32(0x0E4ECF), ""};
    }
    if (biome_id == "minecraft:warm_ocean") {
        return ClimateSpec{0.5f, 0.5f, std::nullopt, std::nullopt, rgb_from_u32(0x43D5EE), ""};
    }
    if (biome_id == "minecraft:lukewarm_ocean") {
        return ClimateSpec{0.5f, 0.5f, std::nullopt, std::nullopt, rgb_from_u32(0x45ADF2), ""};
    }
    if (biome_id == "minecraft:cold_ocean") {
        return ClimateSpec{0.5f, 0.5f, std::nullopt, std::nullopt, rgb_from_u32(0x3D57D6), ""};
    }
    if (biome_id == "minecraft:frozen_ocean") {
        return ClimateSpec{0.0f, 0.5f, std::nullopt, std::nullopt, rgb_from_u32(0x3938C9), ""};
    }
    return std::nullopt;
}

} // namespace

BiomeColorRegistry::BiomeColorRegistry(const AssetVfs& vfs) : vfs_(vfs) {}
BiomeColorRegistry::~BiomeColorRegistry() = default;

void BiomeColorRegistry::clear_cache() {
    std::lock_guard lock(mutex_);
    cache_.clear();
    grass_map_ = Colormap{};
    foliage_map_ = Colormap{};
}

void BiomeColorRegistry::ensure_colormaps_locked() {
    auto load_one = [&](std::string_view vfs_path, Colormap& dst) {
        if (dst.loaded) {
            return;
        }
        dst.loaded = true;
        auto bytes = vfs_.read_bytes(vfs_path);
        if (!bytes) {
            return;
        }
        auto decoded = decode_png_texture(std::string(vfs_path), bytes.value());
        if (!decoded) {
            return;
        }
        dst.width = decoded.value().frame_width;
        dst.height = decoded.value().frame_height;
        dst.rgba = std::move(decoded.value().rgba_first_frame);
    };

    load_one("assets/minecraft/textures/colormap/grass.png", grass_map_);
    load_one("assets/minecraft/textures/colormap/foliage.png", foliage_map_);
}

RgbColor BiomeColorRegistry::sample_colormap(
    const Colormap& map,
    float temperature,
    float downfall,
    RgbColor fallback) noexcept {
    if (map.width <= 0 || map.height <= 0 || map.rgba.empty() ||
        !std::isfinite(temperature) || !std::isfinite(downfall)) {
        return fallback;
    }
    const float t = std::clamp(temperature, 0.0f, 1.0f);
    const float d = std::clamp(downfall, 0.0f, 1.0f) * t;
    const int x = std::clamp(static_cast<int>((1.0f - t) * static_cast<float>(map.width - 1)), 0, map.width - 1);
    const int y = std::clamp(static_cast<int>((1.0f - d) * static_cast<float>(map.height - 1)), 0, map.height - 1);

    const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(map.width) +
                             static_cast<std::size_t>(x)) * 4;
    if (idx + 2 >= map.rgba.size()) {
        return fallback;
    }
    return RgbColor{map.rgba[idx], map.rgba[idx + 1], map.rgba[idx + 2]};
}

BiomeColors BiomeColorRegistry::get_colors(std::string_view raw_biome_id) {
    const std::string biome_id = normalize_biome_id(raw_biome_id);
    std::lock_guard lock(mutex_);

    if (auto it = cache_.find(biome_id); it != cache_.end()) {
        return it->second;
    }

    ensure_colormaps_locked();

    ClimateSpec spec;
    if (auto fb = lookup_vanilla_fallback(biome_id)) {
        spec = std::move(*fb);
    }

    // Override from data/<ns>/worldgen/biome/<name>.json if present (modded & datapack biomes)
    const std::string json_path = resource_location_to_vfs_path(biome_id, "data", "worldgen/biome", ".json");
    if (auto text = vfs_.read_string(json_path)) {
        try {
            const auto j = nlohmann::json::parse(text.value());
            if (j.contains("temperature") && j["temperature"].is_number()) {
                const double d = j["temperature"].get<double>();
                if (std::isfinite(d)) {
                    spec.temperature = static_cast<float>(std::clamp(d, -10.0, 10.0));
                }
            }
            if (j.contains("downfall") && j["downfall"].is_number()) {
                const double d = j["downfall"].get<double>();
                if (std::isfinite(d)) {
                    spec.downfall = static_cast<float>(std::clamp(d, -10.0, 10.0));
                }
            }
            if (j.contains("effects") && j["effects"].is_object()) {
                const auto& eff = j["effects"];
                if (eff.contains("grass_color")) {
                    spec.grass_override = parse_color_field(eff["grass_color"]);
                }
                if (eff.contains("foliage_color")) {
                    spec.foliage_override = parse_color_field(eff["foliage_color"]);
                }
                if (eff.contains("water_color")) {
                    if (auto wc = parse_color_field(eff["water_color"])) {
                        spec.water = *wc;
                    }
                }
                if (eff.contains("grass_color_modifier") && eff["grass_color_modifier"].is_string()) {
                    spec.grass_modifier = eff["grass_color_modifier"].get<std::string>();
                }
            }
        } catch (...) {
            // Keep fallback climate spec on malformed biome JSON
        }
    }

    BiomeColors colors;
    colors.water = spec.water;

    if (spec.grass_override) {
        colors.grass = *spec.grass_override;
    } else {
        colors.grass = sample_colormap(grass_map_, spec.temperature, spec.downfall, colors.grass);
    }

    if (spec.grass_modifier == "dark_forest") {
        // Vanilla Dark Forest blend: ((rgb & 0xFEFEFE) + 0x28340A) >> 1
        colors.grass.r = static_cast<std::uint8_t>(((colors.grass.r & 0xFEU) + 0x28U) >> 1U);
        colors.grass.g = static_cast<std::uint8_t>(((colors.grass.g & 0xFEU) + 0x34U) >> 1U);
        colors.grass.b = static_cast<std::uint8_t>(((colors.grass.b & 0xFEU) + 0x0AU) >> 1U);
    } else if (spec.grass_modifier == "swamp") {
        colors.grass = rgb_from_u32(0x6A7039);
    }

    if (spec.foliage_override) {
        colors.foliage = *spec.foliage_override;
    } else {
        colors.foliage = sample_colormap(foliage_map_, spec.temperature, spec.downfall, colors.foliage);
    }

    cache_.emplace(biome_id, colors);
    return colors;
}

} // namespace mmep::assets
