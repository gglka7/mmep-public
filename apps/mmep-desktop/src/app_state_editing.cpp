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

std::pair<mmep::world::BlockPos, mmep::world::BlockPos> AppState::normalized_selection() const noexcept {
    mmep::world::BlockPos lo{
        std::min(selection_min.x, selection_max.x),
        std::min(selection_min.y, selection_max.y),
        std::min(selection_min.z, selection_max.z),
    };
    mmep::world::BlockPos hi{
        std::max(selection_min.x, selection_max.x),
        std::max(selection_min.y, selection_max.y),
        std::max(selection_min.z, selection_max.z),
    };
    return {lo, hi};
}

mmep::world::BlockState AppState::build_active_block_state() const {
    mmep::world::BlockState state{};
    if (active_block_id.find('[') != std::string::npos) {
        if (auto parsed = mmep::world::parse_blockstate_string(active_block_id); parsed.ok()) {
            state = std::move(parsed.value());
            state.id = normalize_block_id(state.id);
        } else {
            state.id = normalize_block_id(active_block_id);
        }
    } else {
        state.id = normalize_block_id(active_block_id);
    }
    for (const auto& prop : active_block_props) {
        if (!prop.key.empty() && !prop.value.empty()) {
            state.properties[prop.key] = prop.value;
        }
    }
    return state;
}

mmep::world::BrushMask AppState::build_active_brush_mask() const {
    mmep::world::BrushMask mask{};
    mask.only_air = mask_only_air;
    mask.only_non_air = mask_only_non_air;
    mask.clip_to_box = mask_clip_to_selection;
    if (mask_clip_to_selection) {
        const auto [lo, hi] = normalized_selection();
        mask.clip_min = lo;
        mask.clip_max = hi;
    }
    if (mask_use_target_block && !replace_target_block_id.empty()) {
        mask.target_block_id = normalize_block_id(replace_target_block_id);
    }
    return mask;
}

void AppState::pick_eyedropper_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    auto blk_res = session->get_block(pos);
    if (!blk_res) {
        return;
    }
    const mmep::world::BlockState& st = session->block_interner().get(blk_res.value());
    active_block_id = st.id;
    active_block_props.clear();
    for (const auto& [k, v] : st.properties) {
        active_block_props.push_back(BlockPropertyDraft{k, v});
    }

    std::string picked_biome;
    if (auto bio_res = session->get_biome(pos)) {
        active_biome_id = session->biome_interner().get(bio_res.value());
        picked_biome = active_biome_id;
    }

    cursor_block = pos;
    log_status(
        StatusSeverity::Info,
        "Пипетка: " + st.display_key() +
            (picked_biome.empty() ? "" : (" | Биом: " + picked_biome)));
}

void AppState::place_single_block_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    std::string layer_reason;
    if (!edit_layers.can_edit_pos(pos, &layer_reason)) {
        log_status(StatusSeverity::Warning, "Слой правок: " + layer_reason);
        return;
    }
    const mmep::world::BlockState st = build_active_block_state();
    if (auto v = mmep::world::normalize_and_validate_resource_id(st.id); !v) {
        log_status(StatusSeverity::Error, "Некорректный ID блока «" + active_block_id + "»: " + v.error().message);
        return;
    }
    if (pos.y < session->min_valid_y() || pos.y > session->max_valid_y()) {
        log_status(
            StatusSeverity::Warning,
            "Координата Y=" + std::to_string(pos.y) + " вне диапазона измерения (" +
                std::to_string(session->min_valid_y()) + ".." + std::to_string(session->max_valid_y()) + ").");
        return;
    }
    mmep::world::RuntimeStateId prev_sid = mmep::world::kAirStateId;
    if (edit_layers.active_layer() != nullptr) {
        if (auto prev_res = session->get_block(pos)) {
            prev_sid = prev_res.value();
        }
    }
    const mmep::world::RuntimeStateId sid = session->block_interner().intern(st);
    auto res = session->set_block(pos, sid);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка установки блока: " + res.error().message);
        return;
    }
    if (res.value()) {
        edit_layers.record_active_edit(pos, prev_sid, sid);
        cursor_block = pos;
        map_2d_dirty_needs_refresh = true;
        remesh_dirty_bounds(pos, pos, true);
    }
}

