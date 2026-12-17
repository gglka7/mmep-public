// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"
#include "app_state_internal.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>

namespace mmep::desktop {
using namespace mmep::desktop::detail;

void AppState::remesh_dirty_bounds(
    mmep::world::BlockPos dirty_lo,
    mmep::world::BlockPos dirty_hi,
    bool quiet_log) {
    if (!has_loaded_3d_scene || session == nullptr || vfs == nullptr) {
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        return;
    }

    // Расширяем загруженный диапазон Y, если правки вышли выше/ниже текущего потолка сцены
    const std::int32_t edit_min_y = std::min(dirty_lo.y, dirty_hi.y);
    const std::int32_t edit_max_y = std::max(dirty_lo.y, dirty_hi.y);
    if (has_loaded_3d_bounds) {
        loaded_3d_min.y = std::min(loaded_3d_min.y, edit_min_y);
        loaded_3d_max.y = std::max(loaded_3d_max.y, edit_max_y);
    }
    world_bounds_min_y = std::min(world_bounds_min_y, edit_min_y);
    world_bounds_max_y = std::max(world_bounds_max_y, edit_max_y);

    const std::int32_t cx0 = mmep::world::block_to_chunk(std::min(dirty_lo.x, dirty_hi.x));
    const std::int32_t cx1 = mmep::world::block_to_chunk(std::max(dirty_lo.x, dirty_hi.x));
    const std::int32_t cz0 = mmep::world::block_to_chunk(std::min(dirty_lo.z, dirty_hi.z));
    const std::int32_t cz1 = mmep::world::block_to_chunk(std::max(dirty_lo.z, dirty_hi.z));

    std::vector<mmep::world::ChunkPos> dirty_chunks;
    if (!loaded_3d_chunks.empty()) {
        // Если диапазон правок большой — фильтруем по уже загруженным чанкам O(|loaded|) без перебора пустоты
        const std::int64_t rect_area =
            static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);
        if (rect_area <= 0) {
            return;
        }
        if (static_cast<std::size_t>(rect_area) > loaded_3d_chunks.size()) {
            for (const auto& c : loaded_3d_chunks) {
                if (c.x >= cx0 - 1 && c.x <= cx1 + 1 && c.z >= cz0 - 1 && c.z <= cz1 + 1) {
                    dirty_chunks.push_back(c);
                }
            }
        } else {
            dirty_chunks.reserve(static_cast<std::size_t>(rect_area));
            for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                    dirty_chunks.push_back(mmep::world::ChunkPos{cx, cz});
                }
            }
        }
    } else {
        const std::int32_t x0 = std::max(loaded_3d_min.x, std::min(dirty_lo.x, dirty_hi.x));
        const std::int32_t x1 = std::min(loaded_3d_max.x, std::max(dirty_lo.x, dirty_hi.x));
        const std::int32_t z0 = std::max(loaded_3d_min.z, std::min(dirty_lo.z, dirty_hi.z));
        const std::int32_t z1 = std::min(loaded_3d_max.z, std::max(dirty_lo.z, dirty_hi.z));
        if (x0 > x1 || z0 > z1) {
            return;
        }
        const std::int32_t lcx0 = mmep::world::block_to_chunk(x0);
        const std::int32_t lcx1 = mmep::world::block_to_chunk(x1);
        const std::int32_t lcz0 = mmep::world::block_to_chunk(z0);
        const std::int32_t lcz1 = mmep::world::block_to_chunk(z1);
        for (std::int32_t cz = lcz0; cz <= lcz1; ++cz) {
            for (std::int32_t cx = lcx0; cx <= lcx1; ++cx) {
                dirty_chunks.push_back(mmep::world::ChunkPos{cx, cz});
            }
        }
    }

    remesh_chunks_incremental(dirty_chunks, quiet_log);
}

void AppState::remesh_chunks_incremental(
    const std::vector<mmep::world::ChunkPos>& dirty_chunks,
    bool quiet_log) {
    if (!has_loaded_3d_scene || session == nullptr || vfs == nullptr || dirty_chunks.empty()) {
        return;
    }

    // Coalescing при зажатой кисти: если 3D-воркер ещё обрабатывает предыдущий мазок,
    // накапливаем грязные чанки в очереди и отдадим их одним батчем без прерывания потока!
    if (is_streaming_3d_running()) {
        for (const auto& c : dirty_chunks) {
            queued_incremental_remesh_.insert(c);
        }
        return;
    }
    if (is_job_running()) {
        return;
    }

    // Собираем только реально загруженные чанки (сами затронутые + 1 кольцо соседей для face-culling)
    std::set<mmep::world::ChunkPos> target_set;
    if (!loaded_3d_chunks.empty()) {
        for (const auto& c : dirty_chunks) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const mmep::world::ChunkPos np{c.x + dx, c.z + dz};
                    if (loaded_3d_chunks.contains(np)) {
                        target_set.insert(np);
                    }
                }
            }
        }
    } else {
        const std::int32_t min_cx = mmep::world::block_to_chunk(loaded_3d_min.x);
        const std::int32_t max_cx = mmep::world::block_to_chunk(loaded_3d_max.x);
        const std::int32_t min_cz = mmep::world::block_to_chunk(loaded_3d_min.z);
        const std::int32_t max_cz = mmep::world::block_to_chunk(loaded_3d_max.z);
        for (const auto& c : dirty_chunks) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const mmep::world::ChunkPos np{c.x + dx, c.z + dz};
                    if (np.x >= min_cx && np.x <= max_cx && np.z >= min_cz && np.z <= max_cz) {
                        target_set.insert(np);
                    }
                }
            }
        }
    }

    if (target_set.empty()) {
        return;
    }

    std::vector<mmep::world::ChunkPos> targets(target_set.begin(), target_set.end());

    // Для крупных инкрементальных правок (> 16 чанков) обновляем ТОЛЬКО затронутые чанки в многопотоке
    // без сброса всей 3D-сцены и без пересборки остальных тысяч чанков!
    if (streaming_scene_initialized && streaming_atlas_ != nullptr && targets.size() > 16) {
        const double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
        const double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
        const mmep::world::ChunkPos center_chunk{
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
        };
        std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
            const std::int64_t da =
                static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
                static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
            const std::int64_t db =
                static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
                static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
            return (da != db) ? (da < db) : (a < b);
        });
        const mmep::world::BlockPos clip_lo = active_scene_clip_xz
            ? active_scene_clip_lo
            : mmep::world::BlockPos{loaded_3d_min.x, world_bounds_min_y, loaded_3d_min.z};
        const mmep::world::BlockPos clip_hi = active_scene_clip_xz
            ? active_scene_clip_hi
            : mmep::world::BlockPos{loaded_3d_max.x, world_bounds_max_y, loaded_3d_max.z};
        start_streaming_3d_chunks(
            std::move(targets),
            {},
            clip_lo,
            clip_hi,
            active_scene_clip_xz,
            false,
            center_chunk,
            active_scene_surface_only,
            quiet_log);
        return;
    }

    if (!streaming_scene_initialized && active_atlas_uvs.empty()) {
        start_viewport_mesh_job_for_bounds(loaded_3d_min, loaded_3d_max);
        return;
    }

    ensure_editor_asset_caches();
    if (!editor_models_ || !editor_textures_ || !editor_biomes_) {
        return;
    }

    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    mmep::mesher::MeshOptions v_opts = mesh_options;
    v_opts.surface_only = active_scene_surface_only;
    v_opts.surface_skip_nether_ceiling = is_nether;
    if (is_nether && v_opts.surface_only) {
        v_opts.surface_margin_below = std::max(v_opts.surface_margin_below, 6);
    }
    v_opts.cull_caves = false;
    v_opts.center_xz_origin = false;

    std::vector<mmep::render::PackedChunkMesh> updates;
    updates.reserve(targets.size());
    bool needs_atlas_rebuild = false;

    for (const auto& cpos : targets) {
        mmep::world::BlockPos c_lo{};
        mmep::world::BlockPos c_hi{};
        if (active_scene_clip_xz) {
            c_lo = mmep::world::BlockPos{
                std::max(active_scene_clip_lo.x, cpos.x * 16),
                active_scene_clip_lo.y,
                std::max(active_scene_clip_lo.z, cpos.z * 16),
            };
            c_hi = mmep::world::BlockPos{
                std::min(active_scene_clip_hi.x, cpos.x * 16 + 15),
                active_scene_clip_hi.y,
                std::min(active_scene_clip_hi.z, cpos.z * 16 + 15),
            };
        } else {
            std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
            if (!probe_chunk_non_air_y(*session, cpos, is_nether, c_min_y, c_max_y)) {
                // Чанк полностью очищен до воздуха — отправляем пустой PackedChunkMesh, чтобы очистить GPU-буфер
                mmep::render::PackedChunkMesh empty_chunk{};
                empty_chunk.chunk_pos = cpos;
                empty_chunk.origin = {cpos.x * 16, 0, cpos.z * 16};
                empty_chunk.has_bounds = false;
                updates.push_back(std::move(empty_chunk));
                continue;
            }
            c_lo = mmep::world::BlockPos{cpos.x * 16, c_min_y, cpos.z * 16};
            c_hi = mmep::world::BlockPos{cpos.x * 16 + 15, c_max_y, cpos.z * 16 + 15};
        }

        auto mesh_res = mmep::mesher::mesh_world_box(
            *session, *editor_models_, *editor_textures_, *editor_biomes_, c_lo, c_hi, v_opts);
        if (!mesh_res) {
            continue;
        }

        if (streaming_scene_initialized && streaming_atlas_ != nullptr) {
            updates.push_back(streaming_atlas_->pack_chunk_mesh(
                cpos, mesh_res.value(), *editor_textures_));
        } else {
            auto remapped = mmep::render::remap_chunk_mesh_with_atlas(
                cpos, mesh_res.value(), active_atlas_uvs);
            if (!remapped.has_value()) {
                needs_atlas_rebuild = true;
                break;
            }
            updates.push_back(std::move(*remapped));
        }
    }

    if (needs_atlas_rebuild) {
        start_viewport_mesh_job_for_bounds(loaded_3d_min, loaded_3d_max);
        return;
    }

    if (streaming_scene_initialized && streaming_atlas_ != nullptr) {
        Stream3DBatch patch{};
        patch.reset_scene = false;
        patch.atlas_w = streaming_atlas_->width();
        patch.atlas_h = streaming_atlas_->height();
        patch.atlas_texture_count = streaming_atlas_->texture_count();
        const auto dirty = streaming_atlas_->take_dirty_rows();
        if (dirty.valid()) {
            patch.dirty_y_start = dirty.y_start;
            patch.dirty_y_height = dirty.y_height;
            const std::size_t row_bytes = static_cast<std::size_t>(streaming_atlas_->width()) * 4ULL;
            const std::size_t off = static_cast<std::size_t>(dirty.y_start) * row_bytes;
            const std::size_t len = static_cast<std::size_t>(dirty.y_height) * row_bytes;
            patch.atlas_rgba_slice.assign(
                streaming_atlas_->rgba().begin() + static_cast<std::ptrdiff_t>(off),
                streaming_atlas_->rgba().begin() + static_cast<std::ptrdiff_t>(off + len));
        }
        patch.chunks = std::move(updates);
        {
            std::lock_guard lock(job.mutex);
            job.stream_batches.push_back(std::move(patch));
        }
        return;
    }

    for (auto& u : updates) {
        pending_chunk_updates.push_back(std::move(u));
    }
}

