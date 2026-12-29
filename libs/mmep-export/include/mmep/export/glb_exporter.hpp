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

namespace mmep::exporter {

struct GlbExportOptions {
    float scale = 1.0f;                  // 1.0 = 1 meter per block (Blender standard)
    int atlas_gutter_px = 4;             // Extruded 4px border around each tile to prevent mipmap/UV seam bleeding
    bool embed_textures = true;          // true = single self-contained .glb; false = external _atlas.png or textures/*.png
    bool double_sided_transparent = true; // Double-sided Cutout/Translucent (leaves, water, signs)
    int rotate_y_turns = 0;              // 0..3 quarter turns CW around +Y (0/90/180/270 deg)
    bool up_axis_z = false;              // false = Y-up (glTF/Blender); true = Z-up (CAD/Unreal: x, -z, y)
    GeometrySplitMode split_mode = GeometrySplitMode::Monolithic; // Monolithic / SplitByMaterial / SplitByBlockType
    TextureExportMode texture_mode = TextureExportMode::Atlas;    // Atlas / IndividualPngs / SolidColors
    std::array<float, 3> root_translation = {0.0f, 0.0f, 0.0f};   // Global tile offset in unscaled blocks (for seamless split-tile exports)
};

struct GlbExportStats {
    std::size_t vertices_written = 0;
    std::size_t triangles_written = 0;
    std::size_t materials_written = 0;
    std::size_t objects_written = 0;
    std::size_t textures_packed = 0;
    int atlas_width = 0;
    int atlas_height = 0;
    std::size_t glb_bytes = 0;
};

// Exports MeshResult to a Khronos glTF 2.0 binary (.glb) file with:
// - Texture mode: shelf-packed RGBA atlas / individual PNGs / solid average colors,
// - Geometry split mode: Monolithic / Split by Material / Split by Block Type,
// - Y-up or Z-up orientation & 0/90/180/270 deg Y rotation,
// - NEAREST/Closest sampler (zero blur in Blender out of the box),
// - Linear 16-bit normalized COLOR_0 biome vertex colors when tinted.
[[nodiscard]] io::Result<GlbExportStats> export_mesh_to_glb(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    const std::filesystem::path& glb_path,
    const GlbExportOptions& options = {});

} // namespace mmep::exporter