void AppState::break_single_block_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    std::string layer_reason;
    if (!edit_layers.can_edit_pos(pos, &layer_reason)) {
        log_status(StatusSeverity::Warning, "Слой правок: " + layer_reason);
        return;
    }
    mmep::world::RuntimeStateId prev_sid = mmep::world::kAirStateId;
    if (edit_layers.active_layer() != nullptr) {
        if (auto prev_res = session->get_block(pos)) {
            prev_sid = prev_res.value();
        }
    }
    auto res = session->set_block(pos, mmep::world::kAirStateId);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка удаления блока: " + res.error().message);
        return;
    }
    if (res.value()) {
        edit_layers.record_active_edit(pos, prev_sid, mmep::world::kAirStateId);
        cursor_block = pos;
        map_2d_dirty_needs_refresh = true;
        remesh_dirty_bounds(pos, pos, true);
    }
}

void AppState::begin_brush_stroke() {
    if (session == nullptr || session->is_read_only() || is_job_running()) {
        return;
    }
    if (!session->has_active_transaction()) {
        session->begin_transaction(std::string(editor_tool_label(editor_tool)));
    }
}

void AppState::apply_active_brush_at(mmep::world::BlockPos center, bool erase_mode) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }

    const mmep::world::EditLayer* active_layer = edit_layers.active_layer();
    if (active_layer != nullptr) {
        if (active_layer->locked) {
            log_status(StatusSeverity::Warning, "Активный слой «" + active_layer->name + "» заблокирован.");
            return;
        }
        if (!active_layer->visible) {
            log_status(StatusSeverity::Warning, "Активный слой «" + active_layer->name + "» скрыт.");
            return;
        }
    }

    mmep::world::BrushMask mask = build_active_brush_mask();
    if (active_layer != nullptr && active_layer->has_clip_box) {
        const mmep::world::BlockPos l_lo{
            std::min(active_layer->clip_min.x, active_layer->clip_max.x),
            std::min(active_layer->clip_min.y, active_layer->clip_max.y),
            std::min(active_layer->clip_min.z, active_layer->clip_max.z),
        };
        const mmep::world::BlockPos l_hi{
            std::max(active_layer->clip_min.x, active_layer->clip_max.x),
            std::max(active_layer->clip_min.y, active_layer->clip_max.y),
            std::max(active_layer->clip_min.z, active_layer->clip_max.z),
        };
        if (mask.clip_to_box) {
            mask.clip_min = mmep::world::BlockPos{
                std::max(mask.clip_min.x, l_lo.x),
                std::max(mask.clip_min.y, l_lo.y),
                std::max(mask.clip_min.z, l_lo.z),
            };
            mask.clip_max = mmep::world::BlockPos{
                std::min(mask.clip_max.x, l_hi.x),
                std::min(mask.clip_max.y, l_hi.y),
                std::min(mask.clip_max.z, l_hi.z),
            };
        } else {
            mask.clip_to_box = true;
            mask.clip_min = l_lo;
            mask.clip_max = l_hi;
        }
    }
    mmep::io::Result<mmep::world::BrushResult> res = mmep::world::BrushResult{};

    if (editor_tool == EditorTool::BrushCube || editor_tool == EditorTool::BrushSphere) {
        const auto shape = (editor_tool == EditorTool::BrushSphere)
            ? mmep::world::BrushShape::Sphere
            : mmep::world::BrushShape::Cube;
        mmep::world::RuntimeStateId fill_id = mmep::world::kAirStateId;
        mmep::world::BrushMask effective_mask = mask;
        if (erase_mode) {
            fill_id = mmep::world::kAirStateId;
            effective_mask.only_air = false; // Стирание работает по невоздушным блокам
        } else {
            const mmep::world::BlockState st = build_active_block_state();
            if (auto v = mmep::world::normalize_and_validate_resource_id(st.id); !v) {
                log_status(StatusSeverity::Error, "Некорректный ID блока для кисти: " + v.error().message);
                return;
            }
            fill_id = session->block_interner().intern(st);
        }
        res = mmep::world::apply_shape_brush(*session, center, shape, brush_radius, fill_id, effective_mask);
    } else if (editor_tool == EditorTool::BrushSmooth) {
        res = mmep::world::apply_smooth_brush(*session, center, brush_radius, smooth_iterations, mask);
    } else if (editor_tool == EditorTool::BrushBiome) {
        const std::string biome_str = normalize_block_id(active_biome_id);
        if (auto vb = mmep::world::normalize_and_validate_resource_id(biome_str); !vb) {
            log_status(StatusSeverity::Error, "Некорректный ID биома: " + vb.error().message);
            return;
        }
        const mmep::world::BiomeId bid = session->biome_interner().intern(biome_str);
        const std::int32_t y_lo = has_loaded_3d_scene ? loaded_3d_min.y : normalized_selection().first.y;
        const std::int32_t y_hi = has_loaded_3d_scene ? loaded_3d_max.y : normalized_selection().second.y;
        res = mmep::world::apply_biome_brush(
            *session, center, brush_radius, bid, biome_full_column, y_lo, y_hi, mask);
    } else {
        return;
    }

    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка кисти: " + res.error().message);
        return;
    }
    if (res.value().has_dirty_bounds && res.value().stats.blocks_changed > 0) {
        cursor_block = center;
        map_2d_dirty_needs_refresh = true;
        remesh_dirty_bounds(res.value().dirty_min, res.value().dirty_max, true);
    }
}

