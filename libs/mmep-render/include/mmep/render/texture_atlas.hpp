// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/world/coords.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mmep::render {

// Компактная 36-байтная вершина для GPU-буфера (1-в-1 с voxel.vert.glsl / voxel.vert.hlsl).
struct GpuVoxelVertex {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float normal[3] = {0.0f, 1.0f, 0.0f};
    float uv[2] = {0.0f, 0.0f};
    std::uint8_t color[4] = {255, 255, 255, 255};
};
static_assert(sizeof(GpuVoxelVertex) == 36, "GpuVoxelVertex must remain tightly packed (36 bytes)");

struct GpuBucketMesh {
    std::vector<GpuVoxelVertex> vertices;
    std::vector<std::uint32_t> indices;

    [[nodiscard]] bool empty() const noexcept { return indices.empty(); }
};

struct AtlasUvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float du = 1.0f;
    float dv = 1.0f;
};

struct PackedTextureAtlas {
    int width = 0;
    int height = 0;
    std::size_t texture_count = 0;
    std::vector<std::uint8_t> rgba; // width * height * 4 (RGBA8_UNORM)
    std::vector<AtlasUvRect> rects; // 1-to-1 с MeshResult::texture_ids
};

// Готовая CPU-сцена для заливки в SDL_GPU (максимум 3 draw call на всю геометрию мира).
struct PackedVoxelScene {
    world::BlockPos origin{0, 0, 0};
    PackedTextureAtlas atlas;
    GpuBucketMesh opaque;
    GpuBucketMesh cutout;
    GpuBucketMesh translucent;
    std::size_t total_triangles = 0;
};

// Пакует MeshResult и его текстуры в единый pow2 RGBA8 атлас (с extruded gutter)
// и перемапливает UV всех 3 бакетов (Opaque / Cutout / Translucent).
[[nodiscard]] io::Result<PackedVoxelScene> pack_mesh_for_gpu(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    int gutter_px = 1);

} // namespace mmep::render
