// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/world/coords.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mmep::mesher {

// Mineways-style geometry grouping mode for 3D exports (GLB / OBJ).
enum class GeometrySplitMode : std::uint8_t {
    Monolithic       = 0, // Combined mesh (single world object / alpha buckets)
    SplitByMaterial  = 1, // Separate mesh/object per material (texture)
    SplitByBlockType = 2, // Separate mesh/object per Minecraft block/entity ID
};

// GPU-API and exporter neutral vertex (positions are relative to MeshResult::origin).
// UV uses top-left origin [0..1] (native for SDL_GPU and glTF; OBJ exporter flips V).
struct MeshVertex {
    std::array<float, 3> pos = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> normal = {0.0f, 1.0f, 0.0f};
    std::array<float, 2> uv = {0.0f, 0.0f};
    std::array<std::uint8_t, 4> color = {255, 255, 255, 255}; // RGBA vertex tint (COLOR_0)
    std::uint8_t emissive = 0; // Self-illumination level 0..15 (lava, glowstone, torches, MC 1.21.11+ light_emission)
};

// Geometry batch sharing one texture, one transparency bucket, and (optionally) one block type.
struct MeshBatch {
    std::uint32_t texture_index = 0; // Index into MeshResult::texture_ids
    assets::AlphaClass bucket = assets::AlphaClass::Opaque;
    std::uint32_t block_type_index = 0; // Optional index into MeshResult::block_type_ids (when split_by_block_type is active)
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct MeshStats {
    std::size_t blocks_visited = 0;
    std::size_t non_air_blocks = 0;
    std::size_t missing_model_blocks = 0;
    std::size_t faces_emitted = 0;
    std::size_t faces_culled = 0;
    std::size_t total_triangles = 0;
    std::size_t entities_emitted = 0;
    std::map<std::string, std::size_t> missing_block_counts;
};

// Standalone animatable block / object exported as an individual node (e.g. Door, Chest, Lever)
// with its vertices expressed relative to pivot_local (which itself is relative to MeshResult::origin).
struct SeparatedMeshObject {
    std::string name;
    std::string category;
    world::BlockPos block_pos{0, 0, 0};
    std::array<float, 3> pivot_local = {0.0f, 0.0f, 0.0f};
    std::vector<MeshBatch> batches;
};

struct MeshResult {
    world::BlockPos origin{0, 0, 0};          // World block coordinate mapped to local (0, 0, 0)
    std::vector<std::string> texture_ids;     // Unique resolved texture IDs referenced by batches
    std::vector<std::string> block_type_ids;  // Unique block/entity IDs referenced by MeshBatch::block_type_index
    std::vector<MeshBatch> batches;
    std::vector<SeparatedMeshObject> separated_objects;
    MeshStats stats;
};

} // namespace mmep::mesher