void AppState::end_brush_stroke() {
    if (session != nullptr && session->has_active_transaction()) {
        session->commit_transaction();
    }
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    if (!queued_incremental_remesh_.empty() && !is_job_running()) {
        std::vector<mmep::world::ChunkPos> pending(
            queued_incremental_remesh_.begin(), queued_incremental_remesh_.end());
        queued_incremental_remesh_.clear();
        remesh_chunks_incremental(pending, true);
    }
}

void AppState::execute_fill_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }

    const mmep::world::BlockState state = build_active_block_state();
    if (auto v = mmep::world::normalize_and_validate_resource_id(state.id); !v) {
        log_status(StatusSeverity::Error, "Некорректный ID блока «" + active_block_id + "»: " + v.error().message);
        return;
    }
    const std::string display_key = state.display_key();
    const mmep::world::RuntimeStateId state_id = session->block_interner().intern(state);

    // Перед крупной операцией (> 128 чанков) создаём страховочный авто-снимок, если есть правки
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }

    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Заполнение (" + display_key + ") в " + std::to_string(threads) + " потоков...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this, session_ptr, lo, hi, state_id, display_key, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &display_key](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Заполнение (" + display_key + "): " +
                        std::to_string(done) + " / " + std::to_string(total) +
                        " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        auto res = session_ptr->fill_box_parallel(lo, hi, state_id, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка заполнения: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Заполнение отменено пользователем (изменения откачены).";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Заполнение (" + display_key + ") за " + std::to_string(ms) + " мс (" +
                std::to_string(threads) + " пот.): изменено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_clear_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Очистка области (Воздух) в " + std::to_string(threads) + " потоков...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this, session_ptr, lo, hi, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Очистка (Воздух): " + std::to_string(done) + " / " +
                        std::to_string(total) + " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        auto res = session_ptr->fill_box_parallel(lo, hi, mmep::world::kAirStateId, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка очистки: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Очистка отменена пользователем (изменения откачены).";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Очистка области за " + std::to_string(ms) + " мс (" +
                std::to_string(threads) + " пот.): удалено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_replace_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi);
    const std::string from_id_str = normalize_block_id(replace_target_block_id);
    if (auto vf = mmep::world::normalize_and_validate_resource_id(from_id_str); !vf) {
        log_status(StatusSeverity::Error, "Некорректный ID исходного блока: " + vf.error().message);
        return;
    }
    const mmep::world::RuntimeStateId exact_from_id = session->block_interner().intern_simple(from_id_str);
    const mmep::world::BlockState to_state = build_active_block_state();
    if (auto vt = mmep::world::normalize_and_validate_resource_id(to_state.id); !vt) {
        log_status(StatusSeverity::Error, "Некорректный ID целевого блока: " + vt.error().message);
        return;
    }
    const std::string to_key = to_state.display_key();
    const mmep::world::RuntimeStateId to_id = session->block_interner().intern(to_state);
    const bool match_any_props = replace_match_any_state;

    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Замена " + from_id_str + " -> " + to_key + " (" + std::to_string(threads) + " пот.)...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread(
        [this, session_ptr, lo, hi, from_id_str, exact_from_id, to_key, to_id, match_any_props, threads, existing_copy]() {
            const auto t0 = std::chrono::steady_clock::now();
            mmep::world::BulkEditOptions b_opts{};
            b_opts.thread_count = threads;
            b_opts.record_undo = true;
            b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
            b_opts.cancel_flag = &job.cancel_requested;
            b_opts.on_progress = [this, &from_id_str, &to_key](std::size_t done, std::size_t total, std::size_t changed) {
                std::lock_guard lock(job.mutex);
                job.progress_done = done;
                job.progress_total = total;
                job.stage = "Замена " + from_id_str + " -> " + to_key + ": " +
                            std::to_string(done) + " / " + std::to_string(total) +
                            " ч. (" + std::to_string(changed) + " бл.)";
                wake_ui_loop();
            };

            const auto& interner = session_ptr->block_interner();
            auto pred = [&, exact_from_id, match_any_props](mmep::world::RuntimeStateId sid) -> bool {
                if (!match_any_props) {
                    return sid == exact_from_id;
                }
                return interner.get(sid).id == from_id_str;
            };

            auto res = session_ptr->replace_matching_box_parallel(lo, hi, pred, to_id, b_opts);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();

            std::lock_guard lock(job.mutex);
            if (!res) {
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Ошибка замены: " + res.error().message;
            } else if (res.value().cancelled) {
                job.completion_severity = StatusSeverity::Info;
                job.completion_message = "Замена отменена пользователем (изменения откачены).";
            } else {
                const auto& st = res.value();
                job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                    ? StatusSeverity::Warning
                    : StatusSeverity::Success;
                job.completion_message =
                    "Замена (" + from_id_str + " -> " + to_key + ") за " + std::to_string(ms) +
                    " мс (" + std::to_string(threads) + " пот.): изменено " +
                    std::to_string(st.blocks_changed) + " бл. в " +
                    std::to_string(st.chunks_touched) + " ч." +
                    (st.chunks_skipped_errors > 0
                         ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                         : "");
                if (st.blocks_changed > 0) {
                    job.post_edit_remesh_needed = true;
                    job.post_edit_refresh_map = true;
                    job.post_edit_lo = lo;
                    job.post_edit_hi = hi;
                }
            }
            job.running = false;
            job.worker_finished = true;
            job.is_bulk_edit = false;
            job.stage.clear();
            job.has_completion_notice = true;
            wake_ui_loop();
        });
}

void AppState::execute_set_biome_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [lo, hi] = normalized_selection();
    const std::string biome_str = normalize_block_id(active_biome_id);
    if (auto vb = mmep::world::normalize_and_validate_resource_id(biome_str); !vb) {
        log_status(StatusSeverity::Error, "Некорректный ID биома: " + vb.error().message);
        return;
    }
    const mmep::world::BiomeId biome_id = session->biome_interner().intern(biome_str);
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Назначение биома " + biome_str + " (" + std::to_string(threads) + " пот.)...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this, session_ptr, lo, hi, biome_id, biome_str, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &biome_str](std::size_t done, std::size_t total, std::size_t) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Биом " + biome_str + ": " + std::to_string(done) + " / " + std::to_string(total) + " ч.";
            wake_ui_loop();
        };

        auto res = session_ptr->set_biome_box_parallel(lo, hi, biome_id, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка назначения биома: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Назначение биома отменено пользователем.";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Биом (" + biome_str + ") задан за " + std::to_string(ms) + " мс: чанков " +
                std::to_string(st.chunks_touched) +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_quick_clean_selection(int preset) {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;
    const std::string label =
        (preset == 0) ? "Осушение (вода и лава)"
                      : ((preset == 1) ? "Очистка растительности" : "Очистка снега");

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = label + " в " + std::to_string(threads) + " потоков...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this, session_ptr, lo, hi, preset, label, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &label](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = label + ": " + std::to_string(done) + " / " + std::to_string(total) +
                        " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        const auto& interner = session_ptr->block_interner();
        auto pred = [&, preset](mmep::world::RuntimeStateId sid) -> bool {
            if (sid == mmep::world::kAirStateId) {
                return false;
            }
            const std::string_view id = interner.get(sid).id;
            if (preset == 0) {
                return id == "minecraft:water" || id == "minecraft:lava" ||
                       id == "minecraft:bubble_column" || id == "minecraft:seagrass" ||
                       id == "minecraft:tall_seagrass" || id == "minecraft:kelp" ||
                       id == "minecraft:kelp_plant";
            }
            if (preset == 1) {
                return classify_block_category(id) == BlockCategory::Plants;
            }
            return id == "minecraft:snow" || id == "minecraft:snow_block" || id == "minecraft:powder_snow";
        };

        auto res = session_ptr->replace_matching_box_parallel(lo, hi, pred, mmep::world::kAirStateId, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка операции \"" + label + "\": " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = label + " отменено пользователем.";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                label + " за " + std::to_string(ms) + " мс: удалено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::perform_undo() {
    if (session == nullptr || is_job_running() || !session->can_undo()) {
        return;
    }
    auto res = session->undo();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка Undo: " + res.error().message);
        return;
    }
    map_2d_dirty_needs_refresh = true;
    log_status(StatusSeverity::Info, "Отмена (Undo) выполнена.");
    const auto& touched = session->last_undo_redo_chunks();
    if (!touched.empty()) {
        invalidate_ram_mesh_cache_chunks(touched);
        if (has_loaded_3d_scene) {
            remesh_chunks_incremental(touched);
        }
    } else {
        clear_ram_mesh_cache();
        if (has_loaded_3d_scene && has_loaded_3d_bounds) {
            remesh_dirty_bounds(loaded_3d_min, loaded_3d_max);
        }
    }
}

void AppState::perform_redo() {
    if (session == nullptr || is_job_running() || !session->can_redo()) {
        return;
    }
    auto res = session->redo();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка Redo: " + res.error().message);
        return;
    }
    map_2d_dirty_needs_refresh = true;
    log_status(StatusSeverity::Info, "Повтор (Redo) выполнен.");
    const auto& touched = session->last_undo_redo_chunks();
    if (!touched.empty()) {
        invalidate_ram_mesh_cache_chunks(touched);
        if (has_loaded_3d_scene) {
            remesh_chunks_incremental(touched);
        }
    } else {
        clear_ram_mesh_cache();
        if (has_loaded_3d_scene && has_loaded_3d_bounds) {
            remesh_dirty_bounds(loaded_3d_min, loaded_3d_max);
        }
    }
}

