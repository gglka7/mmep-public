// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"

#include <array>
#include <cstddef>
#include <filesystem>

namespace mmep::exporter {

struct ObjExportOptions {
    float scale = 1.0f;
    bool export_textures = true;      // Writes cropped first-frame PNGs to <out_dir>/textures/
    bool flip_v = true;               // Standard OBJ bottom-left UV origin for Blender
    bool split_groups_by_material = true;
    int rotate_y_turns = 0;           // 0..3 quarter turns CW around +Y (0/90/180/270 deg)
    bool up_axis_z = false;           // false = Y-up (Blender); true = Z-up (CAD/Unreal)
    std::array<float, 3> world_offset = {0.0f, 0.0f, 0.0f}; // Global tile offset in unscaled blocks
};

struct ObjExportStats {
    std::size_t vertices_written = 0;
    std::size_t quads_written = 0;
    std::size_t triangles_written = 0;
    std::size_t materials_written = 0;
    std::size_t textures_exported = 0;
};

// Exports MeshResult to Wavefront OBJ + MTL (+ optional textures/ subfolder).
// Compatible with Blender's native OBJ importer as well as MCprep / MiBlend workflows.
[[nodiscard]] io::Result<ObjExportStats> export_mesh_to_obj(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    const std::filesystem::path& obj_path,
    const ObjExportOptions& options = {});

} // namespace mmep::exporter
