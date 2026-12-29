// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/export_options.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>

namespace mmep::exporter {

struct ObjExportOptions {
    float scale = 1.0f;
    bool export_textures = true;      // false forces TextureExportMode::SolidColors (backward compatible)
    bool flip_v = true;               // Standard OBJ bottom-left UV origin for Blender
    bool split_groups_by_material = true; // Emit `g <mat>` groups (in Monolithic keeps compatibility; false for pure monolithic)
    int rotate_y_turns = 0;           // 0..3 quarter turns CW around +Y (0/90/180/270 deg)
    bool up_axis_z = false;           // false = Y-up (Blender); true = Z-up (CAD/Unreal)
    GeometrySplitMode split_mode = GeometrySplitMode::Monolithic;         // Monolithic / SplitByMaterial / SplitByBlockType
    TextureExportMode texture_mode = TextureExportMode::IndividualPngs;   // Atlas / IndividualPngs / SolidColors
    int atlas_gutter_px = 4;          // Extruded gutter px when texture_mode == TextureExportMode::Atlas
    std::string textures_subdir = "textures"; // Relative texture folder name for IndividualPngs (collision-safe override)
    std::array<float, 3> world_offset = {0.0f, 0.0f, 0.0f}; // Global tile offset in unscaled blocks
};

struct ObjExportStats {
    std::size_t vertices_written = 0;
    std::size_t quads_written = 0;
    std::size_t triangles_written = 0;
    std::size_t materials_written = 0;
    std::size_t objects_written = 0;
    std::size_t textures_exported = 0;
    int atlas_width = 0;
    int atlas_height = 0;
};

// Exports MeshResult to Wavefront OBJ + MTL (+ Atlas / individual textures/ / solid colors).
// Compatible with Blender's native OBJ importer as well as MCprep / MiBlend workflows.
[[nodiscard]] io::Result<ObjExportStats> export_mesh_to_obj(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    const std::filesystem::path& obj_path,
    const ObjExportOptions& options = {});

} // namespace mmep::exporter
