// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/block_model.hpp"
#include "mmep/io/result.hpp"

#include <string_view>
#include <vector>

namespace mmep::assets {

// Parses Wavefront OBJ geometry (used by Forge/NeoForge modded block models)
// into triangulated ObjTriangle records. Supports negative indices, quads/polygons, and usemtl.
[[nodiscard]] io::Result<std::vector<ObjTriangle>> parse_wavefront_obj(
    std::string_view obj_text,
    bool flip_v = true);

} // namespace mmep::assets