void AppState::start_mesh_preview_job() {
    start_viewport_mesh_job();
}

void AppState::start_viewport_mesh_job() {
    const auto [lo, hi] = normalized_selection();
    start_viewport_mesh_job_for_bounds(lo, hi);
}

void AppState::start_viewport_mesh_around_camera(bool incremental_follow) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед загрузкой 3D-сцены.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }
    if (incremental_follow && is_job_running()) {
        return;
    }

    // Определяем опорную точку камеры/карты (в блоках)
    double ref_x = 0.0;
    double ref_z = 0.0;
    if (viewport_mode == ViewportMode::Map2D) {
        ref_x = map_2d_view.center_x;
        ref_z = map_2d_view.center_z;
    } else if (camera.is_ortho()) {
        ref_x = camera.iso_target().x;
        ref_z = camera.iso_target().z;
    } else {
        ref_x = camera.position().x;
        ref_z = camera.position().z;
    }

    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    const int radius = std::clamp(stream_radius_chunks, 4, 128);
    ensure_regions_indexed_around(center_chunk, std::max(2, (radius + 31) / 32 + 1));
    const std::int64_t r2 = static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
    const int evict_radius = radius + 3;
    const std::int64_t evict_r2 =
        static_cast<std::int64_t>(evict_radius) * static_cast<std::int64_t>(evict_radius);

    const bool can_incremental = incremental_follow && streaming_scene_initialized && streaming_atlas_ != nullptr;

    std::vector<mmep::world::ChunkPos> targets;
    if (!world_existing_chunks.empty()) {
        for (const auto& c : world_existing_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
            if (dx * dx + dz * dz <= r2) {
                if (!can_incremental || loaded_3d_chunks.find(c) == loaded_3d_chunks.end()) {
                    targets.push_back(c);
                }
            }
        }
    } else {
        const int fallback_r = std::min(radius, 8);
        for (int dz = -fallback_r; dz <= fallback_r; ++dz) {
            for (int dx = -fallback_r; dx <= fallback_r; ++dx) {
                if (dx * dx + dz * dz <= fallback_r * fallback_r) {
                    const mmep::world::ChunkPos c{center_chunk.x + dx, center_chunk.z + dz};
                    if (!can_incremental || loaded_3d_chunks.find(c) == loaded_3d_chunks.end()) {
                        targets.push_back(c);
                    }
                }
            }
        }
    }

    std::vector<mmep::world::ChunkPos> evict;
    if (can_incremental) {
        for (const auto& c : loaded_3d_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
            if (dx * dx + dz * dz > evict_r2) {
                evict.push_back(c);
            }
        }
        if (targets.empty() && evict.empty()) {
            last_stream_center_chunk = center_chunk;
            has_stream_center = true;
            return;
        }
    }

    if (targets.empty() && !can_incremental) {
        log_status(
            StatusSeverity::Warning,
            "В радиусе " + std::to_string(radius) + " чанков вокруг камеры (" +
                std::to_string(center_chunk.x) + "," + std::to_string(center_chunk.z) +
                ") нет сгенерированных чанков.");
        return;
    }

    // Спиральная сортировка от ближайших к камере к дальним
    std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        if (da != db) {
            return da < db;
        }
        return a < b;
    });

    std::int32_t min_cx = targets.empty() ? center_chunk.x : targets.front().x;
    std::int32_t max_cx = min_cx;
    std::int32_t min_cz = targets.empty() ? center_chunk.z : targets.front().z;
    std::int32_t max_cz = min_cz;
    for (const auto& c : targets) {
        min_cx = std::min(min_cx, c.x);
        max_cx = std::max(max_cx, c.x);
        min_cz = std::min(min_cz, c.z);
        max_cz = std::max(max_cz, c.z);
    }

    const mmep::world::BlockPos clip_lo{
        min_cx * 16,
        world_bounds_min_y,
        min_cz * 16,
    };
    const mmep::world::BlockPos clip_hi{
        max_cx * 16 + 15,
        world_bounds_max_y,
        max_cz * 16 + 15,
    };

    if (!can_incremental) {
        active_scene_whole_world = false;
    }
    start_streaming_3d_chunks(
        std::move(targets),
        std::move(evict),
        clip_lo,
        clip_hi,
        false,
        !can_incremental,
        center_chunk,
        false);
}

