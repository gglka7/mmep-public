// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"
#include "app_state_internal.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/structure_importer.hpp"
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

std::pair<mmep::world::BlockPos, mmep::world::BlockPos> AppState::resolve_hd_screenshot_bounds(
    const mmep::render::VoxelRenderer& renderer) const noexcept {
    if (hd_screenshot.target_bounds == HdScreenshotTargetBounds::SelectionBox) {
        return normalized_selection();
    }
    const auto stats = renderer.scene_stats();
    if (stats.has_geometry_bounds) {
        return {stats.geometry_min, stats.geometry_max};
    }
    if (has_loaded_3d_bounds) {
        return {loaded_3d_min, loaded_3d_max};
    }
    return normalized_selection();
}

void AppState::preview_hd_screenshot_camera(const mmep::render::VoxelRenderer& renderer) {
    hd_screenshot.show_frame_overlay = true;
    if (hd_screenshot.camera_mode == HdScreenshotCameraMode::CurrentView) {
        if (viewport_mode == ViewportMode::Map2D) {
            set_viewport_mode(ViewportMode::Perspective3D);
        }
        return;
    }
    const auto [lo, hi] = resolve_hd_screenshot_bounds(renderer);
    const std::uint32_t w = std::clamp<std::uint32_t>(hd_screenshot.width, 64U, 8192U);
    const std::uint32_t h = std::clamp<std::uint32_t>(hd_screenshot.height, 64U, 8192U);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);

    if (hd_screenshot.camera_mode == HdScreenshotCameraMode::IndevAutoFit) {
        set_viewport_mode(ViewportMode::IsometricIndev);
        camera.snap_to_indev_isometric();
        if (hd_screenshot.ind_quarter_turn != 0) {
            camera.rotate_iso_90(hd_screenshot.ind_quarter_turn);
        }
        camera.fit_box_ortho(lo, hi, aspect, 1.04);
    } else if (hd_screenshot.camera_mode == HdScreenshotCameraMode::TopDownOrtho) {
        set_viewport_mode(ViewportMode::TopDownOrtho3D);
        camera.set_top_down_yaw_deg(static_cast<double>(hd_screenshot.ind_quarter_turn) * 90.0);
        camera.fit_box_ortho(lo, hi, aspect, 1.03);
    }
}

void AppState::apply_export_preset(ExportPreset preset) {
    export_preset = preset;
    switch (preset) {
        case ExportPreset::BlenderGlb:
            export_format = ExportFormat::Glb;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 4;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            break;

        case ExportPreset::BlenderObj:
            export_format = ExportFormat::Obj;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            obj_options.scale = 1.0f;
            obj_options.export_textures = true;
            obj_options.flip_v = true;
            obj_options.split_groups_by_material = true;
            break;

        case ExportPreset::MineImatorSchem:
            export_format = ExportFormat::SchemV2;
            schem_options.vanilla_only = true;
            schem_options.include_block_entities = true;
            schem_options.schematic_name = "MMEP Export";
            break;

        case ExportPreset::ModpackFullGlb:
            export_format = ExportFormat::Glb;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = false;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 4;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            break;
    }
}

