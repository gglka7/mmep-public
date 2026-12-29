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

mmep::world::MmepProjectMetadata build_stashed_doc_mmep_snapshot(
    const WorldDocument& doc,
    const AppState& state) {
    mmep::world::MmepProjectMetadata meta = doc.mmep_metadata;
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    if (meta.created_unix == 0) {
        meta.created_unix = now_unix;
    }
    meta.updated_unix = now_unix;
    meta.format_version = 2;
    meta.world_path = mmep::io::path_to_utf8(doc.world_dir);
    if (doc.session != nullptr) {
        meta.dimension_id = doc.session->dimension().id;
        meta.data_version = doc.session->world_data_version();
        meta.safe_copy_mode = doc.session->is_safe_copy_mode();
    }
    meta.local_mods.clear();
    for (const auto& m : doc.local_mods) {
        meta.local_mods.push_back({mmep::io::path_to_utf8(m.path), m.enabled});
    }
    meta.local_resource_packs.clear();
    for (const auto& rp : doc.local_resource_packs) {
        meta.local_resource_packs.push_back({mmep::io::path_to_utf8(rp.path), rp.enabled});
    }
    meta.has_session_state = true;
    {
        auto& sc = meta.session_camera;
        sc.viewport_mode = static_cast<int>(doc.viewport_mode);
        const glm::dvec3 p = doc.camera.position();
        sc.pos[0] = p.x;
        sc.pos[1] = p.y;
        sc.pos[2] = p.z;
        sc.yaw_deg = doc.camera.yaw_deg();
        sc.pitch_deg = doc.camera.pitch_deg();
        sc.top_down_yaw_deg = doc.camera.top_down_yaw_deg();
        sc.fov_y_deg = doc.camera.fov_y_deg();
        const glm::dvec3 it = doc.camera.iso_target();
        sc.iso_target[0] = it.x;
        sc.iso_target[1] = it.y;
        sc.iso_target[2] = it.z;
        sc.ortho_height = doc.camera.ortho_height();
        sc.camera_speed = doc.has_saved_tab_options ? doc.camera_speed : state.camera_speed;
        sc.walk_physics = doc.has_saved_tab_options ? doc.camera_walk_physics : state.camera_walk_physics;
        sc.map_center_x = doc.map_2d_view.center_x;
        sc.map_center_z = doc.map_2d_view.center_z;
        sc.map_pixels_per_block = doc.map_2d_view.pixels_per_block;
    }
    {
        const auto& mopts = doc.has_saved_tab_options ? doc.mesh_options : state.mesh_options;
        auto& sv = meta.session_viewport;
        sv.selection_min = doc.selection_min;
        sv.selection_max = doc.selection_max;
        sv.cursor_block = doc.cursor_block;
        sv.stream_radius_chunks = doc.has_saved_tab_options ? doc.stream_radius_chunks : state.stream_radius_chunks;
        sv.surface_render_mode = static_cast<int>(
            doc.has_saved_tab_options ? doc.surface_render_mode : state.surface_render_mode);
        sv.stream_auto_follow_camera =
            doc.has_saved_tab_options ? doc.stream_auto_follow_camera : state.stream_auto_follow_camera;
        sv.has_loaded_3d_scene = doc.has_loaded_3d_scene;
        sv.active_scene_whole_world = doc.active_scene_whole_world;
        sv.show_grid = state.viewport_show_grid;
        sv.show_selection_box = state.viewport_show_selection_box;
        sv.enable_fog = state.viewport_enable_fog;
        sv.enable_distant_lod = state.settings.enable_distant_lod;
        sv.lod_distance_chunks = state.settings.lod_distance_chunks;
        sv.include_fluids = mopts.include_fluids;
        sv.show_barrier_blocks = mopts.show_barrier_blocks;
        sv.hide_plants = mopts.hide_plants;
        sv.hide_stone_and_deepslate = mopts.hide_stone_and_deepslate;
        sv.surface_margin_below = mopts.surface_margin_below;
        sv.only_block_substring = mopts.only_block_substring;
        sv.excluded_block_ids.assign(
            mopts.excluded_block_ids.begin(),
            mopts.excluded_block_ids.end());
    }
    {
        auto& sa = meta.session_assets;
        const auto& effective_jar = !doc.session_client_jar.empty()
            ? doc.session_client_jar
            : state.asset_profile.vanilla_client_jar;
        sa.vanilla_client_jar = mmep::io::path_to_utf8(effective_jar);
        sa.use_programmer_art = doc.session_use_programmer_art.value_or(state.use_programmer_art);
        sa.programmer_art_path = mmep::io::path_to_utf8(state.programmer_art_path);
    }
    {
        auto& se = meta.session_export;
        se.export_format = static_cast<int>(state.export_format);
        se.export_preset = static_cast<int>(state.export_preset);
        se.glb_scale = state.glb_options.scale;
        se.glb_gutter_px = state.glb_options.atlas_gutter_px;
        se.glb_embed_textures = state.glb_options.embed_textures;
        se.glb_double_sided = state.glb_options.double_sided_transparent;
        se.glb_split_mode = static_cast<int>(state.glb_options.split_mode);
        se.glb_texture_mode = static_cast<int>(state.glb_options.texture_mode);
        se.glb_rotate_y_turns = state.glb_options.rotate_y_turns;
        se.glb_up_axis_z = state.glb_options.up_axis_z;
        se.obj_scale = state.obj_options.scale;
        se.obj_export_textures = state.obj_options.export_textures;
        se.obj_flip_v = state.obj_options.flip_v;
        se.obj_split_groups = state.obj_options.split_groups_by_material;
        se.obj_split_mode = static_cast<int>(state.obj_options.split_mode);
        se.obj_texture_mode = static_cast<int>(state.obj_options.texture_mode);
        se.obj_atlas_gutter_px = state.obj_options.atlas_gutter_px;
        se.obj_rotate_y_turns = state.obj_options.rotate_y_turns;
        se.obj_up_axis_z = state.obj_options.up_axis_z;
        se.schem_vanilla_only = state.schem_options.vanilla_only;
        se.schem_include_be = state.schem_options.include_block_entities;
        se.schem_name = state.schem_options.schematic_name;
        se.hd_width = state.hd_screenshot.width;
        se.hd_height = state.hd_screenshot.height;
        se.hd_camera_mode = static_cast<int>(state.hd_screenshot.camera_mode);
        se.hd_target_bounds = static_cast<int>(state.hd_screenshot.target_bounds);
        se.hd_quarter_turn = state.hd_screenshot.ind_quarter_turn;
        se.hd_transparent_bg = state.hd_screenshot.transparent_bg;
    }
    return meta;
}