void AppState::start_viewport_mesh_whole_world_surface() {
    if (session == nullptr || vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед загрузкой 3D-сцены.");
        return;
    }
    if (world_existing_chunks.empty()) {
        log_status(StatusSeverity::Warning, "В текущем измерении не найдено сгенерированных чанков.");
        return;
    }

    double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
    double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
    if (viewport_mode == ViewportMode::Map2D) {
        ref_x = map_2d_view.center_x;
        ref_z = map_2d_view.center_z;
    }
    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };
    ensure_regions_indexed_around(center_chunk, 8);

    std::vector<mmep::world::ChunkPos> targets = world_existing_chunks;
    auto dist_cmp = [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        return (da != db) ? (da < db) : (a < b);
    };
    const std::size_t whole_world_cap = settings.enable_distant_lod ? 32768ULL : 8192ULL;
    if (targets.size() > whole_world_cap) {
        std::nth_element(
            targets.begin(),
            targets.begin() + static_cast<std::ptrdiff_t>(whole_world_cap),
            targets.end(),
            dist_cmp);
        targets.resize(whole_world_cap);
    }
    std::sort(targets.begin(), targets.end(), dist_cmp);

    std::int32_t min_cx = targets.front().x;
    std::int32_t max_cx = targets.front().x;
    std::int32_t min_cz = targets.front().z;
    std::int32_t max_cz = targets.front().z;
    for (const auto& c : targets) {
        min_cx = std::min(min_cx, c.x);
        max_cx = std::max(max_cx, c.x);
        min_cz = std::min(min_cz, c.z);
        max_cz = std::max(max_cz, c.z);
    }

    const mmep::world::BlockPos clip_lo{
        min_cx * 16,
        world_bounds_min_y,
        min_cz * 16,
    };
    const mmep::world::BlockPos clip_hi{
        max_cx * 16 + 15,
        world_bounds_max_y,
        max_cz * 16 + 15,
    };
    active_scene_whole_world = true;
    start_streaming_3d_chunks(
        std::move(targets),
        {},
        clip_lo,
        clip_hi,
        false,
        true,
        center_chunk,
        true);
}

void AppState::maybe_trigger_auto_camera_stream() {
    if (!stream_auto_follow_camera ||
        !streaming_scene_initialized ||
        session == nullptr ||
        viewport_mode == ViewportMode::Map2D ||
        is_job_running() ||
        has_pending_stream_batches()) {
        return;
    }

    const double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
    const double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
    const mmep::world::ChunkPos cur_c{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    if (!has_stream_center ||
        std::abs(cur_c.x - last_stream_center_chunk.x) >= 2 ||
        std::abs(cur_c.z - last_stream_center_chunk.z) >= 2) {
        start_viewport_mesh_around_camera(true);
    }
}

void AppState::start_viewport_mesh_job_for_bounds(
    mmep::world::BlockPos raw_lo,
    mmep::world::BlockPos raw_hi) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед расчетом геометрии.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }

    const mmep::world::BlockPos lo{
        std::min(raw_lo.x, raw_hi.x),
        std::min(raw_lo.y, raw_hi.y),
        std::min(raw_lo.z, raw_hi.z),
    };
    const mmep::world::BlockPos hi{
        std::max(raw_lo.x, raw_hi.x),
        std::max(raw_lo.y, raw_hi.y),
        std::max(raw_lo.z, raw_hi.z),
    };

    const std::int32_t cx0 = mmep::world::block_to_chunk(lo.x);
    const std::int32_t cx1 = mmep::world::block_to_chunk(hi.x);
    const std::int32_t cz0 = mmep::world::block_to_chunk(lo.z);
    const std::int32_t cz1 = mmep::world::block_to_chunk(hi.z);

    // Опорный чанк для спиральной прогрузки: камера (если внутри области) или центр выделения
    double ref_x = (static_cast<double>(lo.x) + static_cast<double>(hi.x)) * 0.5;
    double ref_z = (static_cast<double>(lo.z) + static_cast<double>(hi.z)) * 0.5;
    if (viewport_mode != ViewportMode::Map2D) {
        const double cam_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
        const double cam_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
        if (cam_x >= static_cast<double>(lo.x) && cam_x <= static_cast<double>(hi.x) &&
            cam_z >= static_cast<double>(lo.z) && cam_z <= static_cast<double>(hi.z)) {
            ref_x = cam_x;
            ref_z = cam_z;
        }
    }
    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    // Фильтруем ТОЛЬКО реально существующие чанки внутри выделения (не обходим пустоту!)
    std::vector<mmep::world::ChunkPos> targets;
    if (!world_existing_chunks.empty()) {
        for (const auto& c : world_existing_chunks) {
            if (c.x >= cx0 && c.x <= cx1 && c.z >= cz0 && c.z <= cz1) {
                targets.push_back(c);
            }
        }
    } else {
        const std::int64_t span_x = static_cast<std::int64_t>(cx1) - cx0 + 1;
        const std::int64_t span_z = static_cast<std::int64_t>(cz1) - cz0 + 1;
        if (span_x > 0 && span_z > 0 && span_x * span_z <= 1024) {
            targets.reserve(static_cast<std::size_t>(span_x * span_z));
            for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                    targets.push_back(mmep::world::ChunkPos{cx, cz});
                }
            }
        }
    }

    if (targets.empty()) {
        log_status(StatusSeverity::Warning, "В выделенной области нет существующих чанков.");
        return;
    }

    // Сортируем спиралью от ближайших к центру/камере к дальним
    std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        if (da != db) {
            return da < db;
        }
        return a < b;
    });

    active_scene_whole_world = false;
    start_streaming_3d_chunks(
        std::move(targets),
        {},
        lo,
        hi,
        true,
        true,
        center_chunk,
        false);
}

