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

namespace {

// Вычисляет реальный центр видимой карты в мировых координатах XZ.
// В 2.5D-изометрии, если точка iso_target оказалась высоко над миром, проецирует центральный луч
// камеры на среднюю высоту рельефа, чтобы прогрузка всегда шла строго вокруг середины экрана!
std::pair<double, double> resolve_streaming_focus_xz(
    const AppState& state) noexcept {
    if (state.viewport_mode == ViewportMode::Map2D) {
        return {state.map_2d_view.center_x, state.map_2d_view.center_z};
    }
    if (state.camera.mode() == mmep::render::CameraMode::IsometricOrtho) {
        const glm::dvec3 tgt = state.camera.iso_target();
        const double lo_y = static_cast<double>(state.world_bounds_min_y);
        const double hi_y = static_cast<double>(state.world_bounds_max_y);
        if (tgt.y < lo_y - 16.0 || tgt.y > hi_y + 16.0) {
            const double mid_y = std::clamp(
                state.world_spawn.has_value() ? static_cast<double>(state.world_spawn->y) : (lo_y + hi_y) * 0.5,
                lo_y,
                hi_y);
            const glm::dvec3 fwd = state.camera.forward();
            if (std::abs(fwd.y) > 0.05) {
                const double t = (mid_y - tgt.y) / fwd.y;
                const glm::dvec3 hit = tgt + fwd * t;
                return {hit.x, hit.z};
            }
        }
        return {tgt.x, tgt.z};
    }
    if (state.camera.is_ortho()) {
        return {state.camera.iso_target().x, state.camera.iso_target().z};
    }
    return {state.camera.position().x, state.camera.position().z};
}

} // namespace

namespace {

[[nodiscard]] constexpr std::int32_t floor_div_4(std::int32_t v) noexcept {
    return (v >= 0) ? (v / 4) : ((v - 3) / 4);
}

[[nodiscard]] constexpr mmep::world::ChunkPos chunk_super_key_4x4(mmep::world::ChunkPos c) noexcept {
    return mmep::world::ChunkPos{floor_div_4(c.x), floor_div_4(c.z)};
}

void append_gpu_bucket_shifted(
    mmep::render::GpuBucketMesh& dst,
    const mmep::render::GpuBucketMesh& src,
    float ox,
    float oy,
    float oz) {
    if (src.vertices.empty() || src.indices.empty()) {
        return;
    }
    const auto base_v = static_cast<std::uint32_t>(dst.vertices.size());
    dst.vertices.reserve(dst.vertices.size() + src.vertices.size());
    for (auto v : src.vertices) {
        v.pos[0] += ox;
        v.pos[1] += oy;
        v.pos[2] += oz;
        dst.vertices.push_back(v);
    }
    dst.indices.reserve(dst.indices.size() + src.indices.size());
    for (const auto idx : src.indices) {
        dst.indices.push_back(base_v + idx);
    }
}

void merge_chunk_into_super(
    mmep::render::PackedChunkMesh& super_out,
    mmep::world::ChunkPos super_key,
    const mmep::render::PackedChunkMesh& packed,
    bool include_all_buckets) {
    if (!super_out.has_bounds &&
        super_out.opaque.empty() &&
        super_out.cutout.empty() &&
        super_out.translucent.empty()) {
        super_out.chunk_pos = super_key;
        super_out.origin = {super_key.x * 64, 0, super_key.z * 64};
    }
    const float ox = static_cast<float>(packed.origin.x - super_out.origin.x);
    const float oy = static_cast<float>(packed.origin.y - super_out.origin.y);
    const float oz = static_cast<float>(packed.origin.z - super_out.origin.z);
    append_gpu_bucket_shifted(super_out.opaque, packed.opaque, ox, oy, oz);
    if (include_all_buckets) {
        append_gpu_bucket_shifted(super_out.cutout, packed.cutout, ox, oy, oz);
        append_gpu_bucket_shifted(super_out.translucent, packed.translucent, ox, oy, oz);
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
    }
}

} // namespace

