// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/mesher/mesh_data.hpp"

#include <cstdint>
#include <string_view>

namespace mmep::exporter {

using GeometrySplitMode = mesher::GeometrySplitMode;

// Mineways-style texture export strategy shared across GLB and OBJ exporters.
enum class TextureExportMode : std::uint8_t {
    Atlas          = 0, // Packed RGBA texture atlas (embedded in GLB or external _atlas.png)
    IndividualPngs = 1, // Individual PNG per texture (OBJ textures/ or GLB per-texture images)
    SolidColors    = 2, // No textures: solid average RGBA color per material (baseColorFactor / Kd)
};

[[nodiscard]] inline std::string_view geometry_split_mode_name(GeometrySplitMode mode) noexcept {
    switch (mode) {
        case GeometrySplitMode::Monolithic:       return "monolithic";
        case GeometrySplitMode::SplitByMaterial:  return "material";
        case GeometrySplitMode::SplitByBlockType: return "block_type";
    }
    return "monolithic";
}

[[nodiscard]] inline std::string_view texture_export_mode_name(TextureExportMode mode) noexcept {
    switch (mode) {
        case TextureExportMode::Atlas:          return "atlas";
        case TextureExportMode::IndividualPngs: return "individual";
        case TextureExportMode::SolidColors:    return "solid";
    }
    return "atlas";
}

} // namespace mmep::exporter