void AppState::start_streaming_3d_chunks(
    std::vector<mmep::world::ChunkPos> sorted_targets,
    std::vector<mmep::world::ChunkPos> evict_chunks,
    mmep::world::BlockPos clip_lo,
    mmep::world::BlockPos clip_hi,
    bool clip_xz_to_box,
    bool reset_scene,
    mmep::world::ChunkPos center_chunk,
    bool force_surface_only,
    bool quiet_log) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
            return;
        }
    }

    ensure_streaming_atlas();
    if (reset_scene) {
        streaming_atlas_->reset();
        loaded_3d_chunks.clear();
        queued_incremental_remesh_.clear();
        has_loaded_3d_bounds = false;
        streaming_scene_initialized = false;
        request_clear_gpu_scene = false;
    }

    const std::size_t total_targets = sorted_targets.size();
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    mmep::mesher::MeshOptions m_opts = mesh_options;
    const bool auto_surface =
        (settings.auto_surface_threshold_chunks > 0 &&
         total_targets > static_cast<std::size_t>(settings.auto_surface_threshold_chunks));
    if (surface_render_mode == SurfaceRenderMode::ForceFullCaves) {
        m_opts.surface_only = false;
    } else if (surface_render_mode == SurfaceRenderMode::ForceSurface) {
        m_opts.surface_only = true;
    } else {
        m_opts.surface_only =
            force_surface_only || mesh_options.surface_only ||
            (reset_scene ? auto_surface : active_scene_surface_only);
    }
    m_opts.surface_skip_nether_ceiling = is_nether;
    if (m_opts.surface_only) {
        m_opts.surface_margin_below = std::max(m_opts.surface_margin_below, 8);
    }
    if (reset_scene) {
        active_scene_surface_only = m_opts.surface_only;
        active_scene_clip_xz = clip_xz_to_box;
        active_scene_clip_lo = clip_lo;
        active_scene_clip_hi = clip_hi;
    }
    // В режиме «Полн. (пещеры)» НЕ вырезаем замкнутые пещеры, чтобы подземелья всегда были видны полностью!
    // В режиме Авто — отключаем cull_caves для <=64 чанков и включаем для крупных сцен без surface_only.
    m_opts.cull_caves =
        !m_opts.surface_only &&
        (surface_render_mode != SurfaceRenderMode::ForceFullCaves) &&
        (stream_cull_caves_auto && total_targets > 64);
    m_opts.center_xz_origin = false;

    const bool use_distant_lod =
        reset_scene && !clip_xz_to_box && settings.enable_distant_lod &&
        (surface_render_mode != SurfaceRenderMode::ForceFullCaves) &&
        (total_targets > 64);
    const int lod_dist_chunks = std::clamp(settings.lod_distance_chunks, 8, 64);

    const unsigned int workers = resolved_worker_thread_count();
    const std::size_t max_gpu_bytes =
        std::clamp<std::size_t>(stream_max_gpu_mb, 128, 131072) * 1024ULL * 1024ULL;
    const std::uint64_t soft_rss_budget =
        (safe_rss_budget_bytes > 0) ? safe_rss_budget_bytes : compute_safe_rss_budget_bytes();

    mmep::world::WorldSession* session_ptr = session.get();
    const std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;
    mmep::render::DynamicTextureAtlas* atlas_ptr = streaming_atlas_.get();

    last_stream_center_chunk = center_chunk;
    has_stream_center = true;
    pending_chunk_updates.clear();

    if (!quiet_log) {
        spdlog::info(
            "3D-стриминг старт ({} пот.): чанков={}, выгрузка={}, центр=({},{}), surface_only={}, cull_caves={}, лимит VRAM={} МиБ, мягкий лимит RAM={} МиБ",
            workers,
            total_targets,
            evict_chunks.size(),
            center_chunk.x,
            center_chunk.z,
            m_opts.surface_only ? "on" : "off",
            m_opts.cull_caves ? "on" : "off",
            max_gpu_bytes / (1024ULL * 1024ULL),
            soft_rss_budget / (1024ULL * 1024ULL));
    }

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = true;
        job.is_bulk_edit = false;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = total_targets;
        job.stage = quiet_log
            ? "Обновление 3D..."
            : ("3D-прогрузка (" + std::to_string(workers) + " пот.): 0 / " +
               std::to_string(total_targets) + " чанков...");
    }

    worker_thread_ = std::thread([this,
                                  session_ptr,
                                  is_nether,
                                  vfs_snap,
                                  atlas_ptr,
                                  targets = std::move(sorted_targets),
                                  evict = std::move(evict_chunks),
                                  clip_lo,
                                  clip_hi,
                                  clip_xz_to_box,
                                  reset_scene,
                                  center_chunk,
                                  use_distant_lod,
                                  lod_dist_chunks,
                                  quiet_log,
                                  m_opts,
                                  workers,
                                  max_gpu_bytes,
                                  soft_rss_budget]() mutable {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::TextureRegistry textures(*vfs_snap);

        // Разделяем чанки на детальные (ближние к камере) и дальние LOD (группируются в супер-чанки 4x4)
        std::vector<mmep::world::ChunkPos> near_targets;
        std::vector<mmep::world::ChunkPos> far_targets;
        if (use_distant_lod) {
            const std::int64_t lod_r2 =
                static_cast<std::int64_t>(lod_dist_chunks) * static_cast<std::int64_t>(lod_dist_chunks);
            near_targets.reserve(std::min<std::size_t>(targets.size(), 4096ULL));
            far_targets.reserve(targets.size());
            for (const auto& c : targets) {
                const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
                const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
                if (dx * dx + dz * dz <= lod_r2) {
                    near_targets.push_back(c);
                } else {
                    far_targets.push_back(c);
                }
            }
        } else {
            near_targets = std::move(targets);
        }
        const std::size_t total_chunk_count = near_targets.size() + far_targets.size();

        // По одному кэширующему ModelResolver + BiomeColorRegistry на поток (0 блокировок при мешинге!)
        const std::size_t n_threads = std::max<std::size_t>(1ULL, static_cast<std::size_t>(workers));
        std::vector<std::unique_ptr<mmep::assets::ModelResolver>> worker_models;
        std::vector<std::unique_ptr<mmep::assets::BiomeColorRegistry>> worker_biomes;
        worker_models.reserve(n_threads);
        worker_biomes.reserve(n_threads);
        for (std::size_t ti = 0; ti < n_threads; ++ti) {
            worker_models.push_back(std::make_unique<mmep::assets::ModelResolver>(*vfs_snap));
            worker_biomes.push_back(std::make_unique<mmep::assets::BiomeColorRegistry>(*vfs_snap));
        }

        mmep::mesher::MeshStats agg_stats{};
        std::size_t done_chunks = 0;
        std::size_t accumulated_gpu_bytes = 0;
        bool sent_first_batch = false;
        bool stopped_by_cancel = false;
        bool stopped_by_vram_guard = false;
        bool stopped_by_ram_guard = false;
        std::string error_msg;

        std::vector<mmep::render::PackedChunkMesh> batch_chunks;
        batch_chunks.reserve(32);
        std::vector<mmep::render::PackedChunkMesh> batch_lod_chunks;
        batch_lod_chunks.reserve(16);
        std::vector<mmep::world::ChunkPos> batch_lod_covered;
        batch_lod_covered.reserve(256);
        bool batch_has_y = false;
        std::int32_t batch_min_y = std::numeric_limits<std::int32_t>::max();
        std::int32_t batch_max_y = std::numeric_limits<std::int32_t>::min();

        auto flush_batch = [&](bool force_reset_if_first) {
            const bool is_reset = force_reset_if_first && !sent_first_batch && reset_scene;
            const bool has_evict = !sent_first_batch && !evict.empty();
            if (!is_reset && !has_evict && batch_chunks.empty() && batch_lod_chunks.empty()) {
                return;
            }

            Stream3DBatch sb{};
            sb.reset_scene = is_reset;
            sb.has_y_bounds = batch_has_y;
            sb.atlas_w = atlas_ptr->width();
            sb.atlas_h = atlas_ptr->height();
            sb.origin = clip_lo;
            sb.bounds_min = clip_lo;
            sb.bounds_max = clip_hi;
            if (batch_has_y) {
                sb.bounds_min.y = batch_min_y;
                sb.bounds_max.y = batch_max_y;
            }
            sb.atlas_texture_count = atlas_ptr->texture_count();

            const auto dirty = atlas_ptr->take_dirty_rows();
            if (is_reset) {
                sb.atlas_rgba_slice = atlas_ptr->rgba();
            } else if (dirty.valid()) {
                sb.dirty_y_start = dirty.y_start;
                sb.dirty_y_height = dirty.y_height;
                const std::size_t row_bytes = static_cast<std::size_t>(atlas_ptr->width()) * 4ULL;
                const std::size_t off = static_cast<std::size_t>(dirty.y_start) * row_bytes;
                const std::size_t len = static_cast<std::size_t>(dirty.y_height) * row_bytes;
                sb.atlas_rgba_slice.assign(
                    atlas_ptr->rgba().begin() + static_cast<std::ptrdiff_t>(off),
                    atlas_ptr->rgba().begin() + static_cast<std::ptrdiff_t>(off + len));
            }
            if (has_evict) {
                sb.evict_chunks = std::move(evict);
            }
            sb.chunks = std::move(batch_chunks);
            batch_chunks.clear();
            sb.lod_chunks = std::move(batch_lod_chunks);
            batch_lod_chunks.clear();
            sb.lod_covered_chunks = std::move(batch_lod_covered);
            batch_lod_covered.clear();
            batch_has_y = false;
            batch_min_y = std::numeric_limits<std::int32_t>::max();
            batch_max_y = std::numeric_limits<std::int32_t>::min();
            sent_first_batch = true;

            // Backpressure: не даём очереди разрастись быстрее, чем главный поток успевает заливать на GPU
            while (!job.cancel_requested.load(std::memory_order_relaxed)) {
                std::size_t q_len = 0;
                {
                    std::lock_guard lock(job.mutex);
                    q_len = job.stream_batches.size();
                }
                if (q_len < 4) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }

            {
                std::lock_guard lock(job.mutex);
                job.stream_batches.push_back(std::move(sb));
                job.progress_done = done_chunks;
                job.stage = std::string(use_distant_lod ? "3D+LOD (" : (m_opts.surface_only ? "3D (Поверхность, " : "3D-прогрузка (")) +
                            std::to_string(n_threads) + " пот.): " +
                            std::to_string(done_chunks) + " / " + std::to_string(total_chunk_count) +
                            " ч. (" + std::to_string(accumulated_gpu_bytes / (1024ULL * 1024ULL)) + " МиБ VRAM)";
            }
            wake_ui_loop();
        };

        if (near_targets.empty() && far_targets.empty() && !evict.empty()) {
            flush_batch(false);
        }

        struct WaveTask {
            mmep::world::ChunkPos cpos{};
            mmep::world::BlockPos c_lo{};
            mmep::world::BlockPos c_hi{};
            mmep::mesher::MeshResult mesh{};
            std::string err;
            bool ok = false;
        };

        std::size_t cursor = 0;
        while (cursor < near_targets.size()) {
            if (job.cancel_requested.load(std::memory_order_relaxed)) {
                stopped_by_cancel = true;
                break;
            }
            if (accumulated_gpu_bytes >= max_gpu_bytes) {
                stopped_by_vram_guard = true;
                break;
            }
            const std::uint64_t rss_now = get_process_rss_bytes();
            if (rss_now > 0 && rss_now >= soft_rss_budget) {
                stopped_by_ram_guard = true;
                break;
            }

            // Первая волна маленькая (4 чанка) для мгновенного отклика, далее крупные многопоточные волны
            const std::size_t wave_cap = sent_first_batch ? std::max<std::size_t>(12ULL, n_threads * 3ULL) : 4ULL;
            const std::size_t wave_end = std::min(near_targets.size(), cursor + wave_cap);

            std::vector<WaveTask> wave;
            wave.reserve(wave_end - cursor);

            // 1. Последовательно предзагружаем чанки волны и их соседей в read-only ChunkGridSnapshot
            mmep::mesher::ChunkGridSnapshot snap{};
            snap.block_interner = &session_ptr->block_interner();
            snap.biome_interner = &session_ptr->biome_interner();

            for (std::size_t i = cursor; i < wave_end; ++i) {
                const mmep::world::ChunkPos cpos = near_targets[i];
                std::int32_t y_lo = clip_lo.y;
                std::int32_t y_hi = clip_hi.y;
                if (!clip_xz_to_box) {
                    std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
                    std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
                    if (!probe_chunk_non_air_y(*session_ptr, cpos, is_nether, c_min_y, c_max_y)) {
                        if (!reset_scene) {
                            // При инкрементальном обновлении очищаем старый GPU-буфер полностью стёртого чанка
                            mmep::render::PackedChunkMesh empty_chunk{};
                            empty_chunk.chunk_pos = cpos;
                            empty_chunk.origin = {cpos.x * 16, 0, cpos.z * 16};
                            empty_chunk.has_bounds = false;
                            batch_chunks.push_back(std::move(empty_chunk));
                        }
                        ++done_chunks;
                        continue;
                    }
                    y_lo = c_min_y;
                    y_hi = (m_opts.cull_caves && c_max_y < 319) ? (c_max_y + 1) : c_max_y;
                    batch_min_y = std::min(batch_min_y, c_min_y);
                    batch_max_y = std::max(batch_max_y, c_max_y);
                    batch_has_y = true;
                }

                // Подгружаем сам чанк и 8 соседей для бесшовного Face Culling и biome blend
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const mmep::world::ChunkPos np{cpos.x + dx, cpos.z + dz};
                        if (snap.chunks.contains(np)) {
                            continue;
                        }
                        auto c_res = session_ptr->get_chunk_shared(np);
                        if (c_res && c_res.value()) {
                            snap.chunks.emplace(np, std::move(c_res.value()));
                        }
                    }
                }

                WaveTask task{};
                task.cpos = cpos;
                task.c_lo = mmep::world::BlockPos{
                    clip_xz_to_box ? std::max(clip_lo.x, cpos.x * 16) : (cpos.x * 16),
                    y_lo,
                    clip_xz_to_box ? std::max(clip_lo.z, cpos.z * 16) : (cpos.z * 16),
                };
                task.c_hi = mmep::world::BlockPos{
                    clip_xz_to_box ? std::min(clip_hi.x, cpos.x * 16 + 15) : (cpos.x * 16 + 15),
                    y_hi,
                    clip_xz_to_box ? std::min(clip_hi.z, cpos.z * 16 + 15) : (cpos.z * 16 + 15),
                };
                wave.push_back(std::move(task));
            }
            cursor = wave_end;

            if (wave.empty()) {
                continue;
            }

            // 2. Параллельный мешинг всей волны на всех ядрах CPU (строго read-only доступ к snap!)
            const std::size_t active_threads =
                (wave.size() >= 2 && n_threads > 1) ? std::min(n_threads, wave.size()) : 1ULL;
            if (active_threads <= 1) {
                for (auto& task : wave) {
                    if (job.cancel_requested.load(std::memory_order_relaxed)) {
                        break;
                    }
                    auto m_res = mmep::mesher::mesh_snapshot_box(
                        snap, *worker_models[0], textures, *worker_biomes[0], task.c_lo, task.c_hi, m_opts);
                    if (m_res) {
                        task.mesh = std::move(m_res.value());
                        task.ok = true;
                    } else {
                        task.err = m_res.error().message;
                    }
                }
            } else {
                std::atomic<std::size_t> next_task{0};
                std::vector<std::thread> pool;
                pool.reserve(active_threads);
                for (std::size_t tid = 0; tid < active_threads; ++tid) {
                    pool.emplace_back([&, tid]() {
                        auto& loc_models = *worker_models[tid];
                        auto& loc_biomes = *worker_biomes[tid];
                        while (!job.cancel_requested.load(std::memory_order_relaxed)) {
                            const std::size_t idx = next_task.fetch_add(1, std::memory_order_relaxed);
                            if (idx >= wave.size()) {
                                break;
                            }
                            auto& task = wave[idx];
                            auto m_res = mmep::mesher::mesh_snapshot_box(
                                snap, loc_models, textures, loc_biomes, task.c_lo, task.c_hi, m_opts);
                            if (m_res) {
                                task.mesh = std::move(m_res.value());
                                task.ok = true;
                            } else {
                                task.err = m_res.error().message;
                            }
                        }
                    });
                }
                for (auto& th : pool) {
                    th.join();
                }
            }

            // 3. Пакуем готовые чанки волны в DynamicTextureAtlas и мгновенно сбрасываем сырые MeshResult
            for (auto& task : wave) {
                if (!task.err.empty()) {
                    error_msg = "Ошибка мешинга: " + task.err;
                    break;
                }
                if (!task.ok) {
                    continue;
                }
                const auto& st = task.mesh.stats;
                agg_stats.blocks_visited += st.blocks_visited;
                agg_stats.non_air_blocks += st.non_air_blocks;
                agg_stats.faces_emitted += st.faces_emitted;
                agg_stats.faces_culled += st.faces_culled;
                agg_stats.total_triangles += st.total_triangles;
                agg_stats.missing_model_blocks += st.missing_model_blocks;
                for (const auto& [k, v] : st.missing_block_counts) {
                    agg_stats.missing_block_counts[k] += v;
                }

                auto packed_chunk = atlas_ptr->pack_chunk_mesh(task.cpos, task.mesh, textures);
                task.mesh = mmep::mesher::MeshResult{}; // Освобождаем RAM сразу же
                accumulated_gpu_bytes += packed_chunk.estimated_gpu_bytes();
                batch_chunks.push_back(std::move(packed_chunk));
                ++done_chunks;

                if (accumulated_gpu_bytes >= max_gpu_bytes) {
                    stopped_by_vram_guard = true;
                    break;
                }
            }
            if (!error_msg.empty()) {
                break;
            }
            flush_batch(true);
        }

        // Фаза 2: Дальние LOD супер-чанки (группируем 4x4 чанка в один GPU draw call -> 16x меньше draw calls, 50x меньше VRAM!)
        if (!far_targets.empty() && error_msg.empty() &&
            !stopped_by_cancel && !stopped_by_vram_guard && !stopped_by_ram_guard) {
            auto floor_div_4 = [](std::int32_t v) noexcept -> std::int32_t {
                return (v >= 0) ? (v / 4) : ((v - 3) / 4);
            };

            std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>> super_groups;
            for (const auto& c : far_targets) {
                super_groups[mmep::world::ChunkPos{floor_div_4(c.x), floor_div_4(c.z)}].push_back(c);
            }

            std::vector<mmep::world::ChunkPos> super_keys;
            super_keys.reserve(super_groups.size());
            for (const auto& [sk, list] : super_groups) {
                (void)list;
                super_keys.push_back(sk);
            }
            const mmep::world::ChunkPos center_super{floor_div_4(center_chunk.x), floor_div_4(center_chunk.z)};
            std::sort(super_keys.begin(), super_keys.end(), [&](const auto& a, const auto& b) {
                const std::int64_t da =
                    static_cast<std::int64_t>(a.x - center_super.x) * (a.x - center_super.x) +
                    static_cast<std::int64_t>(a.z - center_super.z) * (a.z - center_super.z);
                const std::int64_t db =
                    static_cast<std::int64_t>(b.x - center_super.x) * (b.x - center_super.x) +
                    static_cast<std::int64_t>(b.z - center_super.z) * (b.z - center_super.z);
                return (da != db) ? (da < db) : (a < b);
            });

            const std::int64_t lod2_r2 =
                static_cast<std::int64_t>(lod_dist_chunks * 5 / 2) *
                static_cast<std::int64_t>(lod_dist_chunks * 5 / 2);

            struct LodWorkItem {
                mmep::world::ChunkPos cpos{};
                mmep::world::ChunkPos super_key{};
                int cell_size = 4;
                mmep::mesher::MeshResult mesh{};
                bool ok = false;
            };

            std::size_t sk_cursor = 0;
            while (sk_cursor < super_keys.size()) {
                if (job.cancel_requested.load(std::memory_order_relaxed)) {
                    stopped_by_cancel = true;
                    break;
                }
                if (accumulated_gpu_bytes >= max_gpu_bytes) {
                    stopped_by_vram_guard = true;
                    break;
                }
                const std::uint64_t rss_now = get_process_rss_bytes();
                if (rss_now > 0 && rss_now >= soft_rss_budget) {
                    stopped_by_ram_guard = true;
                    break;
                }

                // Берём по 4..8 супер-чанков (64..128 обычных чанков) за волну для параллельного LOD-мешинга
                const std::size_t sk_wave = std::max<std::size_t>(4ULL, n_threads);
                const std::size_t sk_end = std::min(super_keys.size(), sk_cursor + sk_wave);

                mmep::mesher::ChunkGridSnapshot snap{};
                snap.block_interner = &session_ptr->block_interner();
                snap.biome_interner = &session_ptr->biome_interner();

                std::vector<LodWorkItem> lod_wave;
                lod_wave.reserve((sk_end - sk_cursor) * 16ULL);

                for (std::size_t si = sk_cursor; si < sk_end; ++si) {
                    const mmep::world::ChunkPos sk = super_keys[si];
                    for (const auto& cpos : super_groups[sk]) {
                        // Загружаем сам чанк и 4 ортогональных соседа для бесшовных склонов
                        static constexpr int kDx[5] = {0, -1, 1, 0, 0};
                        static constexpr int kDz[5] = {0, 0, 0, -1, 1};
                        for (int k = 0; k < 5; ++k) {
                            const mmep::world::ChunkPos np{cpos.x + kDx[k], cpos.z + kDz[k]};
                            if (snap.chunks.contains(np)) continue;
                            auto c_res = session_ptr->get_chunk_shared(np);
                            if (c_res && c_res.value()) {
                                snap.chunks.emplace(np, std::move(c_res.value()));
                            }
                        }
                        const std::int64_t dx = static_cast<std::int64_t>(cpos.x) - center_chunk.x;
                        const std::int64_t dz = static_cast<std::int64_t>(cpos.z) - center_chunk.z;
                        LodWorkItem item{};
                        item.cpos = cpos;
                        item.super_key = sk;
                        item.cell_size = (dx * dx + dz * dz <= lod2_r2) ? 2 : 4;
                        lod_wave.push_back(std::move(item));
                    }
                }
                sk_cursor = sk_end;

                if (lod_wave.empty()) {
                    continue;
                }

                const std::size_t active_threads =
                    (lod_wave.size() >= 2 && n_threads > 1) ? std::min(n_threads, lod_wave.size()) : 1ULL;
                if (active_threads <= 1) {
                    for (auto& item : lod_wave) {
                        if (job.cancel_requested.load(std::memory_order_relaxed)) break;
                        auto m_res = mmep::mesher::mesh_snapshot_chunk_lod(
                            snap, *worker_models[0], textures, *worker_biomes[0],
                            item.cpos, item.cell_size, clip_lo.y, clip_hi.y, m_opts);
                        if (m_res) {
                            item.mesh = std::move(m_res.value());
                            item.ok = true;
                        }
                    }
                } else {
                    std::atomic<std::size_t> next_item{0};
                    std::vector<std::thread> pool;
                    pool.reserve(active_threads);
                    for (std::size_t tid = 0; tid < active_threads; ++tid) {
                        pool.emplace_back([&, tid]() {
                            auto& loc_models = *worker_models[tid];
                            auto& loc_biomes = *worker_biomes[tid];
                            while (!job.cancel_requested.load(std::memory_order_relaxed)) {
                                const std::size_t idx = next_item.fetch_add(1, std::memory_order_relaxed);
                                if (idx >= lod_wave.size()) break;
                                auto& item = lod_wave[idx];
                                auto m_res = mmep::mesher::mesh_snapshot_chunk_lod(
                                    snap, loc_models, textures, loc_biomes,
                                    item.cpos, item.cell_size, clip_lo.y, clip_hi.y, m_opts);
                                if (m_res) {
                                    item.mesh = std::move(m_res.value());
                                    item.ok = true;
                                }
                            }
                        });
                    }
                    for (auto& th : pool) {
                        th.join();
                    }
                }

                // Склеиваем готовые LOD-чанки каждого супер-чанка 4x4 в один PackedChunkMesh (1 draw call!)
                std::map<mmep::world::ChunkPos, mmep::render::PackedChunkMesh> merged_supers;
                for (auto& item : lod_wave) {
                    if (!item.ok) continue;
                    const auto& st = item.mesh.stats;
                    agg_stats.blocks_visited += st.blocks_visited;
                    agg_stats.non_air_blocks += st.non_air_blocks;
                    agg_stats.faces_emitted += st.faces_emitted;
                    agg_stats.total_triangles += st.total_triangles;

                    auto packed = atlas_ptr->pack_chunk_mesh(item.cpos, item.mesh, textures);
                    item.mesh = mmep::mesher::MeshResult{};
                    batch_lod_covered.push_back(item.cpos);
                    ++done_chunks;

                    if (packed.opaque.empty()) {
                        continue;
                    }
                    auto& super_out = merged_supers[item.super_key];
                    if (super_out.opaque.empty() && !super_out.has_bounds) {
                        super_out.chunk_pos = item.super_key;
                        super_out.origin = {item.super_key.x * 64, 0, item.super_key.z * 64};
                    }
                    const float ox = static_cast<float>(packed.origin.x - super_out.origin.x);
                    const float oy = static_cast<float>(packed.origin.y - super_out.origin.y);
                    const float oz = static_cast<float>(packed.origin.z - super_out.origin.z);
                    const auto base_v = static_cast<std::uint32_t>(super_out.opaque.vertices.size());
                    super_out.opaque.vertices.reserve(super_out.opaque.vertices.size() + packed.opaque.vertices.size());
                    for (auto v : packed.opaque.vertices) {
                        v.pos[0] += ox;
                        v.pos[1] += oy;
                        v.pos[2] += oz;
                        super_out.opaque.vertices.push_back(v);
                    }
                    super_out.opaque.indices.reserve(super_out.opaque.indices.size() + packed.opaque.indices.size());
                    for (const auto idx : packed.opaque.indices) {
                        super_out.opaque.indices.push_back(base_v + idx);
                    }
                    super_out.total_triangles += packed.total_triangles;
                    if (packed.has_bounds) {
                        if (!super_out.has_bounds) {
                            super_out.has_bounds = true;
                            super_out.bounds_min = packed.bounds_min;
                            super_out.bounds_max = packed.bounds_max;
                        } else {
                            super_out.bounds_min.x = std::min(super_out.bounds_min.x, packed.bounds_min.x);
                            super_out.bounds_min.y = std::min(super_out.bounds_min.y, packed.bounds_min.y);
                            super_out.bounds_min.z = std::min(super_out.bounds_min.z, packed.bounds_min.z);
                            super_out.bounds_max.x = std::max(super_out.bounds_max.x, packed.bounds_max.x);
                            super_out.bounds_max.y = std::max(super_out.bounds_max.y, packed.bounds_max.y);
                            super_out.bounds_max.z = std::max(super_out.bounds_max.z, packed.bounds_max.z);
                        }
                        batch_min_y = std::min(batch_min_y, packed.bounds_min.y);
                        batch_max_y = std::max(batch_max_y, packed.bounds_max.y);
                        batch_has_y = true;
                    }
                }

                for (auto& [sk, sm] : merged_supers) {
                    (void)sk;
                    accumulated_gpu_bytes += sm.estimated_gpu_bytes();
                    batch_lod_chunks.push_back(std::move(sm));
                    if (accumulated_gpu_bytes >= max_gpu_bytes) {
                        stopped_by_vram_guard = true;
                        break;
                    }
                }
                flush_batch(true);
            }
        }

        if (error_msg.empty()) {
            flush_batch(true);
        }

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        const std::uint64_t rss_mb = get_process_rss_bytes() / (1024ULL * 1024ULL);
        const std::size_t vram_mb = accumulated_gpu_bytes / (1024ULL * 1024ULL);

        StatusSeverity sev = StatusSeverity::Success;
        std::string notice;
        if (!error_msg.empty()) {
            sev = StatusSeverity::Error;
            notice = error_msg;
        } else if (stopped_by_ram_guard) {
            sev = StatusSeverity::Warning;
            notice = "3D-прогрузка остановлена защитой RAM (" + std::to_string(rss_mb) +
                     " МиБ): загружено " + std::to_string(done_chunks) + " / " +
                     std::to_string(total_chunk_count) + " ближайших чанков (" +
                     std::to_string(agg_stats.total_triangles) + " треуг.). Уменьшите радиус или выделение.";
        } else if (stopped_by_vram_guard) {
            sev = StatusSeverity::Warning;
            notice = "3D-прогрузка остановлена лимитом VRAM (" + std::to_string(vram_mb) +
                     " МиБ): загружено " + std::to_string(done_chunks) + " / " +
                     std::to_string(total_chunk_count) + " ближайших чанков (" +
                     std::to_string(agg_stats.total_triangles) + " треуг.).";
        } else if (stopped_by_cancel) {
            sev = StatusSeverity::Info;
            notice = "3D-прогрузка остановлена пользователем: " + std::to_string(done_chunks) +
                     " / " + std::to_string(total_chunk_count) + " чанков (" +
                     std::to_string(ms) + " мс, RAM " + std::to_string(rss_mb) + " МиБ).";
        } else {
            sev = StatusSeverity::Success;
            notice = "3D-сцена готова за " + std::to_string(ms) + " мс: " +
                     std::to_string(done_chunks) + " чанков" +
                     (far_targets.empty() ? "" : (" (вкл. " + std::to_string(far_targets.size()) + " LOD)")) +
                     ", " + std::to_string(agg_stats.total_triangles) + " треуг., VRAM " +
                     std::to_string(vram_mb) + " МиБ, RAM " + std::to_string(rss_mb) +
                     " МиБ, атлас " + std::to_string(atlas_ptr->width()) + "x" +
                     std::to_string(atlas_ptr->height()) + " (" +
                     std::to_string(atlas_ptr->texture_count()) + " текс.)";
            const std::size_t protected_nbt = session_ptr->oversized_chunks_protected();
            if (protected_nbt > 0) {
                notice += " | Защита NBT (книги/перегрузка): " + std::to_string(protected_nbt) + " ч. в read-only";
            }
        }

        {
            std::lock_guard lock(job.mutex);
            if (error_msg.empty() && done_chunks > 0) {
                job.has_mesh_stats = true;
                job.last_mesh_stats = agg_stats;
                job.last_texture_count = atlas_ptr->texture_count();
            }
            job.running = false;
            job.worker_finished = true;
            job.is_streaming_3d = false;
            job.progress_done = done_chunks;
            job.stage.clear();
            const bool suppress_notice =
                quiet_log && error_msg.empty() && !stopped_by_ram_guard && !stopped_by_vram_guard;
            if (!suppress_notice) {
                job.completion_severity = sev;
                job.completion_message = std::move(notice);
                job.has_completion_notice = true;
            }
        }
        wake_ui_loop();
    });
}

