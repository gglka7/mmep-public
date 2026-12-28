// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mmep::render {

struct Map2DBuildOptions {
    // Ограничение стороны карты в чанках при масштабе 1:1 (128 чанков = 2048 px при 16 px/чанк; до 512)
    int max_chunks_per_axis = 128;
    // Максимальная сторона итоговой GPU-текстуры (пикселей) при адаптивном масштабировании больших миров
    int max_texture_dim = 4096;
    // Если true и мир шире max_chunks_per_axis, автоматически уменьшает разрешение (2/4/8/16 бл/пикс),
    // чтобы показать ВСЕ острова и регионы мира без обрезки (до 4096x4096 чанков!).
    bool fit_all_chunks_adaptive = true;
    // Для Незера (minecraft:the_nether) пропускаем потолок бедрока выше этого Y
    bool nether_mode = false;
    int nether_ceiling_y = 126;
    // Центр окна при обрезке экстремально огромных миров (> max_texture_dim * 16 блоков) или в режиме радиуса
    std::optional<world::ChunkPos> focus_chunk;
    // Опциональный режим радиуса вокруг focus_chunk (в чанках) для мгновенной 2D-карты на гигантских картах
    std::optional<int> max_radius_chunks;
    // Таблица сопоставления числовых ID -> строковые ID модовых блоков Forge 1.7.10-1.12.2 (из level.dat/FML)
    std::shared_ptr<const std::unordered_map<std::uint16_t, std::string>> legacy_fml_block_ids;
};

struct Map2DImage {
    static constexpr std::int16_t kEmptyHeight = std::numeric_limits<std::int16_t>::min();

    // Границы карты в координатах чанков (включительно)
    std::int32_t min_chunk_x = 0;
    std::int32_t min_chunk_z = 0;
    std::int32_t max_chunk_x = -1;
    std::int32_t max_chunk_z = -1;

    // Размеры RGBA8-изображения (при blocks_per_pixel==1: 16x16 пикс/чанк; при 2: 8x8; при 4: 4x4; при 8: 2x2; при 16: 1x1)
    int width = 0;
    int height = 0;
    int blocks_per_pixel = 1;

    std::size_t chunks_rendered = 0;
    std::size_t chunks_total = 0;
    std::int32_t min_surface_y = 0;
    std::int32_t max_surface_y = 0;

    // RGBA8_UNORM (width * height * 4); отсутствующие чанки имеют alpha = 0.
    // Пиксель (px, pz) соответствует блоку (min_chunk_x * 16 + px * blocks_per_pixel, min_chunk_z * 16 + pz * blocks_per_pixel).
    std::vector<std::uint8_t> rgba;

    // Высота поверхности Y для каждого пикселя (width * height), kEmptyHeight для пустых столбцов.
    std::vector<std::int16_t> heights;

    [[nodiscard]] bool empty() const noexcept {
        return width <= 0 || height <= 0 || rgba.empty();
    }

    [[nodiscard]] std::int32_t origin_block_x() const noexcept {
        return min_chunk_x * 16;
    }

    [[nodiscard]] std::int32_t origin_block_z() const noexcept {
        return min_chunk_z * 16;
    }

    [[nodiscard]] std::optional<std::int32_t> surface_y_at(
        std::int32_t world_x,
        std::int32_t world_z) const noexcept {
        if (empty() || heights.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
            return std::nullopt;
        }
        const int bpp = (blocks_per_pixel > 0) ? blocks_per_pixel : 1;
        const std::int64_t dx = static_cast<std::int64_t>(world_x) - static_cast<std::int64_t>(origin_block_x());
        const std::int64_t dz = static_cast<std::int64_t>(world_z) - static_cast<std::int64_t>(origin_block_z());
        if (dx < 0 || dz < 0) {
            return std::nullopt;
        }
        const std::int64_t lx = dx / bpp;
        const std::int64_t lz = dz / bpp;
        if (lx < 0 || lz < 0 || lx >= width || lz >= height) {
            return std::nullopt;
        }
        const std::int16_t h = heights[static_cast<std::size_t>(lz) * static_cast<std::size_t>(width) +
                                       static_cast<std::size_t>(lx)];
        if (h == kEmptyHeight) {
            return std::nullopt;
        }
        return static_cast<std::int32_t>(h);
    }
};

using Map2DProgressCallback = std::function<void(std::size_t done_chunks, std::size_t total_chunks)>;

// Строит 2D-карту напрямую по .mca файлам в region_dir без изменения LRU-кэша WorldSession.
// Полностью потокобезопасна для фонового потока при неизменном AssetVfs.
[[nodiscard]] io::Result<Map2DImage> build_world_map_2d_from_regions(
    const std::filesystem::path& region_dir,
    const std::vector<world::ChunkPos>& existing_chunks,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    const Map2DBuildOptions& options = {},
    const std::atomic<bool>* cancel_flag = nullptr,
    const Map2DProgressCallback& progress_cb = {});

// Строит 2D-карту поверх открытой WorldSession (отражает также несохраненные правки в памяти).
[[nodiscard]] io::Result<Map2DImage> build_world_map_2d(
    world::WorldSession& session,
    const std::vector<world::ChunkPos>& existing_chunks,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    const Map2DBuildOptions& options = {},
    const std::atomic<bool>* cancel_flag = nullptr,
    const Map2DProgressCallback& progress_cb = {});

} // namespace mmep::render
