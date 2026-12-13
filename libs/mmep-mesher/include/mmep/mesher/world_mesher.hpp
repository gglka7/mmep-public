// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/world/world_session.hpp"

namespace mmep::mesher {

struct MeshOptions {
    bool face_culling = true;
    bool cull_caves = false;       // BFS from sky/open air to strip isolated underground caves
    bool center_xz_origin = false; // If true, places local (0, 0, 0) at bottom-center of selection
    int biome_blend_radius = 2;    // 0 = sharp biome borders, 2 = 5x5 smooth biome blend
    bool include_fluids = true;    // Emit geometry for water, lava, waterlogged=true, seagrass/kelp
    bool emit_missing_cubes = true; // Emit fallback proxy cube for code-only modded blocks
};

// Generates clean, origin-relative 3D mesh batches for an arbitrary world box [min_pos..max_pos].
// Reads 1-block neighbor border outside the box for seamless Face Culling and biome blending.
[[nodiscard]] io::Result<MeshResult> mesh_world_box(
    world::WorldSession& session,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options = {});

} // namespace mmep::mesher