void AppState::autofit_selection_y_to_blocks() {
    if (session == nullptr) {
        return;
    }
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для расчёта высоты Y.");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");

    std::int32_t found_min_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t found_max_y = std::numeric_limits<std::int32_t>::min();
    if (probe_box_non_air_y(*session, lo.x, hi.x, lo.z, hi.z, is_nether, found_min_y, found_max_y, 256)) {
        selection_min.y = found_min_y;
        selection_max.y = std::max(found_max_y, found_min_y);
        world_bounds_min_y = std::min(world_bounds_min_y, found_min_y);
        world_bounds_max_y = std::max(world_bounds_max_y, found_max_y);
        log_status(
            StatusSeverity::Success,
            "Высота выделения пересчитана по блокам (минуя воздух): Y:[" +
                std::to_string(selection_min.y) + ".." + std::to_string(selection_max.y) + "]");
        return;
    }

    // Для гигантских областей (>256 чанков) используем карту высот 2D-карты
    if (auto surf_range = map_2d_meta.surface_y_range_in_box(lo.x, lo.z, hi.x, hi.z)) {
        selection_min.y = std::min(world_bounds_min_y, surf_range->first);
        selection_max.y = surf_range->second;
        world_bounds_max_y = std::max(world_bounds_max_y, surf_range->second);
        log_status(
            StatusSeverity::Info,
            "Высота крупной области обновлена по карте высот (минуя воздух): Y:[" +
                std::to_string(selection_min.y) + ".." + std::to_string(selection_max.y) + "]");
        return;
    }

    log_status(StatusSeverity::Warning, "В выделенной области не найдено невоздушных блоков.");
}