std::optional<Stream3DBatch> AppState::take_next_stream_batch() {
    std::lock_guard lock(job.mutex);
    if (job.stream_batches.empty()) {
        return std::nullopt;
    }
    auto batch = std::move(job.stream_batches.front());
    job.stream_batches.pop_front();
    return batch;
}

bool AppState::has_pending_stream_batches() const {
    std::lock_guard lock(job.mutex);
    return !job.stream_batches.empty();
}

void AppState::apply_stream_batch_metadata(const Stream3DBatch& batch) {
    if (batch.reset_scene) {
        loaded_3d_chunks.clear();
        has_loaded_3d_bounds = false;
    }
    if (batch.has_y_bounds) {
        world_bounds_min_y = std::min(world_bounds_min_y, batch.bounds_min.y);
        world_bounds_max_y = std::max(world_bounds_max_y, batch.bounds_max.y);
    }
    for (const auto& ev : batch.evict_chunks) {
        loaded_3d_chunks.erase(ev);
    }
    for (const auto& c : batch.chunks) {
        loaded_3d_chunks.insert(c.chunk_pos);
        if (c.has_bounds) {
            if (!has_loaded_3d_bounds) {
                has_loaded_3d_bounds = true;
                loaded_3d_min = c.bounds_min;
                loaded_3d_max = c.bounds_max;
            } else {
                loaded_3d_min.x = std::min(loaded_3d_min.x, c.bounds_min.x);
                loaded_3d_min.y = std::min(loaded_3d_min.y, c.bounds_min.y);
                loaded_3d_min.z = std::min(loaded_3d_min.z, c.bounds_min.z);
                loaded_3d_max.x = std::max(loaded_3d_max.x, c.bounds_max.x);
                loaded_3d_max.y = std::max(loaded_3d_max.y, c.bounds_max.y);
                loaded_3d_max.z = std::max(loaded_3d_max.z, c.bounds_max.z);
            }
        }
    }
    for (const auto& lc : batch.lod_covered_chunks) {
        loaded_3d_chunks.insert(lc);
    }
    for (const auto& lm : batch.lod_chunks) {
        if (lm.has_bounds) {
            if (!has_loaded_3d_bounds) {
                has_loaded_3d_bounds = true;
                loaded_3d_min = lm.bounds_min;
                loaded_3d_max = lm.bounds_max;
            } else {
                loaded_3d_min.x = std::min(loaded_3d_min.x, lm.bounds_min.x);
                loaded_3d_min.y = std::min(loaded_3d_min.y, lm.bounds_min.y);
                loaded_3d_min.z = std::min(loaded_3d_min.z, lm.bounds_min.z);
                loaded_3d_max.x = std::max(loaded_3d_max.x, lm.bounds_max.x);
                loaded_3d_max.y = std::max(loaded_3d_max.y, lm.bounds_max.y);
                loaded_3d_max.z = std::max(loaded_3d_max.z, lm.bounds_max.z);
            }
        }
    }
    if (!loaded_3d_chunks.empty() || batch.reset_scene) {
        has_loaded_3d_scene = true;
    }
}