void AppState::start_export_job(const std::filesystem::path& output_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            return;
        }
    }
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед экспортом.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const ExportFormat fmt = export_format;
    mmep::mesher::MeshOptions m_opts = mesh_options;
    // Для Blender / Cycles (OBJ и GLB) убираем дублирующиеся копланарные грани крестов (сталактиты/цветы)
    // и общих граней листвы, чтобы полностью исключить рябь (Z-fighting) и чёрные пиксели теней!
    m_opts.deduplicate_double_sided_faces = (fmt == ExportFormat::Obj || fmt == ExportFormat::Glb);
    const mmep::exporter::GlbExportOptions g_opts = glb_options;
    const mmep::exporter::ObjExportOptions o_opts = obj_options;
    const mmep::exporter::SchemExportOptions s_opts = schem_options;
    mmep::world::WorldSession* session_ptr = session.get();
    const mmep::assets::AssetVfs* vfs_ptr = vfs.get();
    last_export_path = output_path;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.stage = "Экспорт области...";
    }

    worker_thread_ = std::thread(
        [this, session_ptr, vfs_ptr, lo, hi, fmt, m_opts, g_opts, o_opts, s_opts, output_path]() {
            const auto t0 = std::chrono::steady_clock::now();

            StatusSeverity sev = StatusSeverity::Success;
            std::string summary;
            std::string notice;

            if (fmt == ExportFormat::SchemV2) {
                auto res = mmep::exporter::export_world_box_to_schem_v2(
                    *session_ptr, lo, hi, output_path, s_opts);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
                if (!res) {
                    sev = StatusSeverity::Error;
                    notice = "Ошибка экспорта .schem: " + res.error().message;
                } else {
                    const auto& st = res.value();
                    std::ostringstream oss;
                    oss << ".schem v2 (" << st.width << "x" << st.height << "x" << st.length
                        << "), палитра " << st.palette_size
                        << ", BE " << st.block_entities_exported
                        << ", пропущено модовых " << st.skipped_modded_blocks
                        << ", " << (st.file_bytes / 1024) << " КиБ (" << ms << " мс)";
                    summary = oss.str();
                    notice = "Экспорт завершен: " + mmep::io::path_to_utf8(output_path.filename()) +
                             " | " + summary;
                }
            } else {
                mmep::assets::ModelResolver models(*vfs_ptr);
                mmep::assets::TextureRegistry textures(*vfs_ptr);
                mmep::assets::BiomeColorRegistry biomes(*vfs_ptr);

                auto mesh_res = mmep::mesher::mesh_world_box(
                    *session_ptr, models, textures, biomes, lo, hi, m_opts);
                if (!mesh_res) {
                    sev = StatusSeverity::Error;
                    notice = "Ошибка мешинга: " + mesh_res.error().message;
                } else {
                    {
                        std::lock_guard lock(job.mutex);
                        job.has_mesh_stats = true;
                        job.last_mesh_stats = mesh_res.value().stats;
                        job.last_texture_count = mesh_res.value().texture_ids.size();
                        job.stage = (fmt == ExportFormat::Glb)
                                        ? "Запись glTF Binary (.glb)..."
                                        : "Запись Wavefront OBJ (.obj + .mtl)...";
                    }

                    if (fmt == ExportFormat::Glb) {
                        auto res = mmep::exporter::export_mesh_to_glb(
                            mesh_res.value(), textures, output_path, g_opts);
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();
                        if (!res) {
                            sev = StatusSeverity::Error;
                            notice = "Ошибка экспорта GLB: " + res.error().message;
                        } else {
                            const auto& st = res.value();
                            std::ostringstream oss;
                            oss << "GLB: " << st.triangles_written << " треуг., атлас "
                                << st.atlas_width << "x" << st.atlas_height
                                << " (" << st.textures_packed << " текст.), "
                                << (st.glb_bytes / 1024) << " КиБ (" << ms << " мс)";
                            summary = oss.str();
                            notice = "Экспорт GLB завершен: " +
                                     mmep::io::path_to_utf8(output_path.filename()) + " | " + summary;
                        }
                    } else {
                        auto res = mmep::exporter::export_mesh_to_obj(
                            mesh_res.value(), textures, output_path, o_opts);
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();
                        if (!res) {
                            sev = StatusSeverity::Error;
                            notice = "Ошибка экспорта OBJ: " + res.error().message;
                        } else {
                            const auto& st = res.value();
                            std::ostringstream oss;
                            oss << "OBJ: " << st.quads_written << " квадов + "
                                << st.triangles_written << " треуг., "
                                << st.materials_written << " мат., "
                                << st.textures_exported << " текст. (" << ms << " мс)";
                            summary = oss.str();
                            notice = "Экспорт OBJ завершен: " +
                                     mmep::io::path_to_utf8(output_path.filename()) + " | " + summary;
                        }
                    }
                }
            }

            {
                std::lock_guard lock(job.mutex);
                if (!summary.empty()) {
                    job.last_export_summary = std::move(summary);
                }
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
                job.completion_severity = sev;
                job.completion_message = std::move(notice);
            }
            wake_ui_loop();
        });
}

void AppState::copy_selection_to_clipboard() {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы скопировать выделение.");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto [lo, hi] = normalized_selection();
    auto res = mmep::world::copy_box_from_session(*session, lo, hi, true, true);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка копирования в буфер: " + res.error().message);
        return;
    }

    clipboard = std::move(res.value());
    clipboard_rotation_turns = 0;
    log_status(
        StatusSeverity::Success,
        "Скопировано в буфер: " + std::to_string(clipboard->width) + "x" +
            std::to_string(clipboard->height) + "x" + std::to_string(clipboard->length) +
            " (блоков: " + std::to_string(clipboard->non_air_count()) +
            ", BlockEntities: " + std::to_string(clipboard->block_entities.size()) +
            "). Нажмите Ctrl+V для штампа вставки.");
}

void AppState::cut_selection_to_clipboard() {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы вырезать выделение.");
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только чтения (Read-Only).");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto [lo, hi] = normalized_selection();
    auto res = mmep::world::cut_box_from_session(*session, lo, hi, true, true);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка вырезания области: " + res.error().message);
        return;
    }

    clipboard = std::move(res.value());
    clipboard_rotation_turns = 0;
    map_2d_dirty_needs_refresh = true;
    remesh_dirty_bounds(lo, hi);
    if (viewport_mode == ViewportMode::Map2D) {
        start_map_2d_job();
    }
    log_status(
        StatusSeverity::Success,
        "Вырезано в буфер: " + std::to_string(clipboard->width) + "x" +
            std::to_string(clipboard->height) + "x" + std::to_string(clipboard->length) +
            " (блоков: " + std::to_string(clipboard->non_air_count()) +
            "). Нажмите Ctrl+V для штампа или Ctrl+Z для отмены.");
}