// ============================================================================
// Слои правок пользователя (как в Photoshop)
// ============================================================================

void AppState::create_edit_layer(std::string name) {
    if (session == nullptr) {
        return;
    }
    const std::uint64_t id = edit_layers.create_layer(std::move(name));
    if (const auto* layer = edit_layers.find_layer(id)) {
        record_world_history("Новый слой правок", layer->name);
        log_status(StatusSeverity::Info, "Создан слой правок: " + layer->name);
    }
}

void AppState::toggle_edit_layer_visible(std::uint64_t layer_id) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    if (layer == nullptr) {
        return;
    }
    const bool next_vis = !layer->visible;
    auto res = edit_layers.set_layer_visible(*session, layer_id, next_vis);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка переключения слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
}

void AppState::move_edit_layer(std::uint64_t layer_id, int delta) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    auto res = edit_layers.move_layer(*session, layer_id, delta);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка перемещения слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
}

void AppState::rename_edit_layer(std::uint64_t layer_id, std::string new_name) {
    while (!new_name.empty() && (new_name.front() == ' ' || new_name.front() == '\t')) {
        new_name.erase(new_name.begin());
    }
    while (!new_name.empty() && (new_name.back() == ' ' || new_name.back() == '\t')) {
        new_name.pop_back();
    }
    if (new_name.empty()) {
        return;
    }
    if (edit_layers.rename_layer(layer_id, new_name)) {
        record_world_history("Переименование слоя", new_name);
    }
}