std::vector<mmep::render::PackedChunkMesh> AppState::take_pending_chunk_updates() {
    std::vector<mmep::render::PackedChunkMesh> out;
    out.swap(pending_chunk_updates);
    return out;
}

void AppState::start_map_2d_job() {
    if (session == nullptr || vfs == nullptr) {
        return;
    }
    const mmep::world::ChunkPos map_focus_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(map_2d_view.center_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(map_2d_view.center_z))),
    };
    ensure_regions_indexed_around(map_focus_chunk, 8);
    if (world_existing_chunks.empty() && !world_region_files.empty()) {
        world_is_partial_region_index = true;
        ensure_regions_indexed_around(map_focus_chunk, 12);
    }
    if (world_existing_chunks.empty()) {
        return;
    }

    cancel_and_join_map_worker();

    mmep::render::Map2DBuildOptions opts{};
    opts.max_chunks_per_axis = 256;
    opts.nether_mode = (session->dimension().id == "minecraft:the_nether");
    opts.focus_chunk = map_focus_chunk;

    const std::vector<mmep::world::ChunkPos> chunks_copy = world_existing_chunks;
    const std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;

    // Если есть несохраненные правки в памяти WorldSession — строим карту через сессию (на worker_thread_),
    // иначе читаем напрямую из .mca на отдельном map_worker_thread_ без блокировки 3D-мешинга.
    if (session->dirty_chunk_count() > 0) {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для обновления 2D-карты.");
            return;
        }

        mmep::world::WorldSession* session_ptr = session.get();
        {
            std::lock_guard lock(job.mutex);
            job.running = true;
            job.worker_finished = false;
            job.stage = "Обновление 2D-карты (с учетом несохраненных правок)...";
        }

        worker_thread_ = std::thread([this, session_ptr, vfs_snap, chunks_copy, opts]() {
            const auto t0 = std::chrono::steady_clock::now();
            mmep::assets::ModelResolver models(*vfs_snap);
            mmep::assets::TextureRegistry textures(*vfs_snap);
            mmep::assets::BiomeColorRegistry biomes(*vfs_snap);

            auto res = mmep::render::build_world_map_2d(
                *session_ptr,
                chunks_copy,
                models,
                textures,
                biomes,
                opts,
                nullptr,
                [this](std::size_t done, std::size_t total) {
                    std::lock_guard lock(job.mutex);
                    job.stage = "Построение 2D-карты: " + std::to_string(done) + " / " + std::to_string(total) + " чанков...";
                });

            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();

            if (res) {
                const auto& img = res.value();
                const std::string notice =
                    "2D-карта обновлена за " + std::to_string(ms) + " мс: " +
                    std::to_string(img.chunks_rendered) + " чанков (" +
                    std::to_string(img.width) + "x" + std::to_string(img.height) + " px)";
                {
                    std::lock_guard mlock(map_job.mutex);
                    map_job.ready_map = std::move(res.value());
                }
                std::lock_guard lock(job.mutex);
                job.completion_severity = StatusSeverity::Success;
                job.completion_message = notice;
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
            } else {
                std::lock_guard lock(job.mutex);
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Ошибка построения 2D-карты: " + res.error().message;
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
            }
            wake_ui_loop();
        });
        return;
    }

    const std::filesystem::path region_dir = session->dimension().region_dir;
    {
        std::lock_guard lock(map_job.mutex);
        map_job.running = true;
        map_job.worker_finished = false;
        map_job.ready_map.reset();
        map_job.cancel_requested.store(false, std::memory_order_relaxed);
        map_job.stage = "Построение 2D-карты мира...";
    }

    map_worker_thread_ = std::thread([this, region_dir, chunks_copy, vfs_snap, opts]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::ModelResolver models(*vfs_snap);
        mmep::assets::TextureRegistry textures(*vfs_snap);
        mmep::assets::BiomeColorRegistry biomes(*vfs_snap);

        auto res = mmep::render::build_world_map_2d_from_regions(
            region_dir,
            chunks_copy,
            models,
            textures,
            biomes,
            opts,
            &map_job.cancel_requested,
            [this](std::size_t done, std::size_t total) {
                std::lock_guard lock(map_job.mutex);
                map_job.stage = "2D-карта: " + std::to_string(done) + " / " + std::to_string(total) + " чанков...";
            });

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        const bool cancelled = map_job.cancel_requested.load(std::memory_order_relaxed);
        {
            std::lock_guard lock(map_job.mutex);
            if (!cancelled) {
                if (res) {
                    const auto& img = res.value();
                    map_job.completion_severity = StatusSeverity::Success;
                    map_job.completion_message =
                        "2D-карта готова за " + std::to_string(ms) + " мс: " +
                        std::to_string(img.chunks_rendered) + " чанков (" +
                        std::to_string(img.width) + "x" + std::to_string(img.height) + " px)";
                    map_job.ready_map = std::move(res.value());
                    map_job.has_completion_notice = true;
                } else {
                    map_job.completion_severity = StatusSeverity::Error;
                    map_job.completion_message = "Ошибка 2D-карты: " + res.error().message;
                    map_job.has_completion_notice = true;
                }
            }
            map_job.running = false;
            map_job.worker_finished = true;
            map_job.stage.clear();
        }
        wake_ui_loop();
    });
}