std::filesystem::path find_autosave_session_file(const std::filesystem::path& dir) {
    std::error_code ec;
    const auto bak = dir / "session.mmepbak";
    if (std::filesystem::is_regular_file(bak, ec) && !ec) {
        return bak;
    }
    const auto legacy = dir / "session.mmep";
    if (std::filesystem::is_regular_file(legacy, ec) && !ec) {
        return legacy;
    }
    return {};
}

std::uint64_t compute_session_view_hash(const AppState& state) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) noexcept {
        h ^= v;
        h *= 1099511628211ULL;
    };
    const auto p = state.camera.position();
    mix(static_cast<std::uint64_t>(std::llround(p.x * 0.5)));
    mix(static_cast<std::uint64_t>(std::llround(p.y * 0.5)));
    mix(static_cast<std::uint64_t>(std::llround(p.z * 0.5)));
    mix(static_cast<std::uint64_t>(std::llround(state.camera.yaw_deg() * 0.2)));
    mix(static_cast<std::uint64_t>(std::llround(state.camera.pitch_deg() * 0.2)));
    mix(static_cast<std::uint64_t>(state.viewport_mode));
    mix(static_cast<std::uint64_t>(state.selection_min.x));
    mix(static_cast<std::uint64_t>(state.selection_min.y));
    mix(static_cast<std::uint64_t>(state.selection_min.z));
    mix(static_cast<std::uint64_t>(state.selection_max.x));
    mix(static_cast<std::uint64_t>(state.selection_max.y));
    mix(static_cast<std::uint64_t>(state.selection_max.z));
    mix(static_cast<std::uint64_t>(state.stream_radius_chunks));
    mix(static_cast<std::uint64_t>(state.surface_render_mode));
    mix(static_cast<std::uint64_t>(state.mesh_options.include_fluids ? 1 : 0));
    mix(static_cast<std::uint64_t>(state.mesh_options.hide_plants ? 1 : 0));
    mix(static_cast<std::uint64_t>(state.mesh_options.solid_leaves ? 1 : 0));
    mix(static_cast<std::uint64_t>(state.local_mods.size()));
    mix(static_cast<std::uint64_t>(state.local_resource_packs.size()));
    return h;
}

