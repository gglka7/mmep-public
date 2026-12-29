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
        auto [lo, hi] = normalized_selection();
        if (hd_screenshot.auto_fit_y) {
            bool tightened = false;
            std::int32_t found_min_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t found_max_y = std::numeric_limits<std::int32_t>::min();
            if (session != nullptr && !is_bulk_edit_running()) {
                const std::int32_t cx0 = mmep::world::block_to_chunk(lo.x);
                const std::int32_t cx1 = mmep::world::block_to_chunk(hi.x);
                const std::int32_t cz0 = mmep::world::block_to_chunk(lo.z);
                const std::int32_t cz1 = mmep::world::block_to_chunk(hi.z);
                const std::int64_t chunk_span =
                    static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);
                if (chunk_span > 0 && chunk_span <= 256) {
                    const auto& interner = session->block_interner();
                    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                            auto ch = session->find_loaded_chunk_shared(mmep::world::ChunkPos{cx, cz});
                            if (!ch) continue;
                            const int lx0 = std::max(0, lo.x - cx * 16);
                            const int lx1 = std::min(15, hi.x - cx * 16);
                            const int lz0 = std::max(0, lo.z - cz * 16);
                            const int lz1 = std::min(15, hi.z - cz * 16);
                            for (const auto& [sy, sec] : ch->sections) {
                                if (!sec) continue;
                                const std::int32_t sec_y0 = static_cast<std::int32_t>(sy) * 16;
                                const std::int32_t sec_y1 = sec_y0 + 15;
                                if (sec_y1 < lo.y || sec_y0 > hi.y) continue;
                                const int ly0 = std::max(0, lo.y - sec_y0);
                                const int ly1 = std::min(15, hi.y - sec_y0);
                                for (int ly = ly0; ly <= ly1; ++ly) {
                                    const std::int32_t wy = sec_y0 + ly;
                                    bool row_non_air = false;
                                    for (int lz = lz0; lz <= lz1 && !row_non_air; ++lz) {
                                        for (int lx = lx0; lx <= lx1; ++lx) {
                                            const auto sid = sec->get_block(lx, ly, lz);
                                            if (sid != mmep::world::kAirStateId && !interner.get(sid).is_air()) {
                                                row_non_air = true;
                                                break;
                                            }
                                        }
                                    }
                                    if (row_non_air) {
                                        found_min_y = std::min(found_min_y, wy);
                                        found_max_y = std::max(found_max_y, wy);
                                        tightened = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (tightened && found_min_y <= found_max_y) {
                lo.y = found_min_y;
                hi.y = found_max_y;
            } else if (auto surf_range = map_2d_meta.surface_y_range_in_box(lo.x, lo.z, hi.x, hi.z)) {
                lo.y = std::max(lo.y, surf_range->first - 8);
                hi.y = std::min(hi.y, surf_range->second + 4);
                if (lo.y > hi.y) {
                    std::tie(lo, hi) = normalized_selection();
                }
            }
        }
        return {lo, hi};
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
    const int turn = ((hd_screenshot.ind_quarter_turn % 4) + 4) % 4;

    if (hd_screenshot.camera_mode == HdScreenshotCameraMode::IndevAutoFit) {
        set_viewport_mode(ViewportMode::IsometricIndev);
        // Детерминированный базовый ракурс (исключает двойной поворот после превью!)
        camera.set_yaw_pitch_deg(
            -135.0 + static_cast<double>(turn) * 90.0,
            mmep::render::Camera::kTrueIsometricPitchDeg);
        camera.fit_box_ortho(lo, hi, aspect, 1.04);
    } else if (hd_screenshot.camera_mode == HdScreenshotCameraMode::TopDownOrtho) {
        set_viewport_mode(ViewportMode::TopDownOrtho3D);
        camera.set_top_down_yaw_deg(static_cast<double>(turn) * 90.0);
        camera.fit_box_ortho(lo, hi, aspect, 1.03);
    }
}

void AppState::apply_export_preset(ExportPreset preset) {
    export_preset = preset;
    switch (preset) {
        case ExportPreset::BlenderGlb:
            export_format = ExportFormat::Glb;
            export_deduplicate_double_sided = true;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            mesh_options.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 4;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            glb_options.split_mode = mmep::exporter::GeometrySplitMode::Monolithic;
            glb_options.texture_mode = mmep::exporter::TextureExportMode::Atlas;
            glb_options.rotate_y_turns = 0;
            glb_options.up_axis_z = false;
            break;

        case ExportPreset::BlenderObj:
            export_format = ExportFormat::Obj;
            export_deduplicate_double_sided = true;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            mesh_options.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
            obj_options.scale = 1.0f;
            obj_options.export_textures = true;
            obj_options.flip_v = true;
            obj_options.split_groups_by_material = true;
            obj_options.split_mode = mmep::exporter::GeometrySplitMode::SplitByMaterial;
            obj_options.texture_mode = mmep::exporter::TextureExportMode::IndividualPngs;
            obj_options.atlas_gutter_px = 4;
            obj_options.rotate_y_turns = 0;
            obj_options.up_axis_z = false;
            break;

        case ExportPreset::MineImatorSchem:
            export_format = ExportFormat::SchemV2;
            schem_options.vanilla_only = true;
            schem_options.include_block_entities = true;
            schem_options.schematic_name = "MMEP Export";
            break;

        case ExportPreset::ModpackFullGlb:
            export_format = ExportFormat::Glb;
            export_deduplicate_double_sided = true;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = false;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            mesh_options.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 4;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            glb_options.split_mode = mmep::exporter::GeometrySplitMode::Monolithic;
            glb_options.texture_mode = mmep::exporter::TextureExportMode::Atlas;
            glb_options.rotate_y_turns = 0;
            glb_options.up_axis_z = false;
            break;
    }
}

ExportEstimate AppState::estimate_current_export() const noexcept {
    ExportEstimate est{};
    const auto [lo, hi] = normalized_selection();
    est.width = static_cast<std::int64_t>(hi.x) - lo.x + 1;
    est.height = static_cast<std::int64_t>(hi.y) - lo.y + 1;
    est.length = static_cast<std::int64_t>(hi.z) - lo.z + 1;
    est.volume_blocks = est.width * est.height * est.length;

    const std::int32_t cx0 = mmep::world::block_to_chunk(lo.x);
    const std::int32_t cx1 = mmep::world::block_to_chunk(hi.x);
    const std::int32_t cz0 = mmep::world::block_to_chunk(lo.z);
    const std::int32_t cz1 = mmep::world::block_to_chunk(hi.z);
    const std::int64_t span_cx = static_cast<std::int64_t>(cx1) - cx0 + 1;
    const std::int64_t span_cz = static_cast<std::int64_t>(cz1) - cz0 + 1;
    est.chunks_count = std::max<std::int64_t>(1, span_cx * span_cz);

    const int tile_c = std::clamp(export_tile_chunks, 4, 64);
    if (export_split_tiles && export_format != ExportFormat::SchemV2) {
        const std::int64_t tile_blocks = static_cast<std::int64_t>(tile_c) * 16LL;
        est.tiles_x = static_cast<int>(std::max<std::int64_t>(
            1, ((static_cast<std::int64_t>(hi.x) - lo.x) / tile_blocks) + 1));
        est.tiles_z = static_cast<int>(std::max<std::int64_t>(
            1, ((static_cast<std::int64_t>(hi.z) - lo.z) / tile_blocks) + 1));
        est.total_tiles = std::max(1, est.tiles_x * est.tiles_z);
    } else {
        est.tiles_x = 1;
        est.tiles_z = 1;
        est.total_tiles = 1;
    }

    // Реалистичная оценка полигонов и размера файла с учётом Surface-Only / Solid Leaves / Cull Caves
    double tris_per_chunk = 3400.0;
    if (mesh_options.surface_only) {
        tris_per_chunk = 1450.0;
    } else if (mesh_options.cull_caves) {
        tris_per_chunk = 2200.0;
    }
    if (mesh_options.solid_leaves) {
        tris_per_chunk *= 0.68;
    }
    if (mesh_options.hide_plants) {
        tris_per_chunk *= 0.80;
    }
    const double height_factor = std::clamp(static_cast<double>(est.height) / 96.0, 0.25, 2.2);
    const double footprint_chunks = static_cast<double>(est.width * est.length) / 256.0;
    est.estimated_triangles = static_cast<std::uint64_t>(
        std::max(12.0, footprint_chunks * tris_per_chunk * height_factor));

    if (export_format == ExportFormat::Glb) {
        const std::uint64_t bytes_per_tri =
            (glb_options.texture_mode == mmep::exporter::TextureExportMode::SolidColors) ? 54ULL : 68ULL;
        const bool has_embedded_tex =
            glb_options.embed_textures &&
            (glb_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
        est.estimated_bytes = est.estimated_triangles * bytes_per_tri +
            (has_embedded_tex ? (450ULL * 1024ULL * static_cast<std::uint64_t>(est.total_tiles)) : 0ULL);
    } else if (export_format == ExportFormat::Obj) {
        const std::uint64_t bytes_per_tri =
            (obj_options.texture_mode == mmep::exporter::TextureExportMode::SolidColors) ? 105ULL : 145ULL;
        const bool has_tex = (obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
        est.estimated_bytes = est.estimated_triangles * bytes_per_tri +
            (has_tex ? (300ULL * 1024ULL) : 0ULL);
    } else {
        // Сжатый gzip .schem v2 (~0.18 байта на воксель в среднем)
        est.estimated_bytes = static_cast<std::uint64_t>(
            std::max(1024.0, static_cast<double>(est.volume_blocks) * 0.18));
    }

    est.is_huge_warning =
        (export_format != ExportFormat::SchemV2) &&
        (est.estimated_triangles > 2'500'000ULL || est.chunks_count > 256);
    return est;
}

namespace {

std::filesystem::path normalize_export_output_extension(
    std::filesystem::path p,
    ExportFormat fmt) {
    if (p.empty()) {
        return p;
    }
    std::string ext = mmep::io::path_to_utf8(p.extension());
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (fmt == ExportFormat::Obj && ext != ".obj") {
        p += ".obj";
    } else if (fmt == ExportFormat::Glb && ext != ".glb" && ext != ".gltf") {
        p += ".glb";
    } else if (fmt == ExportFormat::SchemV2 && ext != ".schem") {
        p += ".schem";
    }
    return p;
}

} // namespace

void AppState::request_export_to_path(const std::filesystem::path& raw_output_path) {
    if (raw_output_path.empty()) {
        return;
    }
    const std::filesystem::path output_path = normalize_export_output_extension(raw_output_path, export_format);
    // Защита папки textures/ при экспорте .obj с отдельными PNG-текстурами:
    // если рядом уже есть непустая папка textures/, предупреждаем и предлагаем варианты!
    if (export_format == ExportFormat::Obj &&
        obj_options.texture_mode == mmep::exporter::TextureExportMode::IndividualPngs) {
        const std::filesystem::path out_dir = output_path.has_parent_path()
            ? output_path.parent_path()
            : std::filesystem::path(".");
        const std::filesystem::path tex_dir = out_dir / "textures";
        std::error_code ec;
        if (std::filesystem::is_directory(tex_dir, ec) && !ec) {
            std::size_t existing_cnt = 0;
            for (auto it = std::filesystem::directory_iterator(
                     tex_dir, std::filesystem::directory_options::skip_permission_denied, ec);
                 !ec && it != std::filesystem::directory_iterator();
                 it.increment(ec)) {
                ++existing_cnt;
                if (existing_cnt >= 9999) break;
            }
            if (existing_cnt > 0) {
                pending_obj_export_path = output_path;
                pending_obj_tex_dir = tex_dir;
                pending_obj_tex_existing_files = existing_cnt;

                // Подбираем чистое уникальное имя папки рядом (<stem>_textures или textures_2, textures_3, ...)
                std::string raw_stem = mmep::io::path_to_utf8(output_path.stem());
                std::string clean_stem;
                for (unsigned char ch : raw_stem) {
                    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
                        clean_stem.push_back(static_cast<char>(ch));
                    } else if (ch == ' ') {
                        clean_stem.push_back('_');
                    }
                }
                std::string cand = (!clean_stem.empty() && clean_stem.size() <= 40)
                    ? (clean_stem + "_textures")
                    : std::string("textures_2");
                if (std::filesystem::exists(out_dir / mmep::io::path_from_utf8(cand), ec)) {
                    for (int n = 2; n <= 999; ++n) {
                        const std::string try_name = "textures_" + std::to_string(n);
                        ec.clear();
                        if (!std::filesystem::exists(out_dir / mmep::io::path_from_utf8(try_name), ec)) {
                            cand = try_name;
                            break;
                        }
                    }
                }
                pending_obj_unique_subdir = std::move(cand);
                show_obj_tex_conflict_modal = true;
                return;
            }
        }
        obj_options.textures_subdir = "textures";
    }
    start_export_job(output_path);
}

void AppState::start_export_job(const std::filesystem::path& raw_output_path) {
    const std::filesystem::path output_path = normalize_export_output_extension(raw_output_path, export_format);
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
    const bool do_tiles = export_split_tiles && (fmt != ExportFormat::SchemV2);
    const int tile_chunks = std::clamp(export_tile_chunks, 4, 64);
    mmep::mesher::MeshOptions m_opts = mesh_options;
    std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;
    std::shared_ptr<const mmep::assets::ModAdapterRegistry> adapters_snap = mod_adapters;
    std::shared_ptr<const mmep::mod_codecs::ModCodecRegistry> codecs_snap = mod_codecs_registry;
    m_opts.adapters = adapters_snap.get();
    m_opts.mod_codecs = codecs_snap.get();
    m_opts.cancel_flag = &job.cancel_requested;
    m_opts.world_min_y = session->min_valid_y();
    // При экспорте ВСЕГДА оставляем нижнюю грань на уровне пустоты и делаем сплошной срез по границе бокса,
    // чтобы в Blender не было полых стен или открытого дна!
    m_opts.cull_void_bottom = false;
    m_opts.treat_outside_bounds_as_air = true;
    // Для .schem дедупликация не применяется; для OBJ/GLB применяем настройку export_deduplicate_double_sided
    // (отдельно от 3D-вьюпорта, где cutout использует backface culling!).
    if (fmt == ExportFormat::SchemV2) {
        m_opts.deduplicate_double_sided_faces = false;
        m_opts.split_by_block_type = false;
    } else {
        m_opts.deduplicate_double_sided_faces = export_deduplicate_double_sided;
        const auto active_split = (fmt == ExportFormat::Glb) ? glb_options.split_mode : obj_options.split_mode;
        m_opts.split_by_block_type = (active_split == mmep::exporter::GeometrySplitMode::SplitByBlockType);
    }
    mmep::exporter::GlbExportOptions g_opts = glb_options;
    g_opts.scale = (std::isfinite(g_opts.scale) && g_opts.scale > 0.0f)
        ? std::clamp(g_opts.scale, 1e-4f, 1e4f) : 1.0f;
    mmep::exporter::ObjExportOptions o_opts = obj_options;
    o_opts.scale = (std::isfinite(o_opts.scale) && o_opts.scale > 0.0f)
        ? std::clamp(o_opts.scale, 1e-4f, 1e4f) : 1.0f;
    o_opts.export_textures = (o_opts.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
    o_opts.split_groups_by_material = (o_opts.split_mode == mmep::exporter::GeometrySplitMode::SplitByMaterial);
    const mmep::exporter::SchemExportOptions s_opts = schem_options;
    mmep::world::WorldSession* session_ptr = session.get();
    last_export_path = output_path;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 1;
        job.stage = do_tiles ? "Тайловый экспорт области..." : "Экспорт области...";
    }

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread(
        [this, session_ptr, vfs_snap = std::move(vfs_snap), adapters_snap = std::move(adapters_snap),
         codecs_snap = std::move(codecs_snap),
         lo, hi, fmt, do_tiles, tile_chunks, m_opts, g_opts, o_opts, s_opts, output_path]() mutable {
            (void)adapters_snap;
            (void)codecs_snap;
            const mmep::assets::AssetVfs* vfs_ptr = vfs_snap.get();
            const auto t0 = std::chrono::steady_clock::now();

            StatusSeverity sev = StatusSeverity::Success;
            std::string summary;
            std::string notice;

            try {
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
            } else if (do_tiles) {
                // Разбиение большой сцены на тайлы K×K чанков (<stem>_x0_z0.glb / .obj)
                const std::int64_t tile_blocks = static_cast<std::int64_t>(tile_chunks) * 16LL;
                const std::int64_t span_x = static_cast<std::int64_t>(hi.x) - static_cast<std::int64_t>(lo.x) + 1LL;
                const std::int64_t span_z = static_cast<std::int64_t>(hi.z) - static_cast<std::int64_t>(lo.z) + 1LL;
                const std::int64_t tx_cnt = std::max<std::int64_t>(1LL, (span_x + tile_blocks - 1LL) / tile_blocks);
                const std::int64_t tz_cnt = std::max<std::int64_t>(1LL, (span_z + tile_blocks - 1LL) / tile_blocks);
                constexpr std::int64_t kMaxDesktopExportTiles = 65536LL;
                if (tx_cnt > kMaxDesktopExportTiles || tz_cnt > kMaxDesktopExportTiles ||
                    tx_cnt * tz_cnt > kMaxDesktopExportTiles) {
                    sev = StatusSeverity::Error;
                    notice = "Слишком большая сетка тайлов экспорта (" + std::to_string(tx_cnt) + "×" +
                             std::to_string(tz_cnt) + "); уменьшите область выделения или увеличьте размер тайла.";
                } else {
                const std::size_t total_tiles = static_cast<std::size_t>(tx_cnt * tz_cnt);
                {
                    std::lock_guard lock(job.mutex);
                    job.progress_total = total_tiles;
                }

                mmep::assets::ModelResolver models(*vfs_ptr);
                mmep::assets::TextureRegistry textures(*vfs_ptr);
                mmep::assets::BiomeColorRegistry biomes(*vfs_ptr);

                const auto parent_dir = output_path.has_parent_path() ? output_path.parent_path() : std::filesystem::path(".");
                const std::string stem = mmep::io::path_to_utf8(output_path.stem());
                const std::string ext = (fmt == ExportFormat::Glb) ? ".glb" : ".obj";

                std::size_t tiles_written = 0;
                std::size_t total_tris = 0;
                std::size_t total_bytes = 0;
                std::size_t tile_idx = 0;
                bool failed = false;
                bool cancelled = false;

                for (std::int64_t tz = 0; tz < tz_cnt && !failed; ++tz) {
                    for (std::int64_t tx = 0; tx < tx_cnt && !failed; ++tx) {
                        if (job.cancel_requested.load(std::memory_order_relaxed)) {
                            cancelled = true;
                            break;
                        }
                        ++tile_idx;
                        const std::int64_t tlx = static_cast<std::int64_t>(lo.x) + tx * tile_blocks;
                        const std::int64_t tlz = static_cast<std::int64_t>(lo.z) + tz * tile_blocks;
                        const std::int64_t thx = std::min<std::int64_t>(hi.x, tlx + tile_blocks - 1LL);
                        const std::int64_t thz = std::min<std::int64_t>(hi.z, tlz + tile_blocks - 1LL);
                        const mmep::world::BlockPos t_lo{
                            static_cast<std::int32_t>(tlx),
                            lo.y,
                            static_cast<std::int32_t>(tlz),
                        };
                        const mmep::world::BlockPos t_hi{
                            static_cast<std::int32_t>(thx),
                            hi.y,
                            static_cast<std::int32_t>(thz),
                        };
                        {
                            std::lock_guard lock(job.mutex);
                            job.progress_done = tile_idx - 1;
                            job.stage = "Тайл " + std::to_string(tile_idx) + " / " + std::to_string(total_tiles) +
                                        " (x" + std::to_string(tx) + "_z" + std::to_string(tz) + ")...";
                        }
                        mmep::mesher::MeshOptions tile_mopts = m_opts;
                        tile_mopts.center_xz_origin = false; // Сохраняем мировое стыкование тайлов!
                        // Cutaway walls ONLY on the outer selection bounds [lo..hi], NEVER on internal tile seams!
                        tile_mopts.has_cutaway_bounds = true;
                        tile_mopts.cutaway_min = lo;
                        tile_mopts.cutaway_max = hi;

                        auto mesh_res = mmep::mesher::mesh_world_box(
                            *session_ptr, models, textures, biomes, t_lo, t_hi, tile_mopts);
                        if (!mesh_res) {
                            sev = StatusSeverity::Error;
                            notice = "Ошибка мешинга тайла: " + mesh_res.error().message;
                            failed = true;
                            break;
                        }
                        if (mesh_res.value().stats.total_triangles == 0) {
                            continue;
                        }
                        const auto tile_path = parent_dir / mmep::io::path_from_utf8(
                            stem + "_x" + std::to_string(tx) + "_z" + std::to_string(tz) + ext);

                        // Смещение тайла относительно общего начала экспорта в double/int64,
                        // чтобы на дальних координатах |X,Z| > 16.7M не терялась точность float!
                        const double origin_x = m_opts.center_xz_origin
                            ? (static_cast<double>(static_cast<std::int64_t>(lo.x) + static_cast<std::int64_t>(hi.x) + 1LL) * 0.5)
                            : static_cast<double>(lo.x);
                        const double origin_y = static_cast<double>(lo.y);
                        const double origin_z = m_opts.center_xz_origin
                            ? (static_cast<double>(static_cast<std::int64_t>(lo.z) + static_cast<std::int64_t>(hi.z) + 1LL) * 0.5)
                            : static_cast<double>(lo.z);
                        const float dx_blocks = static_cast<float>(static_cast<double>(t_lo.x) - origin_x);
                        const float dy_blocks = static_cast<float>(static_cast<double>(t_lo.y) - origin_y);
                        const float dz_blocks = static_cast<float>(static_cast<double>(t_lo.z) - origin_z);

                        if (fmt == ExportFormat::Glb) {
                            mmep::exporter::GlbExportOptions tile_g_opts = g_opts;
                            // root_translation is specified in unscaled world blocks (glb_exporter multiplies by scale).
                            tile_g_opts.root_translation = {dx_blocks, dy_blocks, dz_blocks};
                            auto res = mmep::exporter::export_mesh_to_glb(
                                mesh_res.value(), textures, tile_path, tile_g_opts);
                            if (!res) {
                                sev = StatusSeverity::Error;
                                notice = "Ошибка экспорта тайла GLB: " + res.error().message;
                                failed = true;
                                break;
                            }
                            total_tris += res.value().triangles_written;
                            total_bytes += res.value().glb_bytes;
                        } else {
                            mmep::exporter::ObjExportOptions tile_o_opts = o_opts;
                            tile_o_opts.world_offset = {dx_blocks, dy_blocks, dz_blocks};
                            auto res = mmep::exporter::export_mesh_to_obj(
                                mesh_res.value(), textures, tile_path, tile_o_opts);
                            if (!res) {
                                sev = StatusSeverity::Error;
                                notice = "Ошибка экспорта тайла OBJ: " + res.error().message;
                                failed = true;
                                break;
                            }
                            total_tris += res.value().triangles_written;
                            std::error_code fec;
                            total_bytes += static_cast<std::size_t>(std::filesystem::file_size(tile_path, fec));
                        }
                        ++tiles_written;
                    }
                }

                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
                if (!failed) {
                    if (cancelled) {
                        sev = StatusSeverity::Warning;
                        notice = "Тайловый экспорт отменён (успело записаться тайлов: " +
                                 std::to_string(tiles_written) + ").";
                    } else {
                        std::ostringstream oss;
                        oss << "Тайлы (" << tiles_written << "/" << total_tiles << "): "
                            << total_tris << " треуг., "
                            << (total_bytes / 1024) << " КиБ (" << ms << " мс)";
                        summary = oss.str();
                        notice = "Тайловый экспорт завершён: " + stem + "_x*_z*" + ext + " | " + summary;
                    }
                }
                }
            } else {
                mmep::assets::ModelResolver models(*vfs_ptr);
                mmep::assets::TextureRegistry textures(*vfs_ptr);
                mmep::assets::BiomeColorRegistry biomes(*vfs_ptr);

                auto mesh_res = mmep::mesher::mesh_world_box(
                    *session_ptr, models, textures, biomes, lo, hi, m_opts);
                if (!mesh_res) {
                    if (job.cancel_requested.load(std::memory_order_relaxed)) {
                        sev = StatusSeverity::Warning;
                        notice = "Экспорт отменён пользователем.";
                    } else {
                        sev = StatusSeverity::Error;
                        notice = "Ошибка мешинга: " + mesh_res.error().message;
                    }
                } else if (job.cancel_requested.load(std::memory_order_relaxed)) {
                    sev = StatusSeverity::Warning;
                    notice = "Экспорт отменён пользователем.";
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
                            oss << "GLB: " << st.triangles_written << " треуг., "
                                << st.objects_written << " объ., "
                                << st.materials_written << " мат.";
                            if (st.atlas_width > 0 && st.atlas_height > 0) {
                                oss << ", атлас " << st.atlas_width << "x" << st.atlas_height
                                    << " (" << st.textures_packed << " текст.)";
                            } else if (st.textures_packed > 0) {
                                oss << ", " << st.textures_packed << " PNG";
                            } else {
                                oss << ", сплошные цвета";
                            }
                            oss << ", " << (st.glb_bytes / 1024) << " КиБ (" << ms << " мс)";
                            summary = oss.str();
                            notice = "Экспорт GLB завершен: " +
                                     mmep::io::path_to_utf8(output_path) + " | " + summary;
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
                                     mmep::io::path_to_utf8(output_path) + " | " + summary;
                        }
                    }
                }
            }
            } catch (const std::exception& e) {
                sev = StatusSeverity::Error;
                notice = std::string("Внутренняя ошибка экспорта: ") + e.what();
            } catch (...) {
                sev = StatusSeverity::Error;
                notice = "Неизвестная внутренняя ошибка экспорта.";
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
