// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/world/coords.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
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
    std::unordered_map<std::string, AtlasUvRect> uv_by_id;
};

// Готовая CPU-сцена для заливки в SDL_GPU (единый меш).
struct PackedVoxelScene {
    world::BlockPos origin{0, 0, 0};
    bool has_bounds = false;
    world::BlockPos bounds_min{0, 0, 0};
    world::BlockPos bounds_max{0, 0, 0};
    PackedTextureAtlas atlas;
    GpuBucketMesh opaque;
    GpuBucketMesh cutout;
    GpuBucketMesh translucent;
    std::size_t total_triangles = 0;
};

// Упакованный меш одного чанка для инкрементального обновления на GPU.
struct PackedChunkMesh {
    world::ChunkPos chunk_pos{0, 0};
    world::BlockPos origin{0, 0, 0};
    bool has_bounds = false;
    world::BlockPos bounds_min{0, 0, 0};
    world::BlockPos bounds_max{0, 0, 0};
    GpuBucketMesh opaque;
    GpuBucketMesh cutout;
    GpuBucketMesh translucent;
    std::size_t total_triangles = 0;

    [[nodiscard]] std::size_t estimated_gpu_bytes() const noexcept {
        return (opaque.vertices.size() + cutout.vertices.size() + translucent.vertices.size()) *
                   sizeof(GpuVoxelVertex) +
               (opaque.indices.size() + cutout.indices.size() + translucent.indices.size()) *
                   sizeof(std::uint32_t);
    }
};

// Почанковая CPU-сцена с общим текстурным атласом для быстрого инкрементального редактирования.
struct PackedChunkedScene {
    world::BlockPos bounds_min{0, 0, 0};
    world::BlockPos bounds_max{0, 0, 0};
    PackedTextureAtlas atlas;
    std::vector<PackedChunkMesh> chunks;
    std::size_t total_triangles = 0;
};

// Пакует MeshResult и его текстуры в единый pow2 RGBA8 атлас (с extruded gutter)
// и перемапливает UV всех 3 бакетов (Opaque / Cutout / Translucent).
[[nodiscard]] io::Result<PackedVoxelScene> pack_mesh_for_gpu(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    int gutter_px = 1);

// Пакует набор чанковых MeshResult в единый общий атлас и почанковые GPU-бакеты.
[[nodiscard]] io::Result<PackedChunkedScene> pack_chunk_meshes_for_gpu(
    world::BlockPos bounds_min,
    world::BlockPos bounds_max,
    const std::vector<std::pair<world::ChunkPos, mesher::MeshResult>>& chunk_meshes,
    assets::TextureRegistry& textures,
    int gutter_px = 1);

// Быстрый перемаппинг UV одного чанка с использованием уже загруженного на GPU атласа.
// Возвращает std::nullopt, если в чанке появилась новая текстура, которой нет в uv_by_id.
[[nodiscard]] std::optional<PackedChunkMesh> remap_chunk_mesh_with_atlas(
    world::ChunkPos chunk_pos,
    const mesher::MeshResult& mesh,
    const std::unordered_map<std::string, AtlasUvRect>& uv_by_id);

// Инкрементальный текстурный атлас фиксированного размера (по умолчанию 2048x2048 RGBA8 = 16 МиБ).
// Ранее выданные UV-координаты НИКОГДА не меняются при добавлении новых текстур,
// что позволяет стримить тысячи чанков на GPU малыми батчами без пересборки всей сцены.
class DynamicTextureAtlas {
public:
    struct DirtyRows {
        int y_start = 0;
        int y_height = 0;
        [[nodiscard]] bool valid() const noexcept { return y_height > 0; }
    };

    explicit DynamicTextureAtlas(int width = 2048, int height = 2048, int gutter_px = 8);

    void reset();

    [[nodiscard]] AtlasUvRect ensure_texture(
        const std::string& texture_id,
        assets::TextureRegistry& textures);

    [[nodiscard]] PackedChunkMesh pack_chunk_mesh(
        world::ChunkPos chunk_pos,
        const mesher::MeshResult& mesh,
        assets::TextureRegistry& textures);

    // Возвращает и сбрасывает диапазон строк атласа, изменённых с последнего вызова.
    [[nodiscard]] DirtyRows take_dirty_rows() noexcept;
    void mark_dirty_rows(int y0, int y1) noexcept;

    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }
    [[nodiscard]] std::size_t texture_count() const noexcept { return uv_by_id_.size(); }
    [[nodiscard]] const std::vector<std::uint8_t>& rgba() const noexcept { return rgba_; }
    [[nodiscard]] const std::unordered_map<std::string, AtlasUvRect>& uv_by_id() const noexcept {
        return uv_by_id_;
    }

private:
    struct Shelf {
        int y = 0;
        int height = 0;
        int cursor_x = 0;
    };

    AtlasUvRect allocate_and_blit(
        int tile_w,
        int tile_h,
        const std::uint8_t* tile_rgba,
        bool* out_allocated = nullptr);

    int width_ = 2048;
    int height_ = 2048;
    int gutter_px_ = 1;
    int next_shelf_y_ = 0;
    std::vector<Shelf> shelves_;
    std::vector<std::uint8_t> rgba_;
    std::vector<std::uint8_t> fallback_checker_;
    std::vector<std::uint8_t> solid_fallback_tile_;
    std::vector<std::uint8_t> barrier_fallback_tile_;
    AtlasUvRect fallback_uv_{};
    AtlasUvRect solid_fallback_uv_{};
    AtlasUvRect barrier_fallback_uv_{};
    std::unordered_map<std::string, AtlasUvRect> uv_by_id_;

    int dirty_y_min_ = 0;
    int dirty_y_max_ = 0;
};

// Вычисляет долю пикселей RGBA8 с alpha >= alpha_threshold (для тестов coverage-preserving мипмапов).
[[nodiscard]] float compute_alpha_coverage(
    const std::uint8_t* rgba,
    int width,
    int height,
    std::uint8_t alpha_threshold = 128) noexcept;

// Генерирует следующий мип-уровень (w/2 x h/2) с alpha-взвешенным усреднением цвета
// и сохранением альфа-покрытия Игнасио Кастаньо (исключает потемнение и рябь листвы/растений Cutout).
[[nodiscard]] std::vector<std::uint8_t> downsample_atlas_mip_rgba(
    const std::uint8_t* src_rgba,
    int src_w,
    int src_h,
    int max_block_size = 4);

} // namespace mmep::render