bool inspect_autosave_entry(
    const std::filesystem::path& dir,
    std::string_view expected_dim_id,
    std::string kind_label,
    AutosaveVersionEntry& out_entry) {
    auto chunk_res = mmep::world::inspect_autosave_snapshot(dir);
    const bool has_chunks = chunk_res && chunk_res.value().has_value() && !chunk_res.value()->chunks.empty();
    const auto session_file = find_autosave_session_file(dir);
    const bool has_session = !session_file.empty();
    if (!has_chunks && !has_session) {
        return false;
    }

    mmep::world::AutosaveSnapshotInfo info{};
    if (has_chunks) {
        info = *chunk_res.value();
    } else if (has_session) {
        if (auto meta_res = mmep::world::load_mmep_project_file(session_file)) {
            info.dimension_id = meta_res.value().dimension_id;
            info.saved_at_unix = meta_res.value().updated_unix;
        }
        if (info.saved_at_unix <= 0) {
            info.saved_at_unix = static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count());
        }
    }
    if (!expected_dim_id.empty() && !info.dimension_id.empty() && info.dimension_id != expected_dim_id) {
        return false;
    }

    out_entry = AutosaveVersionEntry{dir, std::move(kind_label), std::move(info), has_session};
    return true;
}

} // namespace

std::filesystem::path AppState::autosave_world_root_for(
    const std::filesystem::path& world_dir,
    std::string_view dim_id) const {
    if (world_dir.empty()) {
        return {};
    }
    const std::filesystem::path base =
        !settings.autosave_custom_dir.empty()
            ? mmep::io::path_from_utf8(settings.autosave_custom_dir)
            : resolve_autosave_root_dir();
    return base / mmep::io::path_from_utf8(make_autosave_dir_key(world_dir, dim_id));
}

std::filesystem::path AppState::current_autosave_world_root() const {
    if (session == nullptr || current_world_dir.empty()) {
        return {};
    }
    return autosave_world_root_for(current_world_dir, session->dimension().id);
}