void AppState::remesh_dirty_bounds(
    mmep::world::BlockPos dirty_lo,
    mmep::world::BlockPos dirty_hi,
    bool quiet_log) {
    const std::int32_t cx0 = mmep::world::block_to_chunk(std::min(dirty_lo.x, dirty_hi.x));
    const std::int32_t cx1 = mmep::world::block_to_chunk(std::max(dirty_lo.x, dirty_hi.x));
    const std::int32_t cz0 = mmep::world::block_to_chunk(std::min(dirty_lo.z, dirty_hi.z));
    const std::int32_t cz1 = mmep::world::block_to_chunk(std::max(dirty_lo.z, dirty_hi.z));

    // ALWAYS invalidate affected RAM mesh cache entries (+ 1-chunk neighbor ring) even when
    // currently in 2D mode (!has_loaded_3d_scene) so edits/Undo never leave stale 3D ghosts!
    {
        std::lock_guard lock(ram_mesh_cache_mutex_);
        if (!ram_mesh_map_.empty()) {
            for (auto it = ram_mesh_map_.begin(); it != ram_mesh_map_.end(); ) {
                const auto& c = it->first;
                if (c.x >= cx0 - 1 && c.x <= cx1 + 1 && c.z >= cz0 - 1 && c.z <= cz1 + 1) {
                    ram_mesh_bytes_ = (ram_mesh_bytes_ >= it->second.bytes)
                        ? (ram_mesh_bytes_ - it->second.bytes) : 0;
                    ram_mesh_lru_.erase(it->second.lru_it);
                    it = ram_mesh_map_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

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

    invalidate_ram_mesh_cache_chunks(dirty_chunks);
    remesh_chunks_incremental(dirty_chunks, quiet_log);
}

void AppState::remesh_chunks_incremental(
    const std::vector<mmep::world::ChunkPos>& dirty_chunks,
    bool quiet_log) {
    if (dirty_chunks.empty()) {
        return;
    }

    // Всегда инвалидируем RAM-кэш для изменённых чанков + 1-кольца соседей ДАЖЕ в 2D-режиме
    // (иначе Undo/Redo и слои правок в 2D позже отдадут старый 3D-меш в виде «фантомных блоков»!).
    {
        std::vector<mmep::world::ChunkPos> inv_ring;
        inv_ring.reserve(dirty_chunks.size() * 9ULL);
        for (const auto& c : dirty_chunks) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    inv_ring.push_back(mmep::world::ChunkPos{c.x + dx, c.z + dz});
                }
            }
        }
        invalidate_ram_mesh_cache_chunks(inv_ring);
    }

    if (!has_loaded_3d_scene || session == nullptr || vfs == nullptr) {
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

    // В режиме 4x4 GPU-батчинга при редактировании пересобираем затронутые 4x4 супер-группы целиком,
    // чтобы не потерять соседние чанки внутри той же GPU-группы и не перестраивать всю сцену!
    if (active_scene_batched_4x4 && streaming_scene_initialized && streaming_atlas_ != nullptr) {
        std::set<mmep::world::ChunkPos> touched_supers;
        for (const auto& c : targets) {
            touched_supers.insert(chunk_super_key_4x4(c));
        }
        std::set<mmep::world::ChunkPos> expanded(targets.begin(), targets.end());
        for (const auto& sk : touched_supers) {
            if (auto it = detailed_super_members_.find(sk); it != detailed_super_members_.end()) {
                for (const auto& m : it->second) {
                    expanded.insert(m);
                }
            }
        }
        targets.assign(expanded.begin(), expanded.end());
    }

    // Если редактируемые чанки сейчас отрисованы как дальний LOD — пересобираем/выгружаем
    // затронутые LOD супер-чанки, чтобы не было Z-fighting между LOD и новыми детальными чанками (P1-8).
    std::vector<mmep::world::ChunkPos> evict_lod_keys;
    std::vector<mmep::world::ChunkPos> rebuild_lod_targets;
    std::vector<mmep::world::ChunkPos> lod_removed_covered;
    if (!loaded_3d_lod_chunks.empty()) {
        std::set<mmep::world::ChunkPos> lod_edit_set;
        std::set<mmep::world::ChunkPos> affected_lod_supers;
        for (const auto& c : targets) {
            if (loaded_3d_lod_chunks.contains(c)) {
                lod_edit_set.insert(c);
                lod_removed_covered.push_back(c);
                affected_lod_supers.insert(chunk_super_key_4x4(c));
            }
        }
        for (const auto& sk : affected_lod_supers) {
            if (auto it = lod_super_members_.find(sk); it != lod_super_members_.end()) {
                bool any_left = false;
                for (const auto& m : it->second) {
                    if (!lod_edit_set.contains(m) && !loaded_3d_detailed_chunks.contains(m)) {
                        rebuild_lod_targets.push_back(m);
                        any_left = true;
                    }
                }
                if (!any_left) {
                    evict_lod_keys.push_back(sk);
                }
            } else {
                evict_lod_keys.push_back(sk);
            }
        }
    }

    // Для крупных инкрементальных правок (> 16 чанков), 4x4 батчинга или правок поверх LOD обновляем
    // ТОЛЬКО затронутые чанки в многопотоке без сброса всей 3D-сцены!
    if (streaming_scene_initialized && streaming_atlas_ != nullptr &&
        (targets.size() > 16 || active_scene_batched_4x4 || !lod_removed_covered.empty())) {
        const auto [ref_x, ref_z] = resolve_streaming_focus_xz(*this);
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
            quiet_log,
            std::move(evict_lod_keys),
            std::move(rebuild_lod_targets),
            {},
            std::move(lod_removed_covered));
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
    v_opts.world_min_y = session->min_valid_y();
    v_opts.animatable_split.enabled = false;
    // Viewport packer consumes static batches only; never split missing cubes or display entities into separated_objects!
    v_opts.separate_display_entities = false;
    if (v_opts.missing_block_mode == mmep::mesher::MissingBlockMode::SeparateNode) {
        v_opts.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
    }
    v_opts.surface_only = active_scene_surface_only;
    v_opts.surface_skip_nether_ceiling = (is_nether && v_opts.surface_only && !v_opts.custom_y_cut_enabled);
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
    const auto [ref_x, ref_z] = resolve_streaming_focus_xz(*this);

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
    const int lod_r = std::clamp(settings.lod_distance_chunks, 8, 64);
    // Outer LOD ring only exists when stream radius actually extends beyond lod_r (avoids det_evict_radius > radius empty ring!)
    const bool lod_ring_active =
        can_incremental && settings.enable_distant_lod && (radius > lod_r) &&
        !mesh_options.hide_stone_and_deepslate && mesh_options.only_block_substring.empty();
    const int detailed_radius = lod_ring_active ? std::min(radius, lod_r) : radius;
    const std::int64_t det_r2 = static_cast<std::int64_t>(detailed_radius) * static_cast<std::int64_t>(detailed_radius);
    const int det_evict_radius = lod_ring_active ? std::min(radius, lod_r + 5) : evict_radius;
    const std::int64_t det_evict_r2 =
        static_cast<std::int64_t>(det_evict_radius) * static_cast<std::int64_t>(det_evict_radius);

    std::vector<mmep::world::ChunkPos> targets;
    std::vector<mmep::world::ChunkPos> incremental_lod_add;
    if (!world_existing_chunks.empty()) {
        for (const auto& c : world_existing_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
            const std::int64_t d2 = dx * dx + dz * dz;
            if (d2 <= det_r2) {
                if (!can_incremental || !loaded_3d_detailed_chunks.contains(c)) {
                    targets.push_back(c);
                }
            } else if (lod_ring_active && d2 <= r2) {
                if (!loaded_3d_detailed_chunks.contains(c) && !loaded_3d_lod_chunks.contains(c)) {
                    incremental_lod_add.push_back(c);
                }
            }
        }
    } else {
        const int fallback_r = std::min(detailed_radius, 8);
        for (int dz = -fallback_r; dz <= fallback_r; ++dz) {
            for (int dx = -fallback_r; dx <= fallback_r; ++dx) {
                if (dx * dx + dz * dz <= fallback_r * fallback_r) {
                    const mmep::world::ChunkPos c{center_chunk.x + dx, center_chunk.z + dz};
                    if (!can_incremental || !loaded_3d_detailed_chunks.contains(c)) {
                        targets.push_back(c);
                    }
                }
            }
        }
    }

    std::vector<mmep::world::ChunkPos> evict;
    std::vector<mmep::world::ChunkPos> evict_detailed;
    std::vector<mmep::world::ChunkPos> evict_lod_keys;
    std::vector<mmep::world::ChunkPos> rebuild_lod_targets;
    std::vector<mmep::world::ChunkPos> lod_removed_covered;

    if (can_incremental) {
        if (active_scene_batched_4x4) {
            for (const auto& [sk, members] : detailed_super_members_) {
                bool all_outside = !members.empty();
                for (const auto& m : members) {
                    const std::int64_t dx = static_cast<std::int64_t>(m.x) - center_chunk.x;
                    const std::int64_t dz = static_cast<std::int64_t>(m.z) - center_chunk.z;
                    if (dx * dx + dz * dz <= det_evict_r2) {
                        all_outside = false;
                        break;
                    }
                }
                if (all_outside) {
                    evict.push_back(sk);
                    for (const auto& m : members) {
                        evict_detailed.push_back(m);
                        if (lod_ring_active) {
                            const std::int64_t dx = static_cast<std::int64_t>(m.x) - center_chunk.x;
                            const std::int64_t dz = static_cast<std::int64_t>(m.z) - center_chunk.z;
                            if (dx * dx + dz * dz <= r2) {
                                incremental_lod_add.push_back(m);
                            }
                        }
                    }
                }
            }
        } else {
            for (const auto& c : loaded_3d_detailed_chunks) {
                const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
                const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
                const std::int64_t d2 = dx * dx + dz * dz;
                if (d2 > det_evict_r2) {
                    evict.push_back(c);
                    evict_detailed.push_back(c);
                    if (lod_ring_active && d2 <= r2) {
                        incremental_lod_add.push_back(c);
                    }
                }
            }
        }
        // Выгружаем LOD супер-чанки, ушедшие за пределы evict_radius (если сцена не «Весь мир»)
        std::set<mmep::world::ChunkPos> evicted_lod_supers;
        if (!active_scene_whole_world && !lod_super_members_.empty()) {
            for (const auto& [sk, members] : lod_super_members_) {
                bool all_outside = !members.empty();
                for (const auto& m : members) {
                    const std::int64_t dx = static_cast<std::int64_t>(m.x) - center_chunk.x;
                    const std::int64_t dz = static_cast<std::int64_t>(m.z) - center_chunk.z;
                    if (dx * dx + dz * dz <= evict_r2) {
                        all_outside = false;
                        break;
                    }
                }
                if (all_outside) {
                    evicted_lod_supers.insert(sk);
                    evict_lod_keys.push_back(sk);
                    for (const auto& m : members) {
                        lod_removed_covered.push_back(m);
                    }
                }
            }
        }
        // Объединяем все добавляемые/обновляемые LOD-чанки в единый дедуплицированный набор rebuild_lod_set,
        // строго исключая переходящие в детализацию (targets) и остающиеся детальными чанки!
        if (!incremental_lod_add.empty() || (!targets.empty() && !loaded_3d_lod_chunks.empty())) {
            std::set<mmep::world::ChunkPos> upgrade_set;
            std::set<mmep::world::ChunkPos> evict_det_set(evict_detailed.begin(), evict_detailed.end());
            std::set<mmep::world::ChunkPos> affected_lod_supers;
            for (const auto& c : targets) {
                if (loaded_3d_lod_chunks.contains(c)) {
                    upgrade_set.insert(c);
                    lod_removed_covered.push_back(c);
                    affected_lod_supers.insert(chunk_super_key_4x4(c));
                }
            }
            std::set<mmep::world::ChunkPos> rebuild_lod_set;
            for (const auto& c : incremental_lod_add) {
                if (!upgrade_set.contains(c)) {
                    rebuild_lod_set.insert(c);
                    affected_lod_supers.insert(chunk_super_key_4x4(c));
                }
            }
            for (const auto& sk : affected_lod_supers) {
                if (evicted_lod_supers.contains(sk)) {
                    continue;
                }
                if (auto it = lod_super_members_.find(sk); it != lod_super_members_.end()) {
                    for (const auto& m : it->second) {
                        if (!upgrade_set.contains(m) &&
                            (!loaded_3d_detailed_chunks.contains(m) || evict_det_set.contains(m))) {
                            rebuild_lod_set.insert(m);
                        }
                    }
                }
            }
            std::set<mmep::world::ChunkPos> rebuilt_supers;
            for (const auto& c : rebuild_lod_set) {
                rebuilt_supers.insert(chunk_super_key_4x4(c));
                rebuild_lod_targets.push_back(c);
            }
            for (const auto& sk : affected_lod_supers) {
                if (!rebuilt_supers.contains(sk)) {
                    evict_lod_keys.push_back(sk);
                }
            }
            std::erase_if(evict_lod_keys, [&](const mmep::world::ChunkPos& sk) {
                return rebuilt_supers.contains(sk);
            });
            std::sort(evict_lod_keys.begin(), evict_lod_keys.end());
            evict_lod_keys.erase(std::unique(evict_lod_keys.begin(), evict_lod_keys.end()), evict_lod_keys.end());
        }
        // При 4x4 батчинге дополняем targets сиблингами тех же супер-групп, чтобы обновление было целостным
        // (исключая чанки, только что запланированные к выгрузке!)
        if (active_scene_batched_4x4 && !targets.empty()) {
            std::set<mmep::world::ChunkPos> evict_det_set_for_targets(evict_detailed.begin(), evict_detailed.end());
            std::set<mmep::world::ChunkPos> merged_targets(targets.begin(), targets.end());
            std::set<mmep::world::ChunkPos> touched_supers;
            for (const auto& c : targets) {
                touched_supers.insert(chunk_super_key_4x4(c));
            }
            for (const auto& sk : touched_supers) {
                if (auto it = detailed_super_members_.find(sk); it != detailed_super_members_.end()) {
                    for (const auto& m : it->second) {
                        if (!evict_det_set_for_targets.contains(m)) {
                            merged_targets.insert(m);
                        }
                    }
                }
            }
            targets.assign(merged_targets.begin(), merged_targets.end());
        }
        if (targets.empty() && evict.empty() && evict_lod_keys.empty() && rebuild_lod_targets.empty()) {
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
        false,
        false,
        std::move(evict_lod_keys),
        std::move(rebuild_lod_targets),
        std::move(evict_detailed),
        std::move(lod_removed_covered));
}

void AppState::start_viewport_mesh_whole_world_surface() {
    if (session == nullptr || vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед загрузкой 3D-сцены.");
        return;
    }
    index_all_regions_up_to(16384);
    if (world_existing_chunks.empty()) {
        log_status(StatusSeverity::Warning, "В текущем измерении не найдено сгенерированных чанков.");
        return;
    }

    const auto [ref_x, ref_z] = resolve_streaming_focus_xz(*this);
    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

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
    // Снимаем искусственный лимит 8192: реальные границы диктуются только лимитом VRAM/RAM в настройках
    constexpr std::size_t whole_world_cap = 65536ULL;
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

void AppState::maybe_upgrade_nearby_lod_chunks() {
    if (!streaming_scene_initialized ||
        streaming_atlas_ == nullptr ||
        !settings.enable_distant_lod ||
        !stream_auto_follow_camera ||
        (loaded_3d_lod_chunks.empty() && (!active_scene_whole_world || loaded_3d_detailed_chunks.size() <= 64)) ||
        session == nullptr ||
        viewport_mode == ViewportMode::Map2D ||
        is_job_running() ||
        has_pending_stream_batches()) {
        return;
    }

    const auto [ref_x, ref_z] = resolve_streaming_focus_xz(*this);
    const mmep::world::ChunkPos cur_c{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    if (has_lod_upgrade_check &&
        std::abs(cur_c.x - last_lod_upgrade_check_chunk.x) < 2 &&
        std::abs(cur_c.z - last_lod_upgrade_check_chunk.z) < 2) {
        return;
    }
    last_lod_upgrade_check_chunk = cur_c;
    has_lod_upgrade_check = true;

    const int raw_lod_r = std::clamp(settings.lod_distance_chunks, 8, 64);
    const int stream_r = std::clamp(stream_radius_chunks, 4, 128);
    const int lod_r = active_scene_whole_world ? raw_lod_r : std::min(raw_lod_r, stream_r);
    const std::int64_t lod_r2 = static_cast<std::int64_t>(lod_r) * static_cast<std::int64_t>(lod_r);
    const std::int64_t stream_r2 = static_cast<std::int64_t>(stream_r) * static_cast<std::int64_t>(stream_r);
    const std::size_t max_gpu_bytes =
        std::clamp<std::size_t>(stream_max_gpu_mb, 128, 131072) * 1024ULL * 1024ULL;
    const std::size_t resident_gpu_bytes = current_gpu_geometry_bytes.load(std::memory_order_relaxed);
    const bool vram_high = (resident_gpu_bytes >= (max_gpu_bytes * 70ULL) / 100ULL);
    // Двунаправленное кольцо LOD: дальние детальные чанки за порогом (lod_r + 6, либо lod_r + 2 при >70% VRAM)
    // автоматически понижаются обратно в компактный 4x4 LOD, чтобы VRAM не росла бесконечно при полёте (фикс 9.4 ГБ)!
    const int raw_downgrade_r = vram_high ? (lod_r + 2) : (lod_r + 6);
    const int downgrade_r = active_scene_whole_world
        ? raw_downgrade_r
        : std::max(lod_r, std::min(raw_downgrade_r, stream_r));
    const std::int64_t downgrade_r2 =
        static_cast<std::int64_t>(downgrade_r) * static_cast<std::int64_t>(downgrade_r);

    std::vector<mmep::world::ChunkPos> evict_chunks;
    std::vector<mmep::world::ChunkPos> evict_detailed;
    std::set<mmep::world::ChunkPos> downgrade_to_lod_set;
    if (active_scene_batched_4x4) {
        for (const auto& [sk, members] : detailed_super_members_) {
            bool all_far = !members.empty();
            for (const auto& m : members) {
                const std::int64_t dx = static_cast<std::int64_t>(m.x) - cur_c.x;
                const std::int64_t dz = static_cast<std::int64_t>(m.z) - cur_c.z;
                if (dx * dx + dz * dz <= downgrade_r2) {
                    all_far = false;
                    break;
                }
            }
            if (all_far) {
                evict_chunks.push_back(sk);
                for (const auto& m : members) {
                    evict_detailed.push_back(m);
                    const std::int64_t dx = static_cast<std::int64_t>(m.x) - cur_c.x;
                    const std::int64_t dz = static_cast<std::int64_t>(m.z) - cur_c.z;
                    if (active_scene_whole_world || dx * dx + dz * dz <= stream_r2) {
                        downgrade_to_lod_set.insert(m);
                    }
                }
            }
        }
    } else {
        for (const auto& c : loaded_3d_detailed_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - cur_c.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - cur_c.z;
            const std::int64_t d2 = dx * dx + dz * dz;
            if (d2 > downgrade_r2) {
                evict_chunks.push_back(c);
                evict_detailed.push_back(c);
                if (active_scene_whole_world || d2 <= stream_r2) {
                    downgrade_to_lod_set.insert(c);
                }
            }
        }
    }

    std::vector<mmep::world::ChunkPos> upgrade_candidates;
    upgrade_candidates.reserve(256);
    // Если VRAM уже > 90% и понизить нечего — не запускаем новый апгрейд, пока не освободится бюджет
    if (resident_gpu_bytes < (max_gpu_bytes * 90ULL) / 100ULL || !evict_chunks.empty()) {
        for (const auto& c : loaded_3d_lod_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - cur_c.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - cur_c.z;
            if (dx * dx + dz * dz <= lod_r2) {
                upgrade_candidates.push_back(c);
            }
        }
    }
    if (upgrade_candidates.empty() && evict_chunks.empty()) {
        return;
    }

    std::sort(upgrade_candidates.begin(), upgrade_candidates.end(), [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - cur_c.x) * (a.x - cur_c.x) +
            static_cast<std::int64_t>(a.z - cur_c.z) * (a.z - cur_c.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - cur_c.x) * (b.x - cur_c.x) +
            static_cast<std::int64_t>(b.z - cur_c.z) * (b.z - cur_c.z);
        return (da != db) ? (da < db) : (a < b);
    });

    constexpr std::size_t kMaxUpgradeBurst = 192ULL;
    const bool has_more_waves = (upgrade_candidates.size() > kMaxUpgradeBurst);
    if (has_more_waves) {
        upgrade_candidates.resize(kMaxUpgradeBurst);
        // Разрешаем немедленный следующий заход после окончания текущей волны
        has_lod_upgrade_check = false;
    }

    std::set<mmep::world::ChunkPos> upgrade_set(upgrade_candidates.begin(), upgrade_candidates.end());
    std::set<mmep::world::ChunkPos> affected_lod_supers;
    for (const auto& c : upgrade_candidates) {
        affected_lod_supers.insert(chunk_super_key_4x4(c));
    }
    for (const auto& c : downgrade_to_lod_set) {
        affected_lod_supers.insert(chunk_super_key_4x4(c));
    }

    std::vector<mmep::world::ChunkPos> evict_lod_keys;
    std::set<mmep::world::ChunkPos> rebuild_lod_set = downgrade_to_lod_set;
    for (const auto& sk : affected_lod_supers) {
        if (auto it = lod_super_members_.find(sk); it != lod_super_members_.end()) {
            bool any_left = false;
            for (const auto& m : it->second) {
                if (!upgrade_set.contains(m) &&
                    (!loaded_3d_detailed_chunks.contains(m) || downgrade_to_lod_set.contains(m))) {
                    rebuild_lod_set.insert(m);
                    any_left = true;
                }
            }
            if (!any_left && downgrade_to_lod_set.empty()) {
                evict_lod_keys.push_back(sk);
            }
        } else if (downgrade_to_lod_set.empty()) {
            evict_lod_keys.push_back(sk);
        }
    }
    // Если среди affected_lod_supers есть супер-чанки, у которых не осталось ни одного участника в rebuild_lod_set — выгружаем их
    {
        std::set<mmep::world::ChunkPos> rebuilt_supers;
        for (const auto& c : rebuild_lod_set) {
            rebuilt_supers.insert(chunk_super_key_4x4(c));
        }
        for (const auto& sk : affected_lod_supers) {
            if (!rebuilt_supers.contains(sk)) {
                evict_lod_keys.push_back(sk);
            }
        }
        std::sort(evict_lod_keys.begin(), evict_lod_keys.end());
        evict_lod_keys.erase(std::unique(evict_lod_keys.begin(), evict_lod_keys.end()), evict_lod_keys.end());
    }
    std::vector<mmep::world::ChunkPos> rebuild_lod_targets(rebuild_lod_set.begin(), rebuild_lod_set.end());

    std::vector<mmep::world::ChunkPos> lod_removed = upgrade_candidates;
    if (active_scene_batched_4x4 && !upgrade_candidates.empty()) {
        std::set<mmep::world::ChunkPos> expanded(upgrade_candidates.begin(), upgrade_candidates.end());
        std::set<mmep::world::ChunkPos> evict_det_set(evict_detailed.begin(), evict_detailed.end());
        for (const auto& c : upgrade_candidates) {
            const auto sk = chunk_super_key_4x4(c);
            if (auto it = detailed_super_members_.find(sk); it != detailed_super_members_.end()) {
                for (const auto& m : it->second) {
                    if (!evict_det_set.contains(m)) {
                        expanded.insert(m);
                    }
                }
            }
        }
        upgrade_candidates.assign(expanded.begin(), expanded.end());
        std::sort(upgrade_candidates.begin(), upgrade_candidates.end(), [&](const auto& a, const auto& b) {
            const std::int64_t da =
                static_cast<std::int64_t>(a.x - cur_c.x) * (a.x - cur_c.x) +
                static_cast<std::int64_t>(a.z - cur_c.z) * (a.z - cur_c.z);
            const std::int64_t db =
                static_cast<std::int64_t>(b.x - cur_c.x) * (b.x - cur_c.x) +
                static_cast<std::int64_t>(b.z - cur_c.z) * (b.z - cur_c.z);
            return (da != db) ? (da < db) : (a < b);
        });
    }

    const mmep::world::BlockPos clip_lo{
        loaded_3d_min.x, world_bounds_min_y, loaded_3d_min.z};
    const mmep::world::BlockPos clip_hi{
        loaded_3d_max.x, world_bounds_max_y, loaded_3d_max.z};

    start_streaming_3d_chunks(
        std::move(upgrade_candidates),
        std::move(evict_chunks),
        clip_lo,
        clip_hi,
        false,
        false,
        cur_c,
        active_scene_surface_only,
        true,
        std::move(evict_lod_keys),
        std::move(rebuild_lod_targets),
        std::move(evict_detailed),
        std::move(lod_removed));
}

void AppState::maybe_trigger_auto_camera_stream() {
    if (!stream_auto_follow_camera ||
        !streaming_scene_initialized ||
        active_scene_whole_world ||
        session == nullptr ||
        viewport_mode == ViewportMode::Map2D ||
        is_job_running() ||
        has_pending_stream_batches()) {
        return;
    }

    const auto [ref_x, ref_z] = resolve_streaming_focus_xz(*this);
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
        const auto [cam_x, cam_z] = resolve_streaming_focus_xz(*this);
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

void AppState::clear_ram_mesh_cache() {
    {
        std::lock_guard lock(ram_mesh_cache_mutex_);
        std::map<mmep::world::ChunkPos, RamMeshCacheEntry>{}.swap(ram_mesh_map_);
        std::list<mmep::world::ChunkPos>{}.swap(ram_mesh_lru_);
        ram_mesh_bytes_ = 0;
        std::string{}.swap(ram_mesh_sig_);
    }
    release_unused_heap_memory();
}

void AppState::invalidate_ram_mesh_cache_chunks(const std::vector<mmep::world::ChunkPos>& chunks) {
    std::lock_guard lock(ram_mesh_cache_mutex_);
    if (ram_mesh_map_.empty()) {
        return;
    }
    for (const auto& c : chunks) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const mmep::world::ChunkPos np{c.x + dx, c.z + dz};
                if (auto it = ram_mesh_map_.find(np); it != ram_mesh_map_.end()) {
                    ram_mesh_bytes_ = (ram_mesh_bytes_ >= it->second.bytes) ? (ram_mesh_bytes_ - it->second.bytes) : 0;
                    ram_mesh_lru_.erase(it->second.lru_it);
                    ram_mesh_map_.erase(it);
                }
            }
        }
    }
}

std::pair<std::size_t, std::size_t> AppState::ram_mesh_cache_stats() const {
    std::lock_guard lock(ram_mesh_cache_mutex_);
    return {ram_mesh_map_.size(), ram_mesh_bytes_};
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
    bool quiet_log,
    std::vector<mmep::world::ChunkPos> evict_lod_keys,
    std::vector<mmep::world::ChunkPos> rebuild_lod_targets,
    std::vector<mmep::world::ChunkPos> evict_detailed_chunks,
    std::vector<mmep::world::ChunkPos> lod_removed_covered) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
            return;
        }
    }

    const std::size_t total_targets = sorted_targets.size() + rebuild_lod_targets.size();
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    mmep::mesher::MeshOptions m_opts = mesh_options;
    m_opts.world_min_y = session->min_valid_y();
    m_opts.animatable_split.enabled = false;
    // Viewport packer renders static batches only; keep missing blocks and display entities inside static batches!
    m_opts.separate_display_entities = false;
    if (m_opts.missing_block_mode == mmep::mesher::MissingBlockMode::SeparateNode) {
        m_opts.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
    }
    // При просмотре «Выдел.» (clip_xz_to_box) считаем блоки снаружи рамки воздухом, чтобы срез стен был сплошным (фикс полых стен)!
    m_opts.treat_outside_bounds_as_air = clip_xz_to_box;
    // Дальний LOD включаем ТОЛЬКО в динамическом режиме (Динамика / auto-follow) —
    // в режиме «Статика» сохраняем чистые детальные чанки без принудительного даунгрейда в LOD.
    // Также отключаем LOD в X-Ray и фильтре «Только блок», чтобы не скрывать подземные руды.
    const bool xray_or_only_filter =
        m_opts.hide_stone_and_deepslate || !m_opts.only_block_substring.empty();
    const bool use_distant_lod =
        reset_scene && !clip_xz_to_box && !xray_or_only_filter &&
        stream_auto_follow_camera && settings.enable_distant_lod && (sorted_targets.size() > 64);
    const int lod_dist_chunks = std::clamp(settings.lod_distance_chunks, 8, 64);

    // Если включён дальний LOD, ближних детальных чанков немного (~pi*lod_dist^2), поэтому
    // НЕ включаем автоматически surface_only ради 40 000 дальних чанков — сохраняем полные интерьеры зданий вблизи!
    std::size_t foreground_targets_est = total_targets;
    if (use_distant_lod) {
        const std::size_t approx_near =
            static_cast<std::size_t>(3.15 * static_cast<double>(lod_dist_chunks) * static_cast<double>(lod_dist_chunks));
        foreground_targets_est = std::min(total_targets, approx_near);
    }
    const bool auto_surface =
        (settings.auto_surface_threshold_chunks > 0 &&
         foreground_targets_est > static_cast<std::size_t>(settings.auto_surface_threshold_chunks));
    if (surface_render_mode == SurfaceRenderMode::ForceFullCaves) {
        m_opts.surface_only = false;
    } else if (surface_render_mode == SurfaceRenderMode::ForceSurface) {
        m_opts.surface_only = true;
    } else if (use_distant_lod && force_surface_only && !mesh_options.surface_only) {
        // В режиме «Весь мир» с активным LOD ближние чанки оставляем полными (не вырезаем этажи небоскрёбов под крышей!)
        m_opts.surface_only = auto_surface;
    } else {
        m_opts.surface_only =
            force_surface_only || mesh_options.surface_only ||
            (reset_scene ? auto_surface : active_scene_surface_only);
    }
    m_opts.surface_skip_nether_ceiling = (is_nether && m_opts.surface_only && !m_opts.custom_y_cut_enabled);
    if (m_opts.surface_only) {
        m_opts.surface_margin_below = std::max(m_opts.surface_margin_below, 8);
    }
    const bool use_batched_4x4 = reset_scene
        ? (!clip_xz_to_box && (sorted_targets.size() > 512ULL || active_scene_whole_world))
        : active_scene_batched_4x4;
    if (reset_scene) {
        active_scene_surface_only = m_opts.surface_only;
        active_scene_clip_xz = clip_xz_to_box;
        active_scene_clip_lo = clip_lo;
        active_scene_clip_hi = clip_hi;
        active_scene_batched_4x4 = use_batched_4x4;
    }
    // В режиме «Полн. (пещеры)» НЕ вырезаем замкнутые пещеры, чтобы подземелья всегда были видны полностью!
    // В режиме Авто — отключаем cull_caves для <=64 чанков и включаем для крупных сцен без surface_only.
    m_opts.cull_caves =
        !m_opts.surface_only &&
        (surface_render_mode != SurfaceRenderMode::ForceFullCaves) &&
        (stream_cull_caves_auto && total_targets > 64);
    m_opts.center_xz_origin = false;

    const bool use_ram_cache = settings.enable_ram_mesh_cache && !clip_xz_to_box;
    const std::size_t ram_cache_limit_bytes =
        static_cast<std::size_t>(std::clamp(settings.ram_mesh_cache_mb, 256, 32768)) * 1024ULL * 1024ULL;
    auto build_ram_mesh_sig = [&](std::uint64_t atlas_gen) {
        std::ostringstream sig;
        sig << reinterpret_cast<std::uintptr_t>(session.get()) << '|'
            << vfs_generation << '|'
            << atlas_gen << '|'
            << (m_opts.face_culling ? 1 : 0) << '|'
            << (m_opts.treat_outside_bounds_as_air ? 1 : 0) << '|'
            << (m_opts.surface_only ? 1 : 0) << '|'
            << (m_opts.surface_skip_nether_ceiling ? 1 : 0) << '|'
            << (m_opts.custom_y_cut_enabled ? 1 : 0) << '|' << m_opts.custom_y_cut_max << '|'
            << m_opts.surface_margin_below << '|'
            << m_opts.biome_blend_radius << '|'
            << (m_opts.cull_caves ? 1 : 0) << '|'
            << (m_opts.cull_void_bottom ? 1 : 0) << '|' << m_opts.world_min_y << '|'
            << (m_opts.include_fluids ? 1 : 0) << '|'
            << (m_opts.include_entities ? 1 : 0) << '|'
            << (m_opts.include_display_entities ? 1 : 0) << '|'
            << (m_opts.include_generic_mob_markers ? 1 : 0) << '|'
            << (m_opts.solid_leaves ? 1 : 0) << '|'
            << (m_opts.show_barrier_blocks ? 1 : 0) << '|'
            << (m_opts.emit_missing_cubes ? 1 : 0) << '|'
            << (m_opts.colorize_missing_blocks ? 1 : 0) << '|'
            << (m_opts.deduplicate_double_sided_faces ? 1 : 0) << '|'
            << (m_opts.highlight_missing_blocks ? 1 : 0) << '|'
            << static_cast<int>(m_opts.missing_block_mode) << '|'
            << (m_opts.hide_plants ? 1 : 0) << '|'
            << (m_opts.hide_stone_and_deepslate ? 1 : 0) << '|'
            << m_opts.only_block_substring << '|'
            << m_opts.excluded_block_ids.size();
        for (const auto& ex : m_opts.excluded_block_ids) {
            sig << ',' << ex;
        }
        return sig.str();
    };
    const std::string cur_ram_sig = use_ram_cache ? build_ram_mesh_sig(streaming_atlas_generation_) : std::string{};

    ensure_streaming_atlas();
    bool sig_matched = false;
    if (use_ram_cache) {
        std::lock_guard lock(ram_mesh_cache_mutex_);
        if (ram_mesh_sig_ == cur_ram_sig && !ram_mesh_sig_.empty()) {
            sig_matched = true;
        } else {
            ram_mesh_map_.clear();
            ram_mesh_lru_.clear();
            ram_mesh_bytes_ = 0;
            ram_mesh_sig_ = cur_ram_sig;
        }
    }
    if (reset_scene) {
        if (!use_ram_cache || !sig_matched) {
            streaming_atlas_->reset();
            ++streaming_atlas_generation_;
            // КРИТИЧНО: после сброса DynamicTextureAtlas все старые UV-координаты в RAM-кэше
            // становятся невалидными! Очищаем кэш БЕЗУСЛОВНО (даже если use_ram_cache == false,
            // например при переключении «Весь мир» -> «Выдел.» -> «Вокруг»!).
            {
                std::lock_guard lock(ram_mesh_cache_mutex_);
                ram_mesh_map_.clear();
                ram_mesh_lru_.clear();
                ram_mesh_bytes_ = 0;
                ram_mesh_sig_.clear();
            }
            if (use_ram_cache) {
                const std::string new_sig = build_ram_mesh_sig(streaming_atlas_generation_);
                std::lock_guard lock(ram_mesh_cache_mutex_);
                ram_mesh_sig_ = new_sig;
            }
        }
        loaded_3d_chunks.clear();
        loaded_3d_detailed_chunks.clear();
        loaded_3d_lod_chunks.clear();
        detailed_super_members_.clear();
        lod_super_members_.clear();
        queued_incremental_remesh_.clear();
        has_loaded_3d_bounds = false;
        has_lod_upgrade_check = false;
        streaming_scene_initialized = false;
        request_clear_gpu_scene = false;
    }

    const unsigned int workers = resolved_worker_thread_count();
    const std::size_t max_gpu_bytes =
        std::clamp<std::size_t>(stream_max_gpu_mb, 128, 131072) * 1024ULL * 1024ULL;
    const std::size_t initial_gpu_bytes =
        reset_scene ? 0ULL : current_gpu_geometry_bytes.load(std::memory_order_relaxed);
    const std::uint64_t soft_rss_budget =
        (safe_rss_budget_bytes > 0) ? safe_rss_budget_bytes : compute_safe_rss_budget_bytes();

    mmep::world::WorldSession* session_ptr = session.get();
    const std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;
    const std::shared_ptr<const mmep::assets::ModAdapterRegistry> adapters_snap = mod_adapters;
    const std::shared_ptr<const mmep::mod_codecs::ModCodecRegistry> codecs_snap = mod_codecs_registry;
    m_opts.adapters = adapters_snap.get();
    m_opts.mod_codecs = codecs_snap.get();
    mmep::render::DynamicTextureAtlas* atlas_ptr = streaming_atlas_.get();

    last_stream_center_chunk = center_chunk;
    has_stream_center = true;
    pending_chunk_updates.clear();

    if (!quiet_log) {
        spdlog::info(
            "3D-стриминг старт ({} пот.): чанков={}, выгрузка={}, центр=({},{}), surface_only={}, batched_4x4={}, cull_caves={}, лимит VRAM={} МиБ, мягкий лимит RAM={} МиБ",
            workers,
            total_targets,
            evict_chunks.size(),
            center_chunk.x,
            center_chunk.z,
            m_opts.surface_only ? "on" : "off",
            use_batched_4x4 ? "on" : "off",
            m_opts.cull_caves ? "on" : "off",
            max_gpu_bytes / (1024ULL * 1024ULL),
            soft_rss_budget / (1024ULL * 1024ULL));
    }

    {
        std::lock_guard lock(job.mutex);
        // Preserve any un-uploaded dirty atlas rows from pending fast-path batches before clearing
        // so streaming_atlas_ re-uploads them and newly interned textures never stay permanently black.
        if (!reset_scene && streaming_atlas_ != nullptr) {
            for (const auto& pending_batch : job.stream_batches) {
                if (pending_batch.reset_scene) {
                    streaming_atlas_->mark_dirty_rows(0, streaming_atlas_->height());
                } else if (pending_batch.dirty_y_height > 0) {
                    streaming_atlas_->mark_dirty_rows(
                        pending_batch.dirty_y_start,
                        pending_batch.dirty_y_start + pending_batch.dirty_y_height);
                }
            }
        }
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = true;
        job.is_bulk_edit = false;
        job.is_map_2d_on_worker = false;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.stream_batches.clear();
        in_flight_stream_gpu_bytes.store(0, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = total_targets;
        job.stage = quiet_log
            ? "Обновление 3D..."
            : ("3D-прогрузка (" + std::to_string(workers) + " пот.): 0 / " +
               std::to_string(total_targets) + " чанков...");
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this,
                                  session_ptr,
                                  is_nether,
                                  vfs_snap,
                                  adapters_snap,
                                  codecs_snap,
                                  atlas_ptr,
                                  targets = std::move(sorted_targets),
                                  evict = std::move(evict_chunks),
                                  evict_detailed = std::move(evict_detailed_chunks),
                                  evict_lod = std::move(evict_lod_keys),
                                  rebuild_lod = std::move(rebuild_lod_targets),
                                  lod_removed = std::move(lod_removed_covered),
                                  clip_lo,
                                  clip_hi,
                                  clip_xz_to_box,
                                  reset_scene,
                                  center_chunk,
                                  use_distant_lod,
                                  use_batched_4x4,
                                  lod_dist_chunks,
                                  quiet_log,
                                  m_opts,
                                  workers,
                                  max_gpu_bytes,
                                  initial_gpu_bytes,
                                  soft_rss_budget,
                                  use_ram_cache,
                                  ram_cache_limit_bytes]() mutable {
        (void)adapters_snap;
        (void)codecs_snap;
        try {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::TextureRegistry textures(*vfs_snap);

        auto ram_cache_try_get = [&](mmep::world::ChunkPos cpos, mmep::render::PackedChunkMesh& out) -> bool {
            if (!use_ram_cache) {
                return false;
            }
            std::lock_guard lock(ram_mesh_cache_mutex_);
            auto it = ram_mesh_map_.find(cpos);
            if (it == ram_mesh_map_.end()) {
                return false;
            }
            ram_mesh_lru_.splice(ram_mesh_lru_.begin(), ram_mesh_lru_, it->second.lru_it);
            out = it->second.mesh;
            return true;
        };
        std::uint64_t cached_wave_rss = get_process_rss_bytes();
        std::size_t ram_put_counter = 0;
        auto ram_cache_put = [&](mmep::world::ChunkPos cpos, const mmep::render::PackedChunkMesh& packed) {
            if (!use_ram_cache) {
                return;
            }
            const std::size_t entry_bytes = packed.estimated_gpu_bytes() + sizeof(RamMeshCacheEntry);
            if (entry_bytes > ram_cache_limit_bytes) {
                return;
            }
            if ((ram_put_counter++ & 15ULL) == 0ULL) {
                cached_wave_rss = get_process_rss_bytes();
            }
            if (cached_wave_rss > 0 && soft_rss_budget > 0 &&
                cached_wave_rss + entry_bytes > (soft_rss_budget * 85ULL) / 100ULL) {
                return;
            }
            std::lock_guard lock(ram_mesh_cache_mutex_);
            if (auto it = ram_mesh_map_.find(cpos); it != ram_mesh_map_.end()) {
                ram_mesh_bytes_ = (ram_mesh_bytes_ >= it->second.bytes) ? (ram_mesh_bytes_ - it->second.bytes) : 0;
                ram_mesh_lru_.erase(it->second.lru_it);
                ram_mesh_map_.erase(it);
            }
            while (!ram_mesh_lru_.empty() && ram_mesh_bytes_ + entry_bytes > ram_cache_limit_bytes) {
                const mmep::world::ChunkPos old_key = ram_mesh_lru_.back();
                ram_mesh_lru_.pop_back();
                if (auto oit = ram_mesh_map_.find(old_key); oit != ram_mesh_map_.end()) {
                    ram_mesh_bytes_ = (ram_mesh_bytes_ >= oit->second.bytes) ? (ram_mesh_bytes_ - oit->second.bytes) : 0;
                    ram_mesh_map_.erase(oit);
                }
            }
            ram_mesh_lru_.push_front(cpos);
            ram_mesh_map_.emplace(cpos, RamMeshCacheEntry{packed, entry_bytes, ram_mesh_lru_.begin()});
            ram_mesh_bytes_ += entry_bytes;
        };

        // Разделяем чанки на детальные (ближние к камере) и дальние LOD (группируются в супер-чанки 4x4)
        mmep::world::ChunkPos effective_lod_center = center_chunk;
        std::vector<mmep::world::ChunkPos> near_targets;
        std::vector<mmep::world::ChunkPos> far_targets;
        if (use_distant_lod) {
            const std::int64_t lod_r2 =
                static_cast<std::int64_t>(lod_dist_chunks) * static_cast<std::int64_t>(lod_dist_chunks);
            auto partition_around = [&](mmep::world::ChunkPos pivot) {
                near_targets.clear();
                far_targets.clear();
                near_targets.reserve(std::min<std::size_t>(targets.size(), 4096ULL));
                far_targets.reserve(targets.size());
                for (const auto& c : targets) {
                    const std::int64_t dx = static_cast<std::int64_t>(c.x) - pivot.x;
                    const std::int64_t dz = static_cast<std::int64_t>(c.z) - pivot.z;
                    if (dx * dx + dz * dz <= lod_r2) {
                        near_targets.push_back(c);
                    } else {
                        far_targets.push_back(c);
                    }
                }
            };
            partition_around(effective_lod_center);
            // Если камера висит над пустотой далеко от суши (0 ближних чанков),
            // привязываем детальный круг к ближайшему существующему острову!
            if (near_targets.empty() && !targets.empty()) {
                effective_lod_center = targets.front();
                partition_around(effective_lod_center);
            }
        } else {
            near_targets = std::move(targets);
        }
        if (!rebuild_lod.empty()) {
            far_targets.insert(far_targets.end(), rebuild_lod.begin(), rebuild_lod.end());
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
        // Track VRAM without deadlocking incremental edits or evictions:
        // - If this wave evicts chunks, flush evicts FIRST so GPU frees memory before measuring budget.
        // - If this wave is a small in-place incremental remesh of already-loaded chunks (e.g. brush/Undo),
        //   bypass the VRAM guard so user edits are NEVER silently dropped when VRAM is near cap!
        const bool is_inplace_edit_remesh =
            !reset_scene && evict.empty() && evict_detailed.empty() && evict_lod.empty() &&
            rebuild_lod.empty() && !use_distant_lod && near_targets.size() <= 128ULL;
        const bool has_pending_evictions = !evict.empty() || !evict_detailed.empty() || !evict_lod.empty();
        // Track pending batch bytes accurately (no double-counting already-uploaded batches!)
        std::size_t accumulated_gpu_bytes = initial_gpu_bytes;
        std::size_t current_batch_gpu_bytes = 0;
        bool sent_first_batch = false;
        bool sent_lod_evicts = false;
        auto exceeds_vram_guard = [&]() noexcept -> bool {
            if (is_inplace_edit_remesh) {
                return false;
            }
            if (reset_scene) {
                return accumulated_gpu_bytes >= max_gpu_bytes;
            }
            const std::size_t live_gpu =
                current_gpu_geometry_bytes.load(std::memory_order_relaxed) +
                in_flight_stream_gpu_bytes.load(std::memory_order_relaxed) +
                current_batch_gpu_bytes;
            if (has_pending_evictions && !sent_first_batch) {
                return current_batch_gpu_bytes >= max_gpu_bytes;
            }
            return live_gpu >= max_gpu_bytes;
        };
        bool stopped_by_cancel = false;
        bool stopped_by_vram_guard = false;
        bool stopped_by_ram_guard = false;
        std::string error_msg;

        std::vector<mmep::render::PackedChunkMesh> batch_chunks;
        batch_chunks.reserve(32);
        std::vector<mmep::world::ChunkPos> batch_detailed_covered;
        batch_detailed_covered.reserve(256);
        std::vector<mmep::render::PackedChunkMesh> batch_lod_chunks;
        batch_lod_chunks.reserve(16);
        std::vector<mmep::world::ChunkPos> batch_lod_covered;
        batch_lod_covered.reserve(256);
        bool batch_has_y = false;
        std::int32_t batch_min_y = std::numeric_limits<std::int32_t>::max();
        std::int32_t batch_max_y = std::numeric_limits<std::int32_t>::min();

        auto flush_batch = [&](bool force_reset_if_first, bool attach_lod_evicts = false) {
            const bool is_reset = force_reset_if_first && !sent_first_batch && reset_scene;
            const bool has_evict = !sent_first_batch && (!evict.empty() || !evict_detailed.empty());
            const bool do_lod_evict = attach_lod_evicts && !sent_lod_evicts &&
                                      (!evict_lod.empty() || !lod_removed.empty());
            if (!is_reset && !has_evict && !do_lod_evict &&
                batch_chunks.empty() && batch_detailed_covered.empty() &&
                batch_lod_chunks.empty() && batch_lod_covered.empty()) {
                return;
            }

            Stream3DBatch sb{};
            sb.reset_scene = is_reset;
            sb.has_y_bounds = batch_has_y;
            sb.batched_4x4 = use_batched_4x4;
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
                sb.evict_detailed_chunks = std::move(evict_detailed);
            }
            if (do_lod_evict) {
                sb.evict_lod_chunks = std::move(evict_lod);
                sb.lod_removed_covered_chunks = std::move(lod_removed);
                sent_lod_evicts = true;
            }
            sb.chunks = std::move(batch_chunks);
            batch_chunks.clear();
            sb.detailed_covered_chunks = std::move(batch_detailed_covered);
            batch_detailed_covered.clear();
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

            const std::size_t batch_push_bytes = current_batch_gpu_bytes;
            current_batch_gpu_bytes = 0;
            {
                std::lock_guard lock(job.mutex);
                in_flight_stream_gpu_bytes.fetch_add(batch_push_bytes, std::memory_order_relaxed);
                job.stream_batches.push_back(std::move(sb));
                job.progress_done = done_chunks;
                job.stage = std::string(use_distant_lod ? "3D+LOD (" : (m_opts.surface_only ? "3D (Поверхность, " : "3D-прогрузка (")) +
                            std::to_string(n_threads) + " пот.): " +
                            std::to_string(done_chunks) + " / " + std::to_string(total_chunk_count) +
                            " ч. (" + std::to_string(accumulated_gpu_bytes / (1024ULL * 1024ULL)) + " МиБ VRAM)";
            }
            wake_ui_loop();
        };

        if (near_targets.empty() && far_targets.empty() &&
            (!evict.empty() || !evict_lod.empty() || !lod_removed.empty())) {
            flush_batch(false, true);
        }

        struct WaveTask {
            mmep::world::ChunkPos cpos{};
            mmep::world::ChunkPos super_key{};
            mmep::world::BlockPos c_lo{};
            mmep::world::BlockPos c_hi{};
            mmep::mesher::MeshResult mesh{};
            std::string err;
            bool ok = false;
        };

        auto run_wave_parallel = [&](std::vector<WaveTask>& wave, const mmep::mesher::ChunkGridSnapshot& snap) {
            const std::size_t active_threads =
                (wave.size() >= 2 && n_threads > 1) ? std::min(n_threads, wave.size()) : 1ULL;
            if (active_threads <= 1) {
                for (auto& task : wave) {
                    if (job.cancel_requested.load(std::memory_order_relaxed)) {
                        break;
                    }
                    try {
                        auto m_res = mmep::mesher::mesh_snapshot_box(
                            snap, *worker_models[0], textures, *worker_biomes[0], task.c_lo, task.c_hi, m_opts);
                        if (m_res) {
                            task.mesh = std::move(m_res.value());
                            task.ok = true;
                        } else {
                            task.err = m_res.error().message;
                        }
                    } catch (const std::exception& ex) {
                        task.err = std::string("Исключение мешинга: ") + ex.what();
                    } catch (...) {
                        task.err = "Неизвестное исключение мешинга";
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
                            try {
                                auto m_res = mmep::mesher::mesh_snapshot_box(
                                    snap, loc_models, textures, loc_biomes, task.c_lo, task.c_hi, m_opts);
                                if (m_res) {
                                    task.mesh = std::move(m_res.value());
                                    task.ok = true;
                                } else {
                                    task.err = m_res.error().message;
                                }
                            } catch (const std::exception& ex) {
                                task.err = std::string("Исключение мешинга: ") + ex.what();
                            } catch (...) {
                                task.err = "Неизвестное исключение мешинга";
                            }
                        }
                    });
                }
                for (auto& th : pool) {
                    th.join();
                }
            }
        };

        if (!use_batched_4x4) {
            std::size_t cursor = 0;
            while (cursor < near_targets.size()) {
                if (job.cancel_requested.load(std::memory_order_relaxed)) {
                    stopped_by_cancel = true;
                    break;
                }
                if (exceeds_vram_guard()) {
                    stopped_by_vram_guard = true;
                    break;
                }
                const std::uint64_t rss_now = get_process_rss_bytes();
                if (rss_now > 0 && rss_now >= soft_rss_budget) {
                    stopped_by_ram_guard = true;
                    break;
                }

                const std::size_t wave_cap = sent_first_batch ? std::max<std::size_t>(12ULL, n_threads * 3ULL) : 4ULL;
                const std::size_t wave_end = std::min(near_targets.size(), cursor + wave_cap);

                std::vector<WaveTask> wave;
                wave.reserve(wave_end - cursor);

                mmep::mesher::ChunkGridSnapshot snap{};
                snap.block_interner = &session_ptr->block_interner();
                snap.biome_interner = &session_ptr->biome_interner();

                for (std::size_t i = cursor; i < wave_end; ++i) {
                    const mmep::world::ChunkPos cpos = near_targets[i];
                    if (mmep::render::PackedChunkMesh cached; ram_cache_try_get(cpos, cached)) {
                        if (cached.has_bounds) {
                            batch_min_y = std::min(batch_min_y, cached.bounds_min.y);
                            batch_max_y = std::max(batch_max_y, cached.bounds_max.y);
                            batch_has_y = true;
                        }
                        agg_stats.total_triangles += cached.total_triangles;
                        const std::size_t cbytes = cached.estimated_gpu_bytes();
                        accumulated_gpu_bytes += cbytes;
                        current_batch_gpu_bytes += cbytes;
                        batch_chunks.push_back(std::move(cached));
                        ++done_chunks;
                        continue;
                    }
                    std::int32_t y_lo = clip_lo.y;
                    std::int32_t y_hi = clip_hi.y;
                    if (!clip_xz_to_box) {
                        std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
                        std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
                        if (!probe_chunk_non_air_y(*session_ptr, cpos, is_nether, c_min_y, c_max_y)) {
                            if (!reset_scene) {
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
                    flush_batch(true);
                    continue;
                }

                run_wave_parallel(wave, snap);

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
                    task.mesh = mmep::mesher::MeshResult{};
                    ram_cache_put(task.cpos, packed_chunk);
                    const std::size_t pbytes = packed_chunk.estimated_gpu_bytes();
                    accumulated_gpu_bytes += pbytes;
                    current_batch_gpu_bytes += pbytes;
                    batch_chunks.push_back(std::move(packed_chunk));
                    ++done_chunks;

                    if (exceeds_vram_guard()) {
                        stopped_by_vram_guard = true;
                        break;
                    }
                }
                if (!error_msg.empty()) {
                    break;
                }
                flush_batch(true);
            }
        } else if (!near_targets.empty()) {
            // 4x4 GPU-батчинг детальных чанков (до 16x меньше Vulkan draw calls на крупных мирах!)
            std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>> det_groups;
            for (const auto& c : near_targets) {
                det_groups[chunk_super_key_4x4(c)].push_back(c);
            }
            std::vector<mmep::world::ChunkPos> det_keys;
            det_keys.reserve(det_groups.size());
            for (const auto& [sk, list] : det_groups) {
                (void)list;
                det_keys.push_back(sk);
            }
            const mmep::world::ChunkPos center_super = chunk_super_key_4x4(effective_lod_center);
            std::sort(det_keys.begin(), det_keys.end(), [&](const auto& a, const auto& b) {
                const std::int64_t da =
                    static_cast<std::int64_t>(a.x - center_super.x) * (a.x - center_super.x) +
                    static_cast<std::int64_t>(a.z - center_super.z) * (a.z - center_super.z);
                const std::int64_t db =
                    static_cast<std::int64_t>(b.x - center_super.x) * (b.x - center_super.x) +
                    static_cast<std::int64_t>(b.z - center_super.z) * (b.z - center_super.z);
                return (da != db) ? (da < db) : (a < b);
            });

            std::size_t dk_cursor = 0;
            while (dk_cursor < det_keys.size()) {
                if (job.cancel_requested.load(std::memory_order_relaxed)) {
                    stopped_by_cancel = true;
                    break;
                }
                if (exceeds_vram_guard()) {
                    stopped_by_vram_guard = true;
                    break;
                }
                const std::uint64_t rss_now = get_process_rss_bytes();
                if (rss_now > 0 && rss_now >= soft_rss_budget) {
                    stopped_by_ram_guard = true;
                    break;
                }

                const std::size_t dk_wave = sent_first_batch ? std::max<std::size_t>(2ULL, n_threads / 2ULL) : 1ULL;
                const std::size_t dk_end = std::min(det_keys.size(), dk_cursor + dk_wave);

                std::vector<WaveTask> wave;
                wave.reserve((dk_end - dk_cursor) * 16ULL);
                std::map<mmep::world::ChunkPos, mmep::render::PackedChunkMesh> merged_det;

                mmep::mesher::ChunkGridSnapshot snap{};
                snap.block_interner = &session_ptr->block_interner();
                snap.biome_interner = &session_ptr->biome_interner();

                for (std::size_t si = dk_cursor; si < dk_end; ++si) {
                    const mmep::world::ChunkPos sk = det_keys[si];
                    if (!reset_scene) {
                        auto& entry = merged_det[sk];
                        entry.chunk_pos = sk;
                        entry.origin = {sk.x * 64, 0, sk.z * 64};
                    }
                    for (const auto& cpos : det_groups[sk]) {
                        if (mmep::render::PackedChunkMesh cached; ram_cache_try_get(cpos, cached)) {
                            if (cached.has_bounds) {
                                batch_min_y = std::min(batch_min_y, cached.bounds_min.y);
                                batch_max_y = std::max(batch_max_y, cached.bounds_max.y);
                                batch_has_y = true;
                            }
                            agg_stats.total_triangles += cached.total_triangles;
                            batch_detailed_covered.push_back(cpos);
                            ++done_chunks;
                            if (!cached.opaque.empty() || !cached.cutout.empty() || !cached.translucent.empty()) {
                                merge_chunk_into_super(merged_det[sk], sk, cached, true);
                            }
                            continue;
                        }
                        std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
                        std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
                        if (!probe_chunk_non_air_y(*session_ptr, cpos, is_nether, c_min_y, c_max_y)) {
                            batch_detailed_covered.push_back(cpos);
                            ++done_chunks;
                            continue;
                        }
                        const std::int32_t y_lo = c_min_y;
                        const std::int32_t y_hi = (m_opts.cull_caves && c_max_y < 319) ? (c_max_y + 1) : c_max_y;
                        batch_min_y = std::min(batch_min_y, c_min_y);
                        batch_max_y = std::max(batch_max_y, c_max_y);
                        batch_has_y = true;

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
                        task.super_key = sk;
                        task.c_lo = mmep::world::BlockPos{cpos.x * 16, y_lo, cpos.z * 16};
                        task.c_hi = mmep::world::BlockPos{cpos.x * 16 + 15, y_hi, cpos.z * 16 + 15};
                        wave.push_back(std::move(task));
                    }
                }
                dk_cursor = dk_end;

                if (!wave.empty()) {
                    run_wave_parallel(wave, snap);

                    // Track any 4x4 super-chunk whose wave was interrupted by cancel_requested so we NEVER
                    // upload half-populated super-chunks (which would punch permanent holes into the scene!).
                    std::set<mmep::world::ChunkPos> incomplete_supers;
                    const bool wave_cancelled = job.cancel_requested.load(std::memory_order_relaxed);
                    for (const auto& task : wave) {
                        if (!task.err.empty()) {
                            error_msg = "Ошибка мешинга: " + task.err;
                            break;
                        }
                        if (!task.ok) {
                            incomplete_supers.insert(task.super_key);
                        }
                    }
                    if (wave_cancelled && !incomplete_supers.empty()) {
                        stopped_by_cancel = true;
                        for (const auto& isk : incomplete_supers) {
                            merged_det.erase(isk);
                        }
                        // Also drop any RAM-cached covered markers belonging to incomplete super-chunks
                        std::erase_if(batch_detailed_covered, [&](const mmep::world::ChunkPos& cp) {
                            return incomplete_supers.contains(chunk_super_key_4x4(cp));
                        });
                    }

                    if (error_msg.empty()) {
                        for (auto& task : wave) {
                            if (!task.ok || incomplete_supers.contains(task.super_key)) {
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

                            auto packed = atlas_ptr->pack_chunk_mesh(task.cpos, task.mesh, textures);
                            task.mesh = mmep::mesher::MeshResult{};
                            ram_cache_put(task.cpos, packed);
                            batch_detailed_covered.push_back(task.cpos);
                            ++done_chunks;

                            if (!packed.opaque.empty() || !packed.cutout.empty() || !packed.translucent.empty()) {
                                merge_chunk_into_super(merged_det[task.super_key], task.super_key, packed, true);
                            }
                        }
                    }
                }
                if (!error_msg.empty()) {
                    break;
                }
                std::set<mmep::world::ChunkPos> emitted_det_supers;
                for (auto& [sk, sm] : merged_det) {
                    const std::size_t sbytes = sm.estimated_gpu_bytes();
                    accumulated_gpu_bytes += sbytes;
                    current_batch_gpu_bytes += sbytes;
                    emitted_det_supers.insert(sk);
                    batch_chunks.push_back(std::move(sm));
                    if (exceeds_vram_guard()) {
                        stopped_by_vram_guard = true;
                        break;
                    }
                }
                if (stopped_by_vram_guard) {
                    std::erase_if(batch_detailed_covered, [&](const mmep::world::ChunkPos& cp) {
                        return !emitted_det_supers.contains(chunk_super_key_4x4(cp));
                    });
                }
                flush_batch(true);
                if (stopped_by_cancel) {
                    break;
                }
            }
        }

        // Выгружаем заменённые LOD супер-чанки ТОЛЬКО если Фаза 1 завершилась полностью (без прерывания по VRAM/RAM/Cancel),
        // иначе в мире останутся пустые дыры на месте недостроенных детальных чанков!
        const bool phase1_completed =
            error_msg.empty() && !stopped_by_cancel && !stopped_by_vram_guard && !stopped_by_ram_guard;
        if (phase1_completed && !sent_lod_evicts && (!evict_lod.empty() || !lod_removed.empty())) {
            flush_batch(true, true);
        }

        // Фаза 2: Дальние LOD супер-чанки (группируем 4x4 чанка в один GPU draw call -> 16x меньше draw calls, 50x меньше VRAM!)
        // Если это волна понижения (evict освобождает детальные чанки в 50x тяжелее LOD), разрешаем пересборку
        // заменяющих LOD-суперчанков даже при высоком VRAM, чтобы понижение никогда не оставляло пустых дыр!
        const bool is_downgrade_lod_rebuild = (!evict.empty() && !rebuild_lod.empty());
        if (!far_targets.empty() && error_msg.empty() &&
            !stopped_by_cancel && !stopped_by_ram_guard &&
            (!stopped_by_vram_guard || is_downgrade_lod_rebuild)) {
            std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>> super_groups;
            for (const auto& c : far_targets) {
                super_groups[chunk_super_key_4x4(c)].push_back(c);
            }

            std::vector<mmep::world::ChunkPos> super_keys;
            super_keys.reserve(super_groups.size());
            for (const auto& [sk, list] : super_groups) {
                (void)list;
                super_keys.push_back(sk);
            }
            const mmep::world::ChunkPos center_super = chunk_super_key_4x4(effective_lod_center);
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
                if (!is_downgrade_lod_rebuild && exceeds_vram_guard()) {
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
                        const std::int64_t dx = static_cast<std::int64_t>(cpos.x) - effective_lod_center.x;
                        const std::int64_t dz = static_cast<std::int64_t>(cpos.z) - effective_lod_center.z;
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

                const std::int32_t lod_min_y = session_ptr->min_valid_y();
                const std::int32_t lod_max_y = session_ptr->max_valid_y();
                const std::size_t active_threads =
                    (lod_wave.size() >= 2 && n_threads > 1) ? std::min(n_threads, lod_wave.size()) : 1ULL;
                if (active_threads <= 1) {
                    for (auto& item : lod_wave) {
                        if (job.cancel_requested.load(std::memory_order_relaxed)) break;
                        auto m_res = mmep::mesher::mesh_snapshot_chunk_lod(
                            snap, *worker_models[0], textures, *worker_biomes[0],
                            item.cpos, item.cell_size, lod_min_y, lod_max_y, m_opts);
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
                                    item.cpos, item.cell_size, lod_min_y, lod_max_y, m_opts);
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

                std::map<mmep::world::ChunkPos, mmep::render::PackedChunkMesh> merged_supers;
                std::set<mmep::world::ChunkPos> incomplete_lod_supers;
                const bool lod_wave_cancelled = job.cancel_requested.load(std::memory_order_relaxed);
                for (const auto& item : lod_wave) {
                    if (!item.ok) {
                        incomplete_lod_supers.insert(item.super_key);
                    }
                }
                if (lod_wave_cancelled && !incomplete_lod_supers.empty()) {
                    stopped_by_cancel = true;
                }
                // Pre-initialize empty super-chunk slots on incremental updates so rebuilding a 4x4 LOD
                // whose remaining chunks happen to have empty opaque meshes ALWAYS replaces & clears the
                // old ghost LOD on GPU (prevents permanent LOD Z-fighting!).
                if (!reset_scene) {
                    for (const auto& item : lod_wave) {
                        if (incomplete_lod_supers.contains(item.super_key)) continue;
                        auto& entry = merged_supers[item.super_key];
                        entry.chunk_pos = item.super_key;
                        entry.origin = {item.super_key.x * 64, 0, item.super_key.z * 64};
                    }
                }
                for (auto& item : lod_wave) {
                    if (!item.ok || incomplete_lod_supers.contains(item.super_key)) continue;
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
                    merge_chunk_into_super(merged_supers[item.super_key], item.super_key, packed, false);
                    if (packed.has_bounds) {
                        batch_min_y = std::min(batch_min_y, packed.bounds_min.y);
                        batch_max_y = std::max(batch_max_y, packed.bounds_max.y);
                        batch_has_y = true;
                    }
                }

                std::set<mmep::world::ChunkPos> emitted_lod_supers;
                for (auto& [sk, sm] : merged_supers) {
                    const std::size_t sbytes = sm.estimated_gpu_bytes();
                    accumulated_gpu_bytes += sbytes;
                    current_batch_gpu_bytes += sbytes;
                    emitted_lod_supers.insert(sk);
                    batch_lod_chunks.push_back(std::move(sm));
                    if (!is_downgrade_lod_rebuild && exceeds_vram_guard()) {
                        stopped_by_vram_guard = true;
                        break;
                    }
                }
                if (stopped_by_vram_guard) {
                    std::erase_if(batch_lod_covered, [&](const mmep::world::ChunkPos& cp) {
                        return !emitted_lod_supers.contains(chunk_super_key_4x4(cp));
                    });
                }
                flush_batch(true);
                if (stopped_by_cancel) {
                    break;
                }
            }
        }

        if (error_msg.empty()) {
            const bool allow_lod_evict = !stopped_by_cancel && !stopped_by_vram_guard && !stopped_by_ram_guard;
            flush_batch(true, allow_lod_evict);
        }

        // Освобождаем рабочие кэши моделей/биомов и возвращаем арены кучи ОС до завершения потока
        worker_models.clear();
        worker_models.shrink_to_fit();
        worker_biomes.clear();
        worker_biomes.shrink_to_fit();
        release_unused_heap_memory();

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
        } catch (const std::exception& ex) {
            spdlog::error("Unhandled exception in 3D streaming worker: {}", ex.what());
            {
                std::lock_guard lock(job.mutex);
                job.running = false;
                job.worker_finished = true;
                job.is_streaming_3d = false;
                job.stage.clear();
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = std::string("Сбой потока 3D-прогрузки: ") + ex.what();
                job.has_completion_notice = true;
            }
            wake_ui_loop();
        } catch (...) {
            spdlog::error("Unknown unhandled exception in 3D streaming worker");
            {
                std::lock_guard lock(job.mutex);
                job.running = false;
                job.worker_finished = true;
                job.is_streaming_3d = false;
                job.stage.clear();
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Неизвестный сбой потока 3D-прогрузки.";
                job.has_completion_notice = true;
            }
            wake_ui_loop();
        }
    });
}

std::optional<Stream3DBatch> AppState::take_next_stream_batch() {
    std::lock_guard lock(job.mutex);
    if (job.stream_batches.empty()) {
        return std::nullopt;
    }
    auto batch = std::move(job.stream_batches.front());
    job.stream_batches.pop_front();
    std::size_t batch_bytes = 0;
    for (const auto& c : batch.chunks) batch_bytes += c.estimated_gpu_bytes();
    for (const auto& l : batch.lod_chunks) batch_bytes += l.estimated_gpu_bytes();
    std::size_t cur = in_flight_stream_gpu_bytes.load(std::memory_order_relaxed);
    in_flight_stream_gpu_bytes.store((cur >= batch_bytes) ? (cur - batch_bytes) : 0ULL, std::memory_order_relaxed);
    return batch;
}

bool AppState::has_pending_stream_batches() const {
    std::lock_guard lock(job.mutex);
    return !job.stream_batches.empty();
}

void AppState::apply_stream_batch_metadata(const Stream3DBatch& batch) {
    if (batch.reset_scene) {
        loaded_3d_chunks.clear();
        loaded_3d_detailed_chunks.clear();
        loaded_3d_lod_chunks.clear();
        detailed_super_members_.clear();
        lod_super_members_.clear();
        has_loaded_3d_bounds = false;
        active_scene_batched_4x4 = batch.batched_4x4;
    }
    if (batch.has_y_bounds) {
        world_bounds_min_y = std::min(world_bounds_min_y, batch.bounds_min.y);
        world_bounds_max_y = std::max(world_bounds_max_y, batch.bounds_max.y);
    }

    auto erase_from_member_vec = [](auto& map, mmep::world::ChunkPos sk, mmep::world::ChunkPos c) {
        if (auto it = map.find(sk); it != map.end()) {
            auto& v = it->second;
            v.erase(std::remove(v.begin(), v.end(), c), v.end());
            if (v.empty()) {
                map.erase(it);
            }
        }
    };
    auto add_to_member_vec = [](auto& map, mmep::world::ChunkPos sk, mmep::world::ChunkPos c) {
        auto& v = map[sk];
        if (std::find(v.begin(), v.end(), c) == v.end()) {
            v.push_back(c);
        }
    };

    const auto& det_evicts = !batch.evict_detailed_chunks.empty()
        ? batch.evict_detailed_chunks
        : batch.evict_chunks;
    for (const auto& ev : det_evicts) {
        loaded_3d_detailed_chunks.erase(ev);
        erase_from_member_vec(detailed_super_members_, chunk_super_key_4x4(ev), ev);
        if (!loaded_3d_lod_chunks.contains(ev)) {
            loaded_3d_chunks.erase(ev);
        }
    }
    if (batch.batched_4x4) {
        for (const auto& sk : batch.evict_chunks) {
            detailed_super_members_.erase(sk);
        }
    }

    for (const auto& sk : batch.evict_lod_chunks) {
        if (auto it = lod_super_members_.find(sk); it != lod_super_members_.end()) {
            for (const auto& m : it->second) {
                loaded_3d_lod_chunks.erase(m);
                if (!loaded_3d_detailed_chunks.contains(m)) {
                    loaded_3d_chunks.erase(m);
                }
            }
            lod_super_members_.erase(it);
        }
    }
    for (const auto& lr : batch.lod_removed_covered_chunks) {
        loaded_3d_lod_chunks.erase(lr);
        erase_from_member_vec(lod_super_members_, chunk_super_key_4x4(lr), lr);
        if (!loaded_3d_detailed_chunks.contains(lr)) {
            loaded_3d_chunks.erase(lr);
        }
    }

    auto accumulate_bounds = [&](const mmep::render::PackedChunkMesh& m) {
        if (!m.has_bounds) {
            return;
        }
        if (!has_loaded_3d_bounds) {
            has_loaded_3d_bounds = true;
            loaded_3d_min = m.bounds_min;
            loaded_3d_max = m.bounds_max;
        } else {
            loaded_3d_min.x = std::min(loaded_3d_min.x, m.bounds_min.x);
            loaded_3d_min.y = std::min(loaded_3d_min.y, m.bounds_min.y);
            loaded_3d_min.z = std::min(loaded_3d_min.z, m.bounds_min.z);
            loaded_3d_max.x = std::max(loaded_3d_max.x, m.bounds_max.x);
            loaded_3d_max.y = std::max(loaded_3d_max.y, m.bounds_max.y);
            loaded_3d_max.z = std::max(loaded_3d_max.z, m.bounds_max.z);
        }
    };

    // Do NOT erase lod_super_members_ here when detailed chunks arrive: the old LOD super-chunk
    // stays resident on GPU until evict_lod_chunks or a rebuilt lod_chunk actually arrives!
    // Prematurely dropping lod_super_members_ orphans the GPU LOD mesh (causing permanent Z-fighting).
    if (batch.batched_4x4) {
        for (const auto& c : batch.detailed_covered_chunks) {
            loaded_3d_detailed_chunks.insert(c);
            loaded_3d_chunks.insert(c);
            add_to_member_vec(detailed_super_members_, chunk_super_key_4x4(c), c);
        }
        for (const auto& cm : batch.chunks) {
            accumulate_bounds(cm);
        }
    } else {
        for (const auto& c : batch.chunks) {
            loaded_3d_detailed_chunks.insert(c.chunk_pos);
            loaded_3d_chunks.insert(c.chunk_pos);
            accumulate_bounds(c);
        }
    }

    // Если пришли обновлённые LOD супер-чанки — сбрасываем прежний список их участников перед записью нового
    for (const auto& lm : batch.lod_chunks) {
        if (auto it = lod_super_members_.find(lm.chunk_pos); it != lod_super_members_.end()) {
            for (const auto& old_m : it->second) {
                loaded_3d_lod_chunks.erase(old_m);
                if (!loaded_3d_detailed_chunks.contains(old_m)) {
                    loaded_3d_chunks.erase(old_m);
                }
            }
            lod_super_members_.erase(it);
        }
        accumulate_bounds(lm);
    }
    for (const auto& lc : batch.lod_covered_chunks) {
        if (!loaded_3d_detailed_chunks.contains(lc)) {
            loaded_3d_lod_chunks.insert(lc);
            add_to_member_vec(lod_super_members_, chunk_super_key_4x4(lc), lc);
        }
        loaded_3d_chunks.insert(lc);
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
    if (map_2d_radius_mode) {
        const int region_r = std::max(2, (std::clamp(map_2d_radius_chunks, 4, 128) + 31) / 32 + 1);
        ensure_regions_indexed_around(map_focus_chunk, region_r);
    } else {
        index_all_regions_up_to(16384);
        if (world_existing_chunks.empty() && !world_region_files.empty()) {
            world_is_partial_region_index = true;
            ensure_regions_indexed_around(map_focus_chunk, 12);
        }
    }
    if (world_existing_chunks.empty()) {
        return;
    }

    cancel_and_join_map_worker();

    mmep::render::Map2DBuildOptions opts{};
    opts.max_chunks_per_axis = 256;
    opts.max_texture_dim = 4096;
    opts.fit_all_chunks_adaptive = !map_2d_radius_mode;
    opts.nether_mode = (session->dimension().id == "minecraft:the_nether");
    opts.focus_chunk = map_focus_chunk;
    if (map_2d_radius_mode) {
        opts.max_radius_chunks = std::clamp(map_2d_radius_chunks, 4, 128);
    }
    if (!session->legacy_fml_block_ids().empty()) {
        opts.legacy_fml_block_ids =
            std::make_shared<std::unordered_map<std::uint16_t, std::string>>(session->legacy_fml_block_ids());
    }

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
            job.is_streaming_3d = false;
            job.is_bulk_edit = false;
            job.is_map_2d_on_worker = true;
            job.cancel_requested.store(false, std::memory_order_relaxed);
            job.stage = "Обновление 2D-карты (с учетом несохраненных правок)...";
        }

        if (worker_thread_.joinable()) {
            worker_thread_.join();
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
                &job.cancel_requested,
                [this](std::size_t done, std::size_t total) {
                    std::lock_guard lock(job.mutex);
                    job.stage = "Построение 2D-карты: " + std::to_string(done) + " / " + std::to_string(total) + " чанков...";
                });

            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();

            const bool cancelled = job.cancel_requested.load(std::memory_order_relaxed);
            if (!cancelled && res) {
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
                job.is_map_2d_on_worker = false;
                job.stage.clear();
                job.has_completion_notice = true;
            } else {
                std::lock_guard lock(job.mutex);
                if (!cancelled && !res) {
                    job.completion_severity = StatusSeverity::Error;
                    job.completion_message = "Ошибка построения 2D-карты: " + res.error().message;
                    job.has_completion_notice = true;
                }
                job.running = false;
                job.worker_finished = true;
                job.is_map_2d_on_worker = false;
                job.stage.clear();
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
    map_2d_meta.blocks_per_pixel = std::max(1, img.blocks_per_pixel);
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