void AppState::import_schem_to_clipboard(const std::filesystem::path& path) {
    auto imp = mmep::exporter::import_any_structure_file(path);
    if (!imp) {
        log_status(StatusSeverity::Error, "Ошибка импорта структуры: " + imp.error().message);
        return;
    }

    const std::string fmt_label(mmep::exporter::structure_format_name(imp.value().format));
    const std::size_t reg_cnt = imp.value().region_count;
    clipboard = std::move(imp.value().clipboard);
    clipboard_rotation_turns = 0;
    editor_tool = EditorTool::PasteStamp;
    if (session != nullptr && viewport_mode == ViewportMode::Map2D) {
        set_viewport_mode(ViewportMode::Perspective3D);
    }
    std::string reg_info;
    if (reg_cnt > 1) {
        reg_info = ", регионов: " + std::to_string(reg_cnt);
    }
    log_status(
        StatusSeverity::Success,
        "Структура «" + clipboard->name + "» [" + fmt_label + "] загружена в штамп: " +
            std::to_string(clipboard->width) + "x" + std::to_string(clipboard->height) + "x" +
            std::to_string(clipboard->length) + " (блоков: " +
            std::to_string(clipboard->non_air_count()) + ", BE: " +
            std::to_string(clipboard->block_entities.size()) + reg_info +
            "). ЛКМ в 3D — вставить, R — поворот.");
}

void AppState::rotate_clipboard_90(int quarter_turns_cw) {
    if (!clipboard.has_value() || clipboard->empty()) {
        return;
    }
    clipboard->rotate_y_90(quarter_turns_cw);
    clipboard_rotation_turns = ((clipboard_rotation_turns + quarter_turns_cw) % 4 + 4) % 4;
    log_status(
        StatusSeverity::Info,
        "Штамп повернут (" + std::to_string(clipboard_rotation_turns * 90) + "°): " +
            std::to_string(clipboard->width) + "x" + std::to_string(clipboard->height) + "x" +
            std::to_string(clipboard->length));
}

void AppState::flip_clipboard(bool flip_x, bool flip_z) {
    if (!clipboard.has_value() || clipboard->empty()) {
        return;
    }
    clipboard->flip(flip_x, flip_z);
    log_status(
        StatusSeverity::Info,
        std::string("Штамп отражён по ") + (flip_x ? (flip_z ? "X и Z" : "X") : "Z") + ".");
}

mmep::world::BlockPos AppState::resolve_clipboard_paste_anchor(
    mmep::world::BlockPos target_block) const noexcept {
    if (!clipboard.has_value() || !paste_center_xz) {
        return target_block;
    }
    return mmep::world::BlockPos{
        target_block.x - (clipboard->width / 2),
        target_block.y,
        target_block.z - (clipboard->length / 2)
    };
}

void AppState::paste_clipboard_at(mmep::world::BlockPos target_block) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы вставить штамп.");
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только чтения (Read-Only).");
        return;
    }
    if (!clipboard.has_value() || clipboard->empty()) {
        log_status(StatusSeverity::Warning, "Буфер обмена пуст. Скопируйте область (Ctrl+C) или загрузите .schem.");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto anchor = resolve_clipboard_paste_anchor(target_block);
    mmep::world::PasteOptions opts{};
    opts.skip_air = paste_skip_air;
    opts.include_block_entities = paste_include_block_entities;
    opts.paste_biomes = paste_biomes;
    opts.record_undo = true;
    opts.skip_missing_chunks = true;

    auto res = mmep::world::paste_clipboard_into_session(*session, *clipboard, anchor, opts);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка вставки штампа: " + res.error().message);
        return;
    }

    const auto& ps = res.value();
    map_2d_dirty_needs_refresh = true;
    if (ps.has_dirty_bounds) {
        remesh_dirty_bounds(ps.dirty_min, ps.dirty_max);
    }
    if (viewport_mode == ViewportMode::Map2D) {
        start_map_2d_job();
    }

    std::string msg =
        "Вставлен штамп «" + clipboard->name + "» в (" +
        std::to_string(anchor.x) + ", " + std::to_string(anchor.y) + ", " + std::to_string(anchor.z) +
        "): блоков " + std::to_string(ps.blocks_pasted) +
        ", чанков " + std::to_string(ps.chunks_touched);
    if (ps.block_entities_pasted > 0) {
        msg += ", BE " + std::to_string(ps.block_entities_pasted);
    }
    if (ps.blocks_clipped_y > 0) {
        msg += " [обрезано за пределом высоты Y: " + std::to_string(ps.blocks_clipped_y) + "]";
    }
    if (ps.chunks_skipped > 0) {
        msg += " [пропущено несуществующих ч.: " + std::to_string(ps.chunks_skipped) + "]";
    }
    log_status(StatusSeverity::Success, std::move(msg));
}

void AppState::clear_clipboard() {
    clipboard.reset();
    clipboard_rotation_turns = 0;
    if (editor_tool == EditorTool::PasteStamp) {
        editor_tool = EditorTool::SelectBox;
    }
    log_status(StatusSeverity::Info, "Буфер обмена очищен.");
}


} // namespace mmep::desktop