std::vector<AutosaveVersionEntry> AppState::scan_autosave_versions_for_active() const {
    std::vector<AutosaveVersionEntry> out;
    const auto root = current_autosave_world_root();
    if (root.empty() || session == nullptr) {
        return out;
    }
    const std::string& dim_id = session->dimension().id;
    std::error_code ec;

    auto try_add = [&](const std::filesystem::path& dir, std::string kind_label) {
        AutosaveVersionEntry entry{};
        if (inspect_autosave_entry(dir, dim_id, std::move(kind_label), entry)) {
            out.push_back(std::move(entry));
        }
    };

    // 1. Обратная совместимость со снимком в корневой папке мира
    try_add(root, "Автосохранение");

    // 2. Кольцевые версии и quit-сеанс (в стиле Blender)
    if (std::filesystem::is_directory(root, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (ec) {
                break;
            }
            if (!entry.is_directory(ec) || ec) {
                continue;
            }
            const std::string name = mmep::io::path_to_utf8(entry.path().filename());
            if (name == "quit") {
                try_add(entry.path(), "Последний сеанс (выход)");
            } else if (name == "session_latest") {
                try_add(entry.path(), "Сессия (камера/настройки)");
            } else if (name.starts_with("autosave_")) {
                try_add(entry.path(), "Автосохранение");
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const AutosaveVersionEntry& a, const AutosaveVersionEntry& b) {
        return a.info.saved_at_unix > b.info.saved_at_unix;
    });
    return out;
}

void AppState::refresh_recovery_versions() {
    recovery_versions = scan_autosave_versions_for_active();
}

void AppState::tick_autosave() {
    if (!autosave_enabled ||
        autosave_interval_sec <= 0 ||
        session == nullptr ||
        is_active_doc_temp_structure() ||
        is_job_running() ||
        pending_autosave_recovery.has_value()) {
        return;
    }

    // Автоматически отслеживаем сдвиг камеры, области выделения, режимов и фильтров,
    // чтобы резервный .mmepbak в временной/state-папке сохранялся даже без правки блоков (Read-Only / обзор),
    // но НЕ помечаем session_modified (чтобы перемещение камеры не вызывало ложных «Несохранённых изменений»!).
    const std::uint64_t cur_view_hash = compute_session_view_hash(*this);
    if (last_autosave_view_hash_ == 0) {
        last_autosave_view_hash_ = cur_view_hash;
    } else if (cur_view_hash != last_autosave_view_hash_) {
        last_autosave_view_hash_ = cur_view_hash;
        autosave_view_dirty_ = true;
        ++session_state_revision;
    }

    const std::size_t dirty = session->is_read_only() ? 0ULL : session->dirty_chunk_count();
    const std::uint64_t rev = session->edit_revision();
    const bool has_chunk_changes = (dirty > 0 && rev != last_autosaved_revision);
    const bool has_session_changes =
        (session_modified || world_border_modified || autosave_view_dirty_) &&
        (session_state_revision != last_autosaved_session_revision);

    const auto now = std::chrono::steady_clock::now();
    if (!has_chunk_changes && !has_session_changes) {
        if (dirty == 0) {
            autosave_had_dirty_chunks = false;
            last_autosaved_revision = rev;
        }
        return;
    }
    if (!autosave_had_dirty_chunks) {
        autosave_had_dirty_chunks = true;
    }

    if (session->has_active_transaction() || is_job_running() || viewport_brush_dragging) {
        return;
    }

    const auto elapsed_sec =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_autosave_time).count();
    if (elapsed_sec < autosave_interval_sec) {
        return;
    }

    // Тихое фоновое автосохранение .mmepbak (+ чанков при наличии правок) без спама в строке состояния
    run_manual_autosave_now(true);
}

