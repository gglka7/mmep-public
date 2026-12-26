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
        auto res = mmep::world::inspect_autosave_snapshot(dir);
        if (res && res.value().has_value()) {
            const auto& info = *res.value();
            if ((info.dimension_id.empty() || info.dimension_id == dim_id) && !info.chunks.empty()) {
                out.push_back(AutosaveVersionEntry{dir, std::move(kind_label), info});
            }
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
        is_job_running() ||
        session->is_read_only() ||
        pending_autosave_recovery.has_value()) {
        return;
    }

    const std::size_t dirty = session->dirty_chunk_count();
    const std::uint64_t rev = session->edit_revision();
    const auto now = std::chrono::steady_clock::now();
    if (dirty == 0) {
        autosave_had_dirty_chunks = false;
        last_autosaved_revision = rev;
        last_autosave_time = now;
        return;
    }
    // Как в Blender: если с прошлого снимка НЕ было новых правок — ничего лишнего на диск не пишем!
    if (rev == last_autosaved_revision) {
        last_autosave_time = now;
        return;
    }
    if (!autosave_had_dirty_chunks) {
        autosave_had_dirty_chunks = true;
        last_autosave_time = now;
        return;
    }

    if (session->has_active_transaction() || is_job_running() || viewport_brush_dragging) {
        return;
    }

    const auto elapsed_sec =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_autosave_time).count();
    if (elapsed_sec < autosave_interval_sec) {
        return;
    }

    // Тихое фоновое автосохранение без спама в строке состояния (как в Blender)
    run_manual_autosave_now(true);
}

void AppState::run_manual_autosave_now(bool quiet) {
    if (session == nullptr || session->is_read_only()) {
        return;
    }
    if (session->has_active_transaction() || is_job_running()) {
        if (!quiet) {
            log_status(StatusSeverity::Warning, "Невозможно выполнить автосохранение во время активной операции.");
        }
        return;
    }
    if (session->dirty_chunk_count() == 0) {
        last_autosave_time = std::chrono::steady_clock::now();
        last_autosaved_revision = session->edit_revision();
        if (!quiet) {
            log_status(StatusSeverity::Info, "Автосохранение не требуется: нет несохранённых правок.");
        }
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    if (autosave_write_directly_to_world && !session->is_safe_copy_mode()) {
        save_world_changes(false);
        last_autosave_time = std::chrono::steady_clock::now();
        last_autosave_label = format_unix_time_hms(now_unix) + " (в мир)";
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

    const std::filesystem::path snap_dir = root / ("autosave_" + std::to_string(now_unix));

    auto res = session->write_autosave_snapshot(snap_dir, prev_snap_dir);
    last_autosave_time = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        last_autosave_time - t0)
                        .count();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка автосохранения: " + res.error().message);
        return;
    }

    // Сохраняем метаданные мира рядом со снимком для списка автосейвов на Стартовом экране
    {
        nlohmann::json meta = {
            {"world_name", mmep::io::path_to_utf8(current_world_dir.filename())},
            {"world_dir", mmep::io::path_to_utf8(current_world_dir)},
            {"dimension_id", session->dimension().id},
        };
        const std::string dumped = meta.dump(2);
        const std::span<const std::uint8_t> raw(
            reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
        (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
    }

    last_autosaved_revision = session->edit_revision();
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
        "Автосохранение (Blender-версия {}): {} ч. за {} мс",
        mmep::io::path_to_utf8(snap_dir.filename()),
        res.value(),
        ms);
    if (!quiet) {
        log_status(
            StatusSeverity::Success,
            "Снимок автосохранения записан: " + std::to_string(res.value()) + " ч. (" +
                std::to_string(ms) + " мс)");
    }
}

void AppState::flush_emergency_autosave_on_exit() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }
    cancel_and_join_map_worker();
    if (is_job_running()) {
        return;
    }

    stash_active_doc();
    for (auto& doc_ptr : open_docs) {
        auto& doc = *doc_ptr;
        if (!autosave_enabled ||
            autosave_write_directly_to_world ||
            doc.session == nullptr ||
            doc.session->is_read_only() ||
            doc.pending_autosave_recovery.has_value()) {
            continue;
        }
        if (doc.session->has_active_transaction()) {
            doc.session->commit_transaction();
        }
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (root.empty()) {
            continue;
        }
        if (doc.session->dirty_chunk_count() > 0) {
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
            auto res = doc.session->write_autosave_snapshot(root / "quit", latest_auto);
            if (res) {
                nlohmann::json meta = {
                    {"world_name", doc.display_name},
                    {"world_dir", mmep::io::path_to_utf8(doc.world_dir)},
                    {"dimension_id", doc.session->dimension().id},
                };
                const std::string dumped = meta.dump(2);
                const std::span<const std::uint8_t> raw(
                    reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
                (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
                spdlog::info(
                    "Quit-снимок при выходе ({}): {} чанков",
                    doc.display_name,
                    res.value());
            }
        }
    }
}

void AppState::restore_autosave_from_dir(const std::filesystem::path& snap_dir) {
    if (session == nullptr || session->is_read_only() || snap_dir.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для восстановления.");
        return;
    }

    auto res = session->restore_autosave_snapshot(snap_dir);
    show_recovery_browser_modal = false;
    if (!res) {
        log_status(
            StatusSeverity::Error,
            "Не удалось восстановить автосохранение: " + res.error().message);
        return;
    }

    pending_autosave_recovery.reset();
    autosave_had_dirty_chunks = (session->dirty_chunk_count() > 0);
    last_autosaved_revision = session->edit_revision();
    last_autosave_time = std::chrono::steady_clock::now();
    log_status(
        StatusSeverity::Success,
        "Восстановлено из автосохранения: " + std::to_string(res.value()) +
            " чанков. Нажмите «Сохранить» (Ctrl+S), чтобы записать их в мир.");

    if (viewport_mode != ViewportMode::Map2D || has_loaded_3d_scene) {
        map_2d_dirty_needs_refresh = true;
        start_viewport_mesh_around_camera(false);
    } else if (!world_existing_chunks.empty()) {
        map_2d_dirty_needs_refresh = false;
        start_map_2d_job();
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
            auto r = mmep::world::inspect_autosave_snapshot(p);
            if (r && r.value().has_value() && !r.value()->chunks.empty()) {
                versions.push_back(AutosaveVersionEntry{p, std::move(kind), *r.value()});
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
            } else if (sname.starts_with("autosave_")) {
                try_inspect(sub.path(), "Автосохранение");
            }
        }
        if (versions.empty()) {
            continue;
        }
        std::sort(versions.begin(), versions.end(), [](const auto& a, const auto& b) {
            return a.info.saved_at_unix > b.info.saved_at_unix;
        });

        GlobalAutosaveEntry item{};
        item.root_dir = world_root;
        item.latest_snapshot_dir = versions.front().dir;
        item.kind_label = versions.front().kind_label;
        item.chunk_count = versions.front().info.chunks.size();
        item.version_count = versions.size();
        item.saved_at_unix = versions.front().info.saved_at_unix;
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

    std::sort(global_autosaves.begin(), global_autosaves.end(), [](const auto& a, const auto& b) {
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