void AppState::clear_edit_layer(std::uint64_t layer_id) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    auto res = edit_layers.clear_layer(*session, layer_id);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка очистки слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
    record_world_history("Очистка слоя правок", lname);
    log_status(StatusSeverity::Info, "Слой «" + lname + "» очищен.");
}

void AppState::merge_down_edit_layer(std::uint64_t layer_id) {
    if (session != nullptr) {
        if (is_streaming_3d_running()) {
            cancel_and_join_worker();
        } else if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед объединением слоя.");
            return;
        }
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    if (session != nullptr) {
        auto res = edit_layers.merge_down(*session, layer_id);
        if (!res) {
            log_status(StatusSeverity::Error, "Ошибка объединения слоя: " + res.error().message);
            return;
        }
        if (!res.value().empty()) {
            remesh_chunks_incremental(res.value(), true);
            map_2d_dirty_needs_refresh = true;
        }
        record_world_history("Объединение слоя вниз", lname);
        log_status(StatusSeverity::Success, "Слой «" + lname + "» объединён с нижним слоем.");
    } else if (edit_layers.merge_down(layer_id)) {
        record_world_history("Объединение слоя вниз", lname);
        log_status(StatusSeverity::Success, "Слой «" + lname + "» объединён с нижним слоем.");
    }
}

void AppState::focus_edit_layer(std::uint64_t layer_id) {
    auto b = edit_layers.layer_bounds(layer_id);
    if (!b.has_value()) {
        const auto* layer = edit_layers.find_layer(layer_id);
        if (layer != nullptr && layer->has_clip_box) {
            b = std::make_pair(layer->clip_min, layer->clip_max);
        } else {
            log_status(StatusSeverity::Info, "Слой пока пуст (нет изменённых блоков).");
            return;
        }
    }
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera.focus_box(b->first, b->second);
    map_2d_view.center_x = (static_cast<double>(b->first.x) + static_cast<double>(b->second.x + 1)) * 0.5;
    map_2d_view.center_z = (static_cast<double>(b->first.z) + static_cast<double>(b->second.z + 1)) * 0.5;
}

void AppState::select_edit_layer_bounds(std::uint64_t layer_id) {
    auto b = edit_layers.layer_bounds(layer_id);
    if (!b.has_value()) {
        log_status(StatusSeverity::Info, "Слой пока пуст (нет изменённых блоков).");
        return;
    }
    selection_min = b->first;
    selection_max = b->second;
    log_status(StatusSeverity::Info, "Область выделения установлена по границам слоя.");
}

void AppState::flatten_edit_layer(std::uint64_t layer_id) {
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    if (edit_layers.flatten_layer(layer_id)) {
        record_world_history("Сведение слоя в мир", lname);
        log_status(StatusSeverity::Success, "Слой «" + lname + "» сведён в базовый мир.");
    }
}

void AppState::delete_edit_layer(std::uint64_t layer_id) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    auto res = edit_layers.delete_layer(*session, layer_id);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка удаления слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
    record_world_history("Удаление слоя правок", lname);
    log_status(StatusSeverity::Info, "Слой «" + lname + "» удалён (его правки отменены).");
}


} // namespace mmep::desktop