std::optional<mmep::render::Map2DImage> AppState::take_ready_map_2d() {
    std::lock_guard lock(map_job.mutex);
    if (!map_job.ready_map.has_value()) {
        return std::nullopt;
    }
    auto map = std::move(map_job.ready_map);
    map_job.ready_map.reset();
    return map;
}

void AppState::set_active_map_2d_metadata(const mmep::render::Map2DImage& img) {
    map_2d_meta.valid = !img.empty();
    map_2d_meta.min_chunk_x = img.min_chunk_x;
    map_2d_meta.min_chunk_z = img.min_chunk_z;
    map_2d_meta.max_chunk_x = img.max_chunk_x;
    map_2d_meta.max_chunk_z = img.max_chunk_z;
    map_2d_meta.width = img.width;
    map_2d_meta.height = img.height;
    map_2d_meta.chunks_rendered = img.chunks_rendered;
    map_2d_meta.chunks_total = img.chunks_total;
    map_2d_meta.min_surface_y = img.min_surface_y;
    map_2d_meta.max_surface_y = img.max_surface_y;
    map_2d_meta.heights = img.heights;
    if (img.chunks_rendered > 0) {
        world_bounds_min_y = std::min(world_bounds_min_y, img.min_surface_y);
        world_bounds_max_y = std::max(world_bounds_max_y, img.max_surface_y);
    }
}


} // namespace mmep::desktop
