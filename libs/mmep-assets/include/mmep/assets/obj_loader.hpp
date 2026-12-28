// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/block_model.hpp"
#include "mmep/io/result.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::assets {

// Parses Wavefront OBJ geometry (used by Forge/NeoForge modded block models)
// into triangulated ObjTriangle records. Supports negative indices, quads/polygons, and usemtl.
[[nodiscard]] io::Result<std::vector<ObjTriangle>> parse_wavefront_obj(
    std::string_view obj_text,
    bool flip_v = true);

// Extracts referenced `mtllib` filenames from a Wavefront OBJ document.
[[nodiscard]] std::vector<std::string> extract_obj_mtllibs(std::string_view obj_text);

// Parses Wavefront MTL material library mapping `newmtl <name>` -> `map_Kd <texture_ref>`.
[[nodiscard]] std::unordered_map<std::string, std::string> parse_wavefront_mtl(
    std::string_view mtl_text);

} // namespace mmep::assets