void AppState::run_manual_autosave_now(bool quiet) {
    if (session == nullptr) {
        return;
    }
    if (session->has_active_transaction() || is_job_running()) {
        if (!quiet) {
            log_status(StatusSeverity::Warning, "Невозможно выполнить автосохранение во время активной операции.");
        }
        return;
    }

    const std::size_t dirty = session->is_read_only() ? 0ULL : session->dirty_chunk_count();
    const bool has_session_changes = session_modified || world_border_modified || autosave_view_dirty_;
    if (dirty == 0 && !has_session_changes && quiet) {
        last_autosave_time = std::chrono::steady_clock::now();
        last_autosaved_revision = session->edit_revision();
        last_autosaved_session_revision = session_state_revision;
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    if (dirty > 0 && autosave_write_directly_to_world && !session->is_safe_copy_mode() && !session->is_read_only()) {
        save_world_changes(false);
        last_autosave_time = std::chrono::steady_clock::now();
        if (session->dirty_chunk_count() == 0 && !world_border_modified) {
            last_autosave_label = format_unix_time_hms(now_unix) + " (в мир)";
        }
        return;
    }

    const auto root = current_autosave_world_root();
    if (root.empty()) {
        return;
    }

    // Находим самый свежий предыдущий снимок для инкрементального переиспользования нетронутых чанков (экономия SSD)
    std::filesystem::path prev_snap_dir;
    {
        std::error_code pec;
        if (std::filesystem::is_directory(root, pec) && !pec) {
            for (const auto& entry : std::filesystem::directory_iterator(root, pec)) {
                if (pec) break;
                if (entry.is_directory(pec) && !pec) {
                    const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                    if (name.starts_with("autosave_") &&
                        (prev_snap_dir.empty() || entry.path() > prev_snap_dir)) {
                        prev_snap_dir = entry.path();
                    }
                }
            }
        }
    }

    // Keep metadata-only (dirty == 0) snapshots in a dedicated `session_latest` slot so camera/UI
    // movements NEVER evict the ring buffer of real chunk-edit autosaves (`autosave_*`)!
    const bool has_real_chunks = (dirty > 0 && !session->is_read_only());
    const std::filesystem::path snap_dir = has_real_chunks
        ? (root / ("autosave_" + std::to_string(now_unix)))
        : (root / "session_latest");
    std::size_t chunks_saved = 0;

    if (has_real_chunks) {
        auto res = session->write_autosave_snapshot(snap_dir, prev_snap_dir);
        if (!res) {
            last_autosave_time = std::chrono::steady_clock::now();
            log_status(StatusSeverity::Error, "Ошибка автосохранения чанков: " + res.error().message);
            return;
        }
        chunks_saved = res.value();
    }

    // Всегда пишем лёгкий .mmepbak-снимок метаданных сессии (камера, выделение, фильтры, экспорт, ресурсы)
    // во временной/state-папке автосохранений даже при dirty == 0 и в режиме Read-Only!
    {
        const auto session_snap = build_mmep_metadata_snapshot(false);
        auto sm_res = mmep::world::save_mmep_project_file(snap_dir / "session.mmepbak", session_snap);
        if (!sm_res) {
            last_autosave_time = std::chrono::steady_clock::now();
            log_status(StatusSeverity::Error, "Ошибка автосохранения сессии: " + sm_res.error().message);
            return;
        }
    }

    last_autosave_time = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        last_autosave_time - t0)
                        .count();

    // Сохраняем метаданные мира рядом со снимком для списка автосейвов на Стартовом экране
    {
        nlohmann::json meta = {
            {"world_name", mmep::io::path_to_utf8(current_world_dir.filename())},
            {"world_dir", mmep::io::path_to_utf8(current_world_dir)},
            {"dimension_id", session->dimension().id},
            {"saved_at_unix", now_unix},
            {"has_session_snapshot", true},
            {"chunk_count", chunks_saved},
        };
        const std::string dumped = meta.dump(2);
        const std::span<const std::uint8_t> raw(
            reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
        (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
    }

    last_autosaved_revision = session->edit_revision();
    last_autosaved_session_revision = session_state_revision;
    autosave_view_dirty_ = false;
    last_autosave_label = format_unix_time_hms(now_unix);

    // Кольцевая очистка старых автосохранений (оставляем не более autosave_max_versions, как в Blender)
    std::error_code ec;
    std::vector<std::filesystem::path> autosave_dirs;
    if (std::filesystem::is_directory(root, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (ec) {
                break;
            }
            if (entry.is_directory(ec) && !ec) {
                const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                if (name.starts_with("autosave_")) {
                    autosave_dirs.push_back(entry.path());
                }
            }
        }
    }
    std::sort(autosave_dirs.begin(), autosave_dirs.end(), std::greater<>());
    const std::size_t keep = static_cast<std::size_t>(std::clamp(autosave_max_versions, 1, 20));
    for (std::size_t i = keep; i < autosave_dirs.size(); ++i) {
        mmep::world::clear_autosave_snapshot(autosave_dirs[i]);
    }

    spdlog::info(
        "Автосохранение ({}): {} ч. + session.mmepbak за {} мс",
        mmep::io::path_to_utf8(snap_dir.filename()),
        chunks_saved,
        ms);
    if (!quiet) {
        log_status(
            StatusSeverity::Success,
            chunks_saved > 0
                ? ("Снимок автосохранения записан: " + std::to_string(chunks_saved) +
                   " ч. + состояние сессии (" + std::to_string(ms) + " мс)")
                : ("Снимок сессии записан (камера, выделение, настройки) за " + std::to_string(ms) + " мс"));
    }
}

void AppState::flush_emergency_autosave_on_exit() {
    cancel_and_join_map_worker();
    if (is_job_running()) {
        // Cancel and join any in-flight worker (streaming, 2D map, bulk edit, or export)
        // so unsaved edits across all open tabs can still be safely flushed to quit/!
        cancel_and_join_worker();
    }

    stash_active_doc();
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    for (auto& doc_ptr : open_docs) {
        auto& doc = *doc_ptr;
        if (!autosave_enabled ||
            doc.session == nullptr ||
            !doc.temp_workspace_dir.empty() ||
            doc.pending_autosave_recovery.has_value()) {
            continue;
        }
        if (!doc.session->is_read_only() && doc.session->has_active_transaction()) {
            doc.session->commit_transaction();
        }
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (root.empty()) {
            continue;
        }
        const std::size_t dirty =
            !doc.session->is_read_only()
                ? doc.session->dirty_chunk_count()
                : 0ULL;
        const bool should_save_session =
            (dirty > 0) || doc.session_modified || doc.world_border_modified || doc.autosave_view_dirty_;
        if (!should_save_session) {
            continue;
        }

        const auto quit_dir = root / "quit";
        std::size_t chunks_saved = 0;
        if (dirty > 0) {
            std::filesystem::path latest_auto;
            std::error_code pec;
            if (std::filesystem::is_directory(root, pec) && !pec) {
                for (const auto& entry : std::filesystem::directory_iterator(root, pec)) {
                    if (pec) break;
                    if (entry.is_directory(pec) && !pec) {
                        const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                        if (name.starts_with("autosave_") &&
                            (latest_auto.empty() || entry.path() > latest_auto)) {
                            latest_auto = entry.path();
                        }
                    }
                }
            }
            auto res = doc.session->write_autosave_snapshot(quit_dir, latest_auto);
            if (res) {
                chunks_saved = res.value();
            }
        }

        // Всегда сохраняем session.mmepbak (камера, выделение, фильтры, ресурсы), в т.ч. для Read-Only / dirty == 0
        const auto doc_snap = build_stashed_doc_mmep_snapshot(doc, *this);
        if (mmep::world::save_mmep_project_file(quit_dir / "session.mmepbak", doc_snap).ok()) {
            nlohmann::json meta = {
                {"world_name", doc.display_name},
                {"world_dir", mmep::io::path_to_utf8(doc.world_dir)},
                {"dimension_id", doc.session->dimension().id},
                {"saved_at_unix", now_unix},
                {"has_session_snapshot", true},
                {"chunk_count", chunks_saved},
            };
            const std::string dumped = meta.dump(2);
            const std::span<const std::uint8_t> raw(
                reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
            (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
            spdlog::info(
                "Quit-снимок при выходе ({}): {} чанков + session.mmepbak",
                doc.display_name,
                chunks_saved);
        }
    }
}

void AppState::restore_autosave_from_dir(const std::filesystem::path& snap_dir) {
    if (session == nullptr || snap_dir.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для восстановления.");
        return;
    }

    show_recovery_browser_modal = false;
    std::size_t restored_chunks = 0;
    bool restored_session = false;

    auto inspect = mmep::world::inspect_autosave_snapshot(snap_dir);
    const bool snapshot_has_chunks =
        (inspect && inspect.value().has_value() && !inspect.value()->chunks.empty());

    if (snapshot_has_chunks) {
        if (session->is_read_only()) {
            log_status(
                StatusSeverity::Warning,
                "Мир открыт в режиме Read-Only: чанки из автосохранения (" +
                    std::to_string(inspect.value()->chunks.size()) +
                    " ч.) НЕ восстановлены. Переоткройте мир без Read-Only, чтобы восстановить блоки.");
            return;
        }
        auto res = session->restore_autosave_snapshot(snap_dir);
        if (!res) {
            log_status(
                StatusSeverity::Error,
                "Не удалось восстановить автосохранение чанков: " + res.error().message);
            return;
        }
        restored_chunks = res.value();
        edit_layers.clear();
        clear_ram_mesh_cache();
    }

    const auto session_file = find_autosave_session_file(snap_dir);
    if (!session_file.empty()) {
        if (auto mres = mmep::world::load_mmep_project_file(session_file)) {
            apply_mmep_session_state(mres.value(), true, false);
            restored_session = true;
        }
    }

    if (restored_chunks == 0 && !restored_session) {
        log_status(StatusSeverity::Warning, "В выбранном автосохранении нет данных для восстановления.");
        return;
    }

    pending_autosave_recovery.reset();
    autosave_had_dirty_chunks = (session->dirty_chunk_count() > 0);
    last_autosaved_revision = session->edit_revision();
    last_autosaved_session_revision = session_state_revision;
    last_autosave_time = std::chrono::steady_clock::now();
    if (restored_chunks > 0) {
        log_status(
            StatusSeverity::Success,
            "Восстановлено из автосохранения: " + std::to_string(restored_chunks) +
                " чанков" + (restored_session ? " + состояние сессии" : "") +
                ". Нажмите «Сохранить» (Ctrl+S), чтобы записать их в мир.");
    } else {
        log_status(
            StatusSeverity::Success,
            "Восстановлено состояние сессии (камера, выделение, настройки) из автосохранения.");
    }

    if (!restored_session || (restored_chunks > 0 && !is_job_running())) {
        if (viewport_mode != ViewportMode::Map2D || has_loaded_3d_scene) {
            map_2d_dirty_needs_refresh = true;
            start_viewport_mesh_around_camera(false);
        } else if (!world_existing_chunks.empty()) {
            map_2d_dirty_needs_refresh = false;
            start_map_2d_job();
        }
    }
}

void AppState::recover_last_session() {
    refresh_recovery_versions();
    if (recovery_versions.empty()) {
        log_status(StatusSeverity::Info, "Для этого мира нет доступных автосохранений.");
        return;
    }
    restore_autosave_from_dir(recovery_versions.front().dir);
}

void AppState::restore_pending_autosave() {
    if (!pending_autosave_recovery.has_value()) {
        return;
    }
    restore_autosave_from_dir(pending_autosave_recovery->dir);
}

void AppState::discard_pending_autosave() {
    const auto root = current_autosave_world_root();
    if (!root.empty()) {
        mmep::world::clear_autosave_snapshot(root);
    }
    pending_autosave_recovery.reset();
    recovery_versions.clear();
    log_status(StatusSeverity::Info, "Снимки автосохранения для этого мира удалены.");
}

// ============================================================================
// Глобальный неблокирующий список автосохранений для всех карт
// ============================================================================

void AppState::refresh_global_autosaves() {
    global_autosaves.clear();
    const std::filesystem::path base =
        !settings.autosave_custom_dir.empty()
            ? mmep::io::path_from_utf8(settings.autosave_custom_dir)
            : resolve_autosave_root_dir();

    std::error_code ec;
    if (!std::filesystem::is_directory(base, ec) || ec) {
        return;
    }

    std::unordered_map<std::string, std::pair<std::string, std::filesystem::path>> key_lookup;
    auto register_known_world = [&](const std::string& name, const std::filesystem::path& wdir) {
        for (const char* dim : {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"}) {
            key_lookup[make_autosave_dir_key(wdir, dim)] = {name, wdir};
        }
    };
    for (const auto& rw : settings.recent_worlds) {
        register_known_world(rw.name, mmep::io::path_from_utf8(rw.path));
    }
    for (const auto& inst : local_instances) {
        for (const auto& w : inst.worlds) {
            register_known_world(w.name, w.path);
        }
    }

    for (const auto& entry : std::filesystem::directory_iterator(base, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_directory(ec) || ec) {
            continue;
        }
        const std::filesystem::path world_root = entry.path();
        const std::string dir_key = mmep::io::path_to_utf8(world_root.filename());

        std::vector<AutosaveVersionEntry> versions;
        auto try_inspect = [&](const std::filesystem::path& p, std::string kind) {
            AutosaveVersionEntry ve{};
            if (inspect_autosave_entry(p, {}, std::move(kind), ve)) {
                versions.push_back(std::move(ve));
            }
        };
        try_inspect(world_root, "Автосохранение");
        for (const auto& sub : std::filesystem::directory_iterator(world_root, ec)) {
            if (ec) {
                break;
            }
            if (!sub.is_directory(ec) || ec) {
                continue;
            }
            const std::string sname = mmep::io::path_to_utf8(sub.path().filename());
            if (sname == "quit") {
                try_inspect(sub.path(), "Последний сеанс");
            } else if (sname == "session_latest") {
                try_inspect(sub.path(), "Сессия");
            } else if (sname.starts_with("autosave_")) {
                try_inspect(sub.path(), "Автосохранение");
            }
        }
        if (versions.empty()) {
            continue;
        }
        std::sort(versions.begin(), versions.end(), [](const AutosaveVersionEntry& a, const AutosaveVersionEntry& b) {
            return a.info.saved_at_unix > b.info.saved_at_unix;
        });

        GlobalAutosaveEntry item{};
        item.root_dir = world_root;
        item.latest_snapshot_dir = versions.front().dir;
        item.kind_label = versions.front().kind_label;
        item.chunk_count = versions.front().info.chunks.size();
        item.version_count = versions.size();
        item.saved_at_unix = versions.front().info.saved_at_unix;
        item.has_session_snapshot = versions.front().has_session_snapshot;
        item.dimension_id = versions.front().info.dimension_id.empty()
            ? "minecraft:overworld"
            : versions.front().info.dimension_id;

        const auto meta_path = world_root / "world_meta.json";
        if (std::filesystem::is_regular_file(meta_path, ec) && !ec) {
            try {
                std::ifstream in(meta_path, std::ios::binary);
                auto j = nlohmann::json::parse(in, nullptr, false);
                if (j.is_object()) {
                    item.world_name = j.value("world_name", std::string{});
                    item.world_dir = mmep::io::path_from_utf8(j.value("world_dir", std::string{}));
                    if (j.contains("dimension_id") && j["dimension_id"].is_string()) {
                        item.dimension_id = j["dimension_id"].get<std::string>();
                    }
                }
            } catch (...) {
            }
        }
        if (item.world_dir.empty()) {
            if (auto it = key_lookup.find(dir_key); it != key_lookup.end()) {
                item.world_name = it->second.first;
                item.world_dir = it->second.second;
            } else {
                const auto us = dir_key.rfind('_');
                item.world_name = (us != std::string::npos && us > 0) ? dir_key.substr(0, us) : dir_key;
            }
        }
        if (item.world_name.empty() && !item.world_dir.empty()) {
            item.world_name = mmep::io::path_to_utf8(item.world_dir.filename());
        }
        global_autosaves.push_back(std::move(item));
    }

    std::sort(global_autosaves.begin(), global_autosaves.end(), [](const GlobalAutosaveEntry& a, const GlobalAutosaveEntry& b) {
        return a.saved_at_unix > b.saved_at_unix;
    });
}

void AppState::open_and_restore_global_autosave(std::size_t index) {
    if (index >= global_autosaves.size()) {
        return;
    }
    const GlobalAutosaveEntry item = global_autosaves[index];
    if (item.world_dir.empty()) {
        log_status(
            StatusSeverity::Warning,
            "Путь к миру для этого старого автосохранения неизвестен. Сначала откройте мир вручную.");
        return;
    }
    if (!open_world(item.world_dir, item.dimension_id)) {
        return;
    }
    restore_autosave_from_dir(item.latest_snapshot_dir);
}

void AppState::discard_global_autosave(std::size_t index) {
    if (index >= global_autosaves.size()) {
        return;
    }
    const auto root = global_autosaves[index].root_dir;
    mmep::world::clear_autosave_snapshot(root);
    refresh_global_autosaves();
    log_status(StatusSeverity::Info, "Автосохранение удалено.");
}

} // namespace mmep::desktop
