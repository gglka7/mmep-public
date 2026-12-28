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
#include "mmep/net/http_client.hpp"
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

std::string_view modrinth_category_slug(mmep::net::ModrinthProjectType type, int idx) noexcept {
    if (idx <= 0) {
        return {};
    }
    if (type == mmep::net::ModrinthProjectType::ResourcePack) {
        static constexpr std::string_view kRpCats[] = {
            "", "16x", "32x", "64x", "128x", "vanilla-like", "realistic", "simplistic", "modded", "gui", "tweaks"
        };
        if (idx < static_cast<int>(std::size(kRpCats))) {
            return kRpCats[idx];
        }
        return {};
    }
    static constexpr std::string_view kModCats[] = {
        "", "decoration", "technology", "worldgen", "magic", "storage", "library", "utility", "optimization"
    };
    if (idx < static_cast<int>(std::size(kModCats))) {
        return kModCats[idx];
    }
    return {};
}

} // namespace

bool AppState::is_modrinth_job_running() const {
    std::lock_guard lock(modrinth.mutex);
    return modrinth.running;
}

void AppState::join_modrinth_worker_if_needed() {
    bool can_join = false;
    {
        std::lock_guard lock(modrinth.mutex);
        can_join = (!modrinth.running || modrinth.worker_finished);
    }
    if (can_join && modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
        std::lock_guard lock(modrinth.mutex);
        modrinth.worker_finished = false;
    }
}

std::filesystem::path AppState::modrinth_cache_dir() const {
    if (const std::string custom = get_env_str("MMEP_CACHE_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom) / "modrinth";
    }
#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "modrinth";
    }
#else
    if (const std::string xdg = get_env_str("XDG_CACHE_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "modrinth";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".cache" / "mmep" / "modrinth";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-modrinth";
}

void AppState::start_modrinth_search() {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }

    mmep::net::ModrinthSearchQuery q;
    q.query = modrinth.query;
    q.project_type = modrinth.project_type;
    q.game_version = modrinth.game_version;
    q.loader = (modrinth.project_type == mmep::net::ModrinthProjectType::ResourcePack)
        ? std::string{}
        : std::string(loader_index_to_slug(modrinth.loader_idx));
    q.category = std::string(modrinth_category_slug(modrinth.project_type, modrinth.category_idx));
    q.sort = modrinth.sort;
    q.limit = 25;
    q.offset = modrinth.offset;

    const bool into_session = (session != nullptr && modrinth.mount_into_session);
    const std::uint64_t snap_doc_id =
        (into_session && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;
    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = into_session;
        modrinth.target_doc_id = snap_doc_id;
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Поиск в Modrinth API v2...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    modrinth_worker_thread_ = std::thread([this, q]() {
        auto res = mmep::net::search_modrinth(q);
        bool fell_back_no_ver = false;
        if (res.ok() && res.value().hits.empty() && !q.game_version.empty() && !q.query.empty() && q.offset == 0) {
            mmep::net::ModrinthSearchQuery q_any = q;
            q_any.game_version.clear();
            auto fb = mmep::net::search_modrinth(q_any);
            if (fb.ok() && !fb.value().hits.empty()) {
                res = std::move(fb);
                fell_back_no_ver = true;
            }
        }
        {
            std::lock_guard lock(modrinth.mutex);
            if (!res) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка поиска Modrinth: " + res.error().message;
            } else {
                const std::size_t shown = res.value().hits.size();
                const std::uint32_t total = res.value().total_hits;
                modrinth.ready_search = std::move(res.value());
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Modrinth: найдено " + std::to_string(total) +
                    " (показано " + std::to_string(shown) + ")" +
                    (fell_back_no_ver ? " — показаны для всех версий MC" : "");
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_modrinth_fetch_versions(int hit_index) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }
    if (hit_index < 0 || hit_index >= static_cast<int>(modrinth.hits.size())) {
        return;
    }

    const auto& hit = modrinth.hits[static_cast<std::size_t>(hit_index)];
    const std::string project_id = hit.project_id.empty() ? hit.slug : hit.project_id;
    const std::string title = hit.title;
    const std::string game_ver = modrinth.game_version;
    const std::string loader =
        (hit.project_type == "resourcepack" ||
         modrinth.project_type == mmep::net::ModrinthProjectType::ResourcePack)
            ? std::string{}
            : std::string(loader_index_to_slug(modrinth.loader_idx));

    const bool into_session = (session != nullptr && modrinth.mount_into_session);
    const std::uint64_t snap_doc_id =
        (into_session && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;
    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = into_session;
        modrinth.target_doc_id = snap_doc_id;
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Загрузка версий " + title + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    modrinth_worker_thread_ = std::thread([this, project_id, title, game_ver, loader]() {
        auto res = mmep::net::fetch_modrinth_versions(project_id, game_ver, loader);
        bool fell_back_all_mc = false;
        if (res.ok() && res.value().empty() && !game_ver.empty()) {
            auto fallback = mmep::net::fetch_modrinth_versions(project_id, {}, loader);
            if (fallback.ok() && !fallback.value().empty()) {
                res = std::move(fallback);
                fell_back_all_mc = true;
            }
        }
        {
            std::lock_guard lock(modrinth.mutex);
            if (!res) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message =
                    "Ошибка получения версий " + title + ": " + res.error().message;
            } else {
                const std::size_t cnt = res.value().size();
                modrinth.ready_versions = std::make_pair(project_id, std::move(res.value()));
                modrinth.completion_severity = StatusSeverity::Info;
                modrinth.completion_message =
                    "Modrinth (" + title + "): доступно версий — " + std::to_string(cnt) +
                    (fell_back_all_mc ? " (для " + game_ver + " нет точного совпадения, показаны все версии MC)" : "");
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_modrinth_download_and_mount(int version_index) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }
    if (version_index < 0 || version_index >= static_cast<int>(modrinth.versions.size())) {
        return;
    }

    const auto& ver = modrinth.versions[static_cast<std::size_t>(version_index)];
    const auto* file_ptr = ver.primary_file();
    if (file_ptr == nullptr) {
        log_status(StatusSeverity::Warning, "У выбранной версии Modrinth нет файла для загрузки.");
        return;
    }

    const mmep::net::ModrinthVersion ver_copy = ver;
    const mmep::net::ModrinthVersionFile file = *file_ptr;
    const std::string ver_label = ver.version_number.empty() ? ver.name : ver.version_number;
    std::string proj_type = "mod";
    std::string proj_slug = ver.project_id;
    if (modrinth.selected_hit_idx >= 0 &&
        modrinth.selected_hit_idx < static_cast<int>(modrinth.hits.size())) {
        const auto& hit = modrinth.hits[static_cast<std::size_t>(modrinth.selected_hit_idx)];
        if (!hit.project_type.empty()) {
            proj_type = hit.project_type;
        }
        if (!hit.slug.empty()) {
            proj_slug = hit.slug;
        }
    }

    const bool fetch_deps = modrinth.download_required_deps && (proj_type == "mod");
    const std::string dep_game_ver = !modrinth.game_version.empty()
        ? modrinth.game_version
        : (!ver.game_versions.empty() ? ver.game_versions.front() : std::string{});
    const std::string dep_loader = (modrinth.loader_idx > 0)
        ? std::string(loader_index_to_slug(modrinth.loader_idx))
        : (!ver.loaders.empty() ? ver.loaders.front() : std::string{});
    const std::filesystem::path cache_root = modrinth_cache_dir();
    const bool snap_mount_session = (modrinth.mount_into_session && session != nullptr);
    const std::uint64_t snap_doc_id =
        (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = snap_mount_session;
        modrinth.target_doc_id = snap_doc_id;
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Скачивание " + file.filename + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = file.size;
    }

    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    modrinth_worker_thread_ = std::thread([this, ver_copy, file, ver_label, proj_type, proj_slug,
                                           fetch_deps, dep_game_ver, dep_loader, cache_root]() {
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.progress_now = now;
            modrinth.progress_total = total;
        };

        const std::string lower_name = to_lower_ascii(file.filename);
        const bool is_mrpack = (proj_type == "modpack") || lower_name.ends_with(".mrpack");
        const std::filesystem::path sub_dir =
            is_mrpack ? (cache_root / "mrpacks")
                      : (proj_type == "resourcepack" ? (cache_root / "resourcepacks")
                                                     : (cache_root / "mods"));

        bool was_cached = false;
        auto dl = mmep::net::download_modrinth_file(file, sub_dir, &was_cached, on_progress);
        if (!dl) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.completion_severity = StatusSeverity::Error;
            modrinth.completion_message = "Ошибка загрузки Modrinth: " + dl.error().message;
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
            wake_ui_loop();
            return;
        }

        if (is_mrpack) {
            auto sanitize_dir_token = [](std::string_view raw, std::string_view fallback) -> std::string {
                std::string out;
                out.reserve(std::min<std::size_t>(raw.size(), 64));
                for (unsigned char c : raw) {
                    if (out.size() >= 64) break;
                    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
                    out.push_back(ok ? static_cast<char>(c) : '_');
                }
                while (!out.empty() && (out.front() == '.' || out.front() == '-')) {
                    out.erase(out.begin());
                }
                while (out.find("..") != std::string::npos) {
                    out.replace(out.find(".."), 2, "_");
                }
                return out.empty() ? std::string(fallback) : out;
            };
            const std::filesystem::path packs_root = cache_root / "packs";
            const std::string safe_pack_folder =
                sanitize_dir_token(proj_slug, "modpack") + "-" + sanitize_dir_token(ver_label, "ver");
            const std::filesystem::path pack_dir = packs_root / mmep::io::path_from_utf8(safe_pack_folder);
            std::error_code p_ec;
            const auto packs_canon = std::filesystem::weakly_canonical(packs_root, p_ec);
            const auto dir_canon = std::filesystem::weakly_canonical(pack_dir, p_ec);
            const auto rel_p = std::filesystem::relative(dir_canon, packs_canon, p_ec);
            if (p_ec || rel_p.empty() || rel_p.is_absolute() || rel_p == "." ||
                mmep::io::path_to_utf8(*rel_p.begin()) == "..") {
                std::lock_guard lock(modrinth.mutex);
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Отклонён небезопасный каталог установки .mrpack.";
                modrinth.has_completion_notice = true;
                modrinth.running = false;
                modrinth.worker_finished = true;
                modrinth.stage.clear();
                wake_ui_loop();
                return;
            }
            auto on_status = [this](std::string_view st) {
                std::lock_guard lock(modrinth.mutex);
                modrinth.stage = std::string(st);
            };
            auto inst = mmep::net::install_mrpack_archive(dl.value(), pack_dir, on_status, on_progress);
            std::lock_guard lock(modrinth.mutex);
            if (!inst) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка установки .mrpack: " + inst.error().message;
            } else {
                const auto& r = inst.value();
                modrinth.ready_mount_mods = r.mod_jars;
                modrinth.ready_mount_resource_packs = r.resource_packs;
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Модпак " + r.index.name + " установлен: модов " +
                    std::to_string(r.mod_jars.size()) + ", ресурспаков " +
                    std::to_string(r.resource_packs.size());
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
            wake_ui_loop();
            return;
        }

        // Prism-style automatic resolution & download of required Modrinth dependencies (depth <= 2)
        std::vector<std::filesystem::path> dep_paths;
        std::size_t dep_failed = 0;
        if (fetch_deps && !ver_copy.dependencies.empty()) {
            std::set<std::string> visited_projects;
            std::set<std::string> visited_versions;
            if (!ver_copy.project_id.empty()) visited_projects.insert(ver_copy.project_id);
            if (!ver_copy.id.empty()) visited_versions.insert(ver_copy.id);

            struct DepTask {
                mmep::net::ModrinthDependency dep;
                int depth = 1;
            };
            std::vector<DepTask> queue;
            for (const auto& d : ver_copy.dependencies) {
                if (d.dependency_type == "required") {
                    queue.push_back({d, 1});
                }
            }

            constexpr std::size_t kMaxDeps = 16;
            for (std::size_t qi = 0; qi < queue.size() && dep_paths.size() < kMaxDeps; ++qi) {
                const DepTask task = queue[qi];
                if (!task.dep.project_id.empty() && visited_projects.contains(task.dep.project_id)) {
                    continue;
                }
                if (!task.dep.version_id.empty() && visited_versions.contains(task.dep.version_id)) {
                    continue;
                }
                if (!task.dep.project_id.empty()) visited_projects.insert(task.dep.project_id);
                if (!task.dep.version_id.empty()) visited_versions.insert(task.dep.version_id);

                {
                    std::lock_guard lock(modrinth.mutex);
                    modrinth.stage = "Зависимость [" + std::to_string(dep_paths.size() + 1) + "] " +
                        (task.dep.project_id.empty() ? task.dep.version_id : task.dep.project_id) + "...";
                    modrinth.progress_now = 0;
                    modrinth.progress_total = 0;
                }

                std::optional<mmep::net::ModrinthVersion> resolved_ver;
                if (!task.dep.version_id.empty()) {
                    if (auto r = mmep::net::fetch_modrinth_version_by_id(task.dep.version_id); r.ok()) {
                        resolved_ver = std::move(r.value());
                    }
                }
                if (!resolved_ver.has_value() && !task.dep.project_id.empty()) {
                    auto list = mmep::net::fetch_modrinth_versions(task.dep.project_id, dep_game_ver, dep_loader);
                    if (list.ok() && list.value().empty() && !dep_game_ver.empty()) {
                        list = mmep::net::fetch_modrinth_versions(task.dep.project_id, {}, dep_loader);
                    }
                    if (list.ok() && list.value().empty() && !dep_loader.empty()) {
                        list = mmep::net::fetch_modrinth_versions(task.dep.project_id, dep_game_ver, {});
                    }
                    if (list.ok() && !list.value().empty()) {
                        const auto& vs = list.value();
                        const mmep::net::ModrinthVersion* pick = &vs.front();
                        for (const auto& cand : vs) {
                            if (cand.version_type == "release") {
                                pick = &cand;
                                break;
                            }
                        }
                        resolved_ver = *pick;
                    }
                }

                if (!resolved_ver.has_value()) {
                    ++dep_failed;
                    continue;
                }
                if (!resolved_ver->project_id.empty()) visited_projects.insert(resolved_ver->project_id);
                if (!resolved_ver->id.empty()) visited_versions.insert(resolved_ver->id);

                const auto* df = resolved_ver->primary_file();
                if (df == nullptr) {
                    ++dep_failed;
                    continue;
                }
                {
                    std::lock_guard lock(modrinth.mutex);
                    modrinth.stage = "Зависимость: " + df->filename + "...";
                    modrinth.progress_now = 0;
                    modrinth.progress_total = df->size;
                }
                bool dep_cached = false;
                auto dep_dl = mmep::net::download_modrinth_file(*df, cache_root / "mods", &dep_cached, on_progress);
                if (!dep_dl) {
                    ++dep_failed;
                    continue;
                }
                dep_paths.push_back(std::move(dep_dl.value()));

                if (task.depth < 2) {
                    for (const auto& sub : resolved_ver->dependencies) {
                        if (sub.dependency_type == "required") {
                            queue.push_back({sub, task.depth + 1});
                        }
                    }
                }
            }
        }

        {
            std::lock_guard lock(modrinth.mutex);
            if (proj_type == "resourcepack") {
                modrinth.ready_mount_resource_packs.push_back(dl.value());
            } else {
                modrinth.ready_mount_mods.push_back(dl.value());
                for (auto& dp : dep_paths) {
                    modrinth.ready_mount_mods.push_back(std::move(dp));
                }
            }
            modrinth.completion_severity = (dep_failed > 0) ? StatusSeverity::Warning : StatusSeverity::Success;
            std::string msg =
                std::string(was_cached ? "Подключено из кэша: " : "Скачано и подключено: ") +
                file.filename;
            if (!dep_paths.empty()) {
                msg += " (+" + std::to_string(dep_paths.size()) + " завис.)";
            }
            if (dep_failed > 0) {
                msg += " [не удалось скачать завис.: " + std::to_string(dep_failed) + "]";
            }
            modrinth.completion_message = std::move(msg);
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_modrinth_batch_download_missing(std::vector<std::string> mod_namespaces) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей операции Modrinth.");
        return;
    }
    if (mod_namespaces.empty()) {
        return;
    }

    const std::string game_ver = (session != nullptr)
        ? infer_world_mc_version_id()
        : modrinth.game_version;
    // Do NOT leak unrelated Modrinth catalog loader filter into per-world missing-mod recovery;
    // infer loader from the owning local instance when available, otherwise search all loaders.
    std::string loader;
    if (session != nullptr && !current_world_dir.empty()) {
        auto norm_path_key = [](const std::filesystem::path& p) {
            std::error_code ec;
            auto canon = std::filesystem::weakly_canonical(p, ec);
            std::string s = mmep::io::path_to_utf8(ec ? p.lexically_normal() : canon);
            while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
#ifdef _WIN32
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
#endif
            return s;
        };
        const std::string wkey = norm_path_key(current_world_dir);
        for (const auto& inst : local_instances) {
            for (const auto& w : inst.worlds) {
                if (norm_path_key(w.path) == wkey) {
                    if (inst.mod_loader.has_value() && !inst.mod_loader->empty()) {
                        loader = *inst.mod_loader;
                        std::transform(loader.begin(), loader.end(), loader.begin(), [](unsigned char c) {
                            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
                        });
                    }
                    break;
                }
            }
            if (!loader.empty()) break;
        }
    } else {
        loader = std::string(loader_index_to_slug(modrinth.loader_idx));
    }
    const std::filesystem::path cache_root = modrinth_cache_dir();
    modrinth.mount_into_session = (session != nullptr);
    const std::uint64_t snap_doc_id =
        (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = (session != nullptr);
        modrinth.target_doc_id = snap_doc_id;
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Пакетный поиск Modrinth (0/" + std::to_string(mod_namespaces.size()) + ")...";
        modrinth.progress_now = 0;
        modrinth.progress_total = mod_namespaces.size();
    }

    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    modrinth_worker_thread_ = std::thread([this, namespaces = std::move(mod_namespaces), game_ver, loader, cache_root]() {
        auto normalize_slug = [](std::string_view s) {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s) {
                if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                    out.push_back(static_cast<char>(c));
                } else if (c >= 'A' && c <= 'Z') {
                    out.push_back(static_cast<char>(c - 'A' + 'a'));
                }
            }
            return out;
        };

        std::vector<std::filesystem::path> downloaded_mods;
        std::size_t matched_count = 0;
        std::size_t skipped_ambiguous = 0;
        std::size_t failed_count = 0;

        for (std::size_t idx = 0; idx < namespaces.size(); ++idx) {
            if (mmep::net::is_global_http_cancelled()) {
                break;
            }
            const std::string& ns = namespaces[idx];
            const std::string ns_norm = normalize_slug(ns);
            {
                std::lock_guard lock(modrinth.mutex);
                modrinth.stage = "Modrinth [" + std::to_string(idx + 1) + "/" +
                    std::to_string(namespaces.size()) + "]: поиск " + ns + "...";
                modrinth.progress_now = idx;
                modrinth.progress_total = namespaces.size();
            }

            mmep::net::ModrinthSearchQuery q{};
            q.query = ns;
            std::replace(q.query.begin(), q.query.end(), '_', ' ');
            q.project_type = mmep::net::ModrinthProjectType::Mod;
            q.game_version = game_ver;
            q.loader = loader;
            q.limit = 8;

            auto find_confident = [&](const mmep::net::ModrinthSearchResult& sr)
                -> const mmep::net::ModrinthProjectHit* {
                for (const auto& h : sr.hits) {
                    if (normalize_slug(h.slug) == ns_norm || normalize_slug(h.title) == ns_norm) {
                        return &h;
                    }
                }
                return nullptr;
            };

            auto sres = mmep::net::search_modrinth(q);
            const mmep::net::ModrinthProjectHit* confident_hit =
                (sres && !sres.value().hits.empty()) ? find_confident(sres.value()) : nullptr;
            if (confident_hit == nullptr && !game_ver.empty()) {
                q.game_version.clear();
                sres = mmep::net::search_modrinth(q);
                confident_hit = (sres && !sres.value().hits.empty()) ? find_confident(sres.value()) : nullptr;
            }
            if (confident_hit == nullptr && !loader.empty()) {
                q.loader.clear();
                sres = mmep::net::search_modrinth(q);
                confident_hit = (sres && !sres.value().hits.empty()) ? find_confident(sres.value()) : nullptr;
            }
            if (!sres || sres.value().hits.empty()) {
                ++failed_count;
                continue;
            }
            if (confident_hit == nullptr) {
                ++skipped_ambiguous;
                continue;
            }

            const std::string pid = confident_hit->project_id.empty() ? confident_hit->slug : confident_hit->project_id;
            auto vres = mmep::net::fetch_modrinth_versions(pid, game_ver, loader);
            if ((!vres || vres.value().empty()) && !game_ver.empty()) {
                vres = mmep::net::fetch_modrinth_versions(pid, {}, loader);
            }
            if ((!vres || vres.value().empty()) && !loader.empty()) {
                vres = mmep::net::fetch_modrinth_versions(pid, game_ver, {});
            }
            if ((!vres || vres.value().empty()) && !game_ver.empty() && !loader.empty()) {
                vres = mmep::net::fetch_modrinth_versions(pid, {}, {});
            }
            if (!vres || vres.value().empty()) {
                ++failed_count;
                continue;
            }
            const mmep::net::ModrinthVersion* pick = &vres.value().front();
            for (const auto& cand : vres.value()) {
                if (cand.version_type == "release") {
                    pick = &cand;
                    break;
                }
            }
            const auto* f = pick->primary_file();
            if (f == nullptr) {
                ++failed_count;
                continue;
            }
            {
                std::lock_guard lock(modrinth.mutex);
                modrinth.stage = "Modrinth [" + std::to_string(idx + 1) + "/" +
                    std::to_string(namespaces.size()) + "]: загрузка " + f->filename + "...";
            }
            bool was_cached = false;
            auto dl = mmep::net::download_modrinth_file(*f, cache_root / "mods", &was_cached);
            if (!dl) {
                ++failed_count;
                continue;
            }
            downloaded_mods.push_back(std::move(dl.value()));
            ++matched_count;
        }

        {
            std::lock_guard lock(modrinth.mutex);
            for (auto& p : downloaded_mods) {
                modrinth.ready_mount_mods.push_back(std::move(p));
            }
            std::ostringstream oss;
            oss << "Пакетная загрузка Modrinth: подключено " << matched_count << " из " << namespaces.size();
            if (skipped_ambiguous > 0) {
                oss << " (пропущено сомнительных совпадений: " << skipped_ambiguous << ")";
            }
            if (failed_count > 0) {
                oss << " (не найдено/ошибок: " << failed_count << ")";
            }
            modrinth.completion_severity = (matched_count > 0)
                ? ((skipped_ambiguous > 0 || failed_count > 0) ? StatusSeverity::Warning : StatusSeverity::Success)
                : StatusSeverity::Warning;
            modrinth.completion_message = oss.str();
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

bool AppState::is_player_lookup_running() const {
    std::lock_guard lock(player_lookup.mutex);
    return player_lookup.running;
}

void AppState::join_player_lookup_worker_if_needed() {
    bool can_join = false;
    {
        std::lock_guard lock(player_lookup.mutex);
        can_join = (!player_lookup.running || player_lookup.worker_finished);
    }
    if (can_join && player_lookup_worker_thread_.joinable()) {
        player_lookup_worker_thread_.join();
        std::lock_guard lock(player_lookup.mutex);
        player_lookup.worker_finished = false;
    }
}

void AppState::cancel_and_join_player_lookup_worker() {
    player_lookup.cancel_requested.store(true, std::memory_order_relaxed);
    if (player_lookup_worker_thread_.joinable()) {
        player_lookup_worker_thread_.join();
    }
    std::lock_guard lock(player_lookup.mutex);
    player_lookup.running = false;
    player_lookup.worker_finished = false;
    player_lookup.stage.clear();
    player_lookup.ready_scanned_players.reset();
    player_lookup.ready_resolved_names.clear();
    player_lookup.has_completion_notice = false;
    player_lookup.cancel_requested.store(false, std::memory_order_relaxed);
}

void AppState::join_modrinth_icon_worker_if_needed() {
    bool finished = false;
    {
        std::lock_guard lock(modrinth.icon_mutex);
        finished = modrinth.icon_worker_finished;
    }
    if (finished && modrinth_icon_worker_thread_.joinable()) {
        modrinth_icon_worker_thread_.join();
        bool has_pending = false;
        {
            std::lock_guard lock(modrinth.icon_mutex);
            modrinth.icon_worker_finished = false;
            has_pending = !modrinth.icon_queue.empty();
        }
        if (has_pending) {
            spawn_modrinth_icon_worker_if_needed();
        }
    }
}

void AppState::spawn_modrinth_icon_worker_if_needed() {
    bool need_spawn = false;
    {
        std::lock_guard lock(modrinth.icon_mutex);
        if (!modrinth.icon_queue.empty() && !modrinth.icon_worker_running && !modrinth_icon_worker_thread_.joinable()) {
            modrinth.icon_worker_running = true;
            modrinth.icon_worker_finished = false;
            modrinth.icon_cancel_requested.store(false, std::memory_order_relaxed);
            need_spawn = true;
        }
    }
    if (!need_spawn) {
        return;
    }
    modrinth_icon_worker_thread_ = std::thread([this]() {
        mmep::net::HttpOptions opts{};
        opts.user_agent = "MMEP/0.0.1 (+https://github.com/gglka7/mmep-public)";
        opts.timeout_seconds = 8;
        opts.connect_timeout_seconds = 5;
        opts.cancel_flag = &modrinth.icon_cancel_requested;
        opts.allowed_hosts = {
            "cdn.modrinth.com",
            "cdn-raw.modrinth.com",
            "api.modrinth.com",
            "raw.githubusercontent.com",
            "avatars.githubusercontent.com",
            "github.com",
        };

        while (true) {
            std::string url;
            {
                std::lock_guard lock(modrinth.icon_mutex);
                if (mmep::net::is_global_http_cancelled() ||
                    modrinth.icon_cancel_requested.load(std::memory_order_relaxed) ||
                    modrinth.icon_queue.empty()) {
                    modrinth.icon_worker_running = false;
                    modrinth.icon_worker_finished = true;
                    break;
                }
                url = std::move(modrinth.icon_queue.front());
                modrinth.icon_queue.pop_front();
            }

            std::vector<std::uint8_t> bytes;
            if (auto r = mmep::net::http_get_response(url, opts, 1024ULL * 1024ULL);
                r.ok() && r.value().status_code == 200 && !r.value().body.empty()) {
                bytes.assign(r.value().body.begin(), r.value().body.end());
            }
            {
                std::lock_guard lock(modrinth.icon_mutex);
                modrinth.ready_icons.emplace_back(std::move(url), std::move(bytes));
            }
            wake_ui_loop();
        }
        wake_ui_loop();
    });
}

void AppState::queue_modrinth_icon_downloads(const std::vector<std::string>& urls) {
    join_modrinth_icon_worker_if_needed();
    bool added = false;
    static constexpr std::string_view kAllowedIconHosts[] = {
        "cdn.modrinth.com",
        "cdn-raw.modrinth.com",
        "api.modrinth.com",
        "raw.githubusercontent.com",
        "avatars.githubusercontent.com",
        "github.com",
    };
    {
        std::lock_guard lock(modrinth.icon_mutex);
        for (const auto& url : urls) {
            if (url.empty() || !mmep::net::is_url_host_allowed(url, kAllowedIconHosts)) {
                continue;
            }
            if (thumbnails.has_remote_icon_entry(url) || modrinth.icon_requested.contains(url)) {
                continue;
            }
            if (modrinth.icon_requested.size() > 512) {
                modrinth.icon_requested.clear();
            }
            modrinth.icon_requested.insert(url);
            modrinth.icon_queue.push_back(url);
            added = true;
        }
    }
    if (added) {
        spawn_modrinth_icon_worker_if_needed();
    }
}

void AppState::start_resolve_player_names_online() {
    join_player_lookup_worker_if_needed();
    if (is_player_lookup_running()) {
        log_status(StatusSeverity::Info, "Поиск ников игроков уже выполняется в фоне.");
        return;
    }
    std::vector<std::string> uuids_online;
    for (const auto& p : world_players) {
        if (!p.name_resolved &&
            p.is_online_license() &&
            !p.is_offline_pirate() &&
            !p.is_bedrock_floodgate() &&
            !p.uuid.empty()) {
            uuids_online.push_back(p.uuid);
        }
    }
    if (uuids_online.empty()) {
        log_status(
            StatusSeverity::Info,
            "Нет неразрешённых лицензионных UUID (пиратские/offline v3 и Bedrock определяются локально).");
        return;
    }

    const std::filesystem::path cache_file = modrinth_cache_dir().parent_path() / "player_names_cache.json";
    const std::uint64_t gen = active_world_gen_.load(std::memory_order_relaxed);

    {
        std::lock_guard lock(player_lookup.mutex);
        player_lookup.running = true;
        player_lookup.worker_finished = false;
        player_lookup.cancel_requested.store(false, std::memory_order_relaxed);
        player_lookup.world_gen = gen;
        player_lookup.stage = "Mojang API (0/" + std::to_string(uuids_online.size()) + ")...";
        player_lookup.progress_now = 0;
        player_lookup.progress_total = uuids_online.size();
        player_lookup.ready_resolved_names.clear();
    }

    if (player_lookup_worker_thread_.joinable()) {
        player_lookup_worker_thread_.join();
    }
    player_lookup_worker_thread_ = std::thread([this, uuids = std::move(uuids_online), cache_file, gen]() {
        try {
        auto norm_uuid = [](std::string_view s) {
            std::string out;
            out.reserve(32);
            for (unsigned char c : s) {
                if (c != '-' && c != ' ') out.push_back(static_cast<char>(std::tolower(c)));
            }
            return out;
        };
        auto is_strict_hex_uuid32 = [](std::string_view s) noexcept {
            if (s.size() != 32) return false;
            for (unsigned char c : s) {
                const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                if (!hex) return false;
            }
            return true;
        };

        const std::int64_t now_unix = static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        constexpr std::int64_t kPosTtlSec = 14LL * 86400LL;
        constexpr std::int64_t kNegTtlSec = 86400LL;

        nlohmann::json disk_cache = nlohmann::json::object();
        {
            std::ifstream cin(cache_file, std::ios::binary);
            if (cin) {
                auto parsed = nlohmann::json::parse(cin, nullptr, false);
                if (parsed.is_object()) disk_cache = std::move(parsed);
            }
        }

        std::unordered_map<std::string, std::string> resolved;
        bool cache_dirty = false;
        std::size_t via_mojang = 0;
        std::size_t via_playerdb_fallback = 0;
        bool mojang_rate_limited = false;

        mmep::net::HttpOptions mj_opts{};
        mj_opts.user_agent = "MMEP/0.0.1 (+https://github.com/gglka7/mmep-public)";
        mj_opts.timeout_seconds = 10;
        mj_opts.connect_timeout_seconds = 6;
        mj_opts.force_ipv4 = true; // Avoids IPv6 stall against sessionserver.mojang.com (PrismLauncher#4050)
        mj_opts.cancel_flag = &player_lookup.cancel_requested;

        mmep::net::HttpOptions fb_opts = mj_opts;
        fb_opts.force_ipv4 = false;

        for (std::size_t i = 0; i < uuids.size(); ++i) {
            if (mmep::net::is_global_http_cancelled() ||
                player_lookup.cancel_requested.load(std::memory_order_relaxed) ||
                gen != active_world_gen_.load(std::memory_order_relaxed)) {
                break;
            }
            const std::string key = norm_uuid(uuids[i]);
            if (!is_strict_hex_uuid32(key)) continue;

            if (disk_cache.contains(key) && disk_cache[key].is_object()) {
                const auto& ce = disk_cache[key];
                const std::int64_t ts =
                    (ce.contains("ts") && ce["ts"].is_number_integer()) ? ce["ts"].get<std::int64_t>() : 0;
                const std::string nm =
                    (ce.contains("name") && ce["name"].is_string()) ? ce["name"].get<std::string>() : std::string{};
                const std::int64_t ttl = nm.empty() ? kNegTtlSec : kPosTtlSec;
                if (now_unix - ts < ttl) {
                    if (!nm.empty()) {
                        resolved[key] = nm;
                    }
                    continue;
                }
            }

            {
                std::lock_guard lock(player_lookup.mutex);
                player_lookup.stage = (mojang_rate_limited ? "PlayerDB запаска [" : "Mojang API [") +
                    std::to_string(i + 1) + "/" + std::to_string(uuids.size()) + "]...";
                player_lookup.progress_now = i;
                player_lookup.progress_total = uuids.size();
            }

            std::string found_name;
            bool definitive_not_found = false;
            bool need_fallback = mojang_rate_limited;

            // 1. PRIMARY: Официальный Mojang Sessionserver API
            if (!mojang_rate_limited) {
                auto r = mmep::net::http_get_response(
                    "https://sessionserver.mojang.com/session/minecraft/profile/" + key,
                    mj_opts,
                    256ULL * 1024ULL);
                if (r.ok()) {
                    const long code = r.value().status_code;
                    if (code == 200) {
                        auto j = nlohmann::json::parse(r.value().body, nullptr, false);
                        if (j.is_object() && j.contains("name") && j["name"].is_string()) {
                            found_name = j["name"].get<std::string>();
                            if (!found_name.empty()) {
                                ++via_mojang;
                            }
                        }
                    } else if (code == 204 || code == 404) {
                        // Официальный ответ Mojang «профиль не существует»
                        definitive_not_found = true;
                    } else if (code == 429) {
                        // Rate-limit Mojang -> переключаемся на запасной PlayerDB и НЕ травим negative-кэш
                        mojang_rate_limited = true;
                        need_fallback = true;
                    } else {
                        need_fallback = true;
                    }
                } else {
                    need_fallback = true;
                }
            }

            // 2. FALLBACK (запаска): PlayerDB ТОЛЬКО если Mojang недоступен / 429 / ошибка сети
            if (found_name.empty() && !definitive_not_found && need_fallback &&
                !mmep::net::is_global_http_cancelled() &&
                !player_lookup.cancel_requested.load(std::memory_order_relaxed)) {
                auto r = mmep::net::http_get_response(
                    "https://playerdb.co/api/player/minecraft/" + key,
                    fb_opts,
                    256ULL * 1024ULL);
                if (r.ok()) {
                    const long code = r.value().status_code;
                    if (code == 200) {
                        auto j = nlohmann::json::parse(r.value().body, nullptr, false);
                        const bool ok_flag = j.is_object() && j.contains("success") &&
                                             j["success"].is_boolean() && j["success"].get<bool>();
                        if (ok_flag &&
                            j.contains("data") && j["data"].is_object() &&
                            j["data"].contains("player") && j["data"]["player"].is_object() &&
                            j["data"]["player"].contains("username") &&
                            j["data"]["player"]["username"].is_string()) {
                            found_name = j["data"]["player"]["username"].get<std::string>();
                            if (!found_name.empty()) {
                                ++via_playerdb_fallback;
                            }
                        } else if (j.is_object() && j.contains("error") && j["error"].is_boolean() &&
                                   j["error"].get<bool>() && j.contains("code") && j["code"].is_string() &&
                                   j["code"].get<std::string>() == "minecraft.invalid_username") {
                            definitive_not_found = true;
                        }
                    } else if (code == 404) {
                        definitive_not_found = true;
                    }
                }
            }

            // Кэшируем положительный результат на 14 дней, а отрицательный — ТОЛЬКО при явном 204/404!
            // Временные сетевые сбои и 429 НИКОГДА не записываются в 24ч negative-кэш.
            if (!found_name.empty()) {
                disk_cache[key] = nlohmann::json{{"name", found_name}, {"ts", now_unix}};
                cache_dirty = true;
                resolved[key] = found_name;
            } else if (definitive_not_found) {
                disk_cache[key] = nlohmann::json{{"name", ""}, {"ts", now_unix}};
                cache_dirty = true;
            }
        }

        if (cache_dirty) {
            const std::string dumped = disk_cache.dump(2);
            const std::span<const std::uint8_t> raw(
                reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
            (void)mmep::io::write_file_atomic_durable(cache_file, raw);
        }

        {
            std::lock_guard lock(player_lookup.mutex);
            const bool still_valid =
                !player_lookup.cancel_requested.load(std::memory_order_relaxed) &&
                gen == active_world_gen_.load(std::memory_order_relaxed);
            if (still_valid) {
                const std::size_t n_found = resolved.size();
                player_lookup.world_gen = gen;
                player_lookup.ready_resolved_names = std::move(resolved);
                player_lookup.completion_severity =
                    (n_found > 0) ? StatusSeverity::Success : StatusSeverity::Info;
                std::string src_note;
                if (via_mojang > 0 && via_playerdb_fallback > 0) {
                    src_note = " (Mojang: " + std::to_string(via_mojang) +
                               ", PlayerDB запаска: " + std::to_string(via_playerdb_fallback) + ")";
                } else if (via_playerdb_fallback > 0) {
                    src_note = " (PlayerDB запаска)";
                } else if (via_mojang > 0) {
                    src_note = " (Mojang API)";
                }
                player_lookup.completion_message =
                    "Ники лицензионных игроков: найдено " + std::to_string(n_found) + " из " +
                    std::to_string(uuids.size()) + src_note + ".";
                player_lookup.has_completion_notice = true;
            }
            player_lookup.running = false;
            player_lookup.worker_finished = true;
            player_lookup.stage.clear();
        }
        } catch (const std::exception& e) {
            std::lock_guard lock(player_lookup.mutex);
            player_lookup.completion_severity = StatusSeverity::Error;
            player_lookup.completion_message = std::string("Ошибка поиска ников: ") + e.what();
            player_lookup.has_completion_notice = true;
            player_lookup.running = false;
            player_lookup.worker_finished = true;
            player_lookup.stage.clear();
        } catch (...) {
            std::lock_guard lock(player_lookup.mutex);
            player_lookup.completion_severity = StatusSeverity::Error;
            player_lookup.completion_message = "Неизвестная ошибка при поиске ников игроков.";
            player_lookup.has_completion_notice = true;
            player_lookup.running = false;
            player_lookup.worker_finished = true;
            player_lookup.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_mrpack_install_and_mount(const std::filesystem::path& mrpack_path) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей загрузки Modrinth.");
        return;
    }

    auto sanitize_pack_token = [](std::string_view raw, std::string_view fallback) -> std::string {
        std::string out;
        out.reserve(std::min<std::size_t>(raw.size(), 64));
        for (unsigned char c : raw) {
            if (out.size() >= 64) break;
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            out.push_back(ok ? static_cast<char>(c) : '_');
        }
        while (!out.empty() && (out.front() == '.' || out.front() == '-')) {
            out.erase(out.begin());
        }
        while (out.find("..") != std::string::npos) {
            out.replace(out.find(".."), 2, "_");
        }
        return out.empty() ? std::string(fallback) : out;
    };
    const std::filesystem::path packs_root = modrinth_cache_dir() / "packs";
    const std::string safe_stem = sanitize_pack_token(
        mmep::io::path_to_utf8(mrpack_path.stem()), "modpack");
    const std::filesystem::path install_dir = packs_root / mmep::io::path_from_utf8(safe_stem);
    {
        std::error_code p_ec;
        const auto packs_canon = std::filesystem::weakly_canonical(packs_root, p_ec);
        const auto dir_canon = std::filesystem::weakly_canonical(install_dir, p_ec);
        const auto rel_p = std::filesystem::relative(dir_canon, packs_canon, p_ec);
        if (p_ec || rel_p.empty() || rel_p.is_absolute() || rel_p == "." ||
            mmep::io::path_to_utf8(*rel_p.begin()) == "..") {
            log_status(StatusSeverity::Error, "Отклонён небезопасный путь установки .mrpack.");
            return;
        }
    }

    const bool into_session = (session != nullptr && modrinth.mount_into_session);
    const std::uint64_t snap_doc_id =
        (into_session && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;
    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = into_session;
        modrinth.target_doc_id = snap_doc_id;
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Установка " + mmep::io::path_to_utf8(mrpack_path.filename()) + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    modrinth_worker_thread_ = std::thread([this, mrpack_path, install_dir]() {
        auto on_status = [this](std::string_view st) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.stage = std::string(st);
        };
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.progress_now = now;
            modrinth.progress_total = total;
        };

        auto inst = mmep::net::install_mrpack_archive(mrpack_path, install_dir, on_status, on_progress);
        {
            std::lock_guard lock(modrinth.mutex);
            if (!inst) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка установки .mrpack: " + inst.error().message;
            } else {
                const auto& r = inst.value();
                modrinth.ready_mount_mods = r.mod_jars;
                modrinth.ready_mount_resource_packs = r.resource_packs;
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Модпак " + r.index.name + " установлен: модов " +
                    std::to_string(r.mod_jars.size()) + ", паков " +
                    std::to_string(r.resource_packs.size()) + " (скачано " +
                    std::to_string(r.downloaded_files.size()) + ", кэш " +
                    std::to_string(r.cached_files.size()) + ")";
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

bool AppState::is_mojang_job_running() const {
    std::lock_guard lock(mojang.mutex);
    return mojang.running;
}

void AppState::join_mojang_worker_if_needed() {
    bool finished = false;
    {
        std::lock_guard lock(mojang.mutex);
        finished = mojang.worker_finished;
    }
    if (finished && mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
        std::lock_guard lock(mojang.mutex);
        mojang.worker_finished = false;
    }
}

std::filesystem::path AppState::mojang_data_dir() const {
    if (const std::string custom = get_env_str("MMEP_DATA_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom) / "mc-data";
    }
#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "mc-data";
    }
#else
    if (const std::string xdg = get_env_str("XDG_DATA_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "mc-data";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".local" / "share" / "mmep" / "mc-data";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-mc-data";
}

std::filesystem::path AppState::bench_worlds_dir() const {
    if (const std::string custom = get_env_str("MMEP_DATA_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom) / "bench-worlds";
    }
#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "bench-worlds";
    }
#else
    if (const std::string xdg = get_env_str("XDG_DATA_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "bench-worlds";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".local" / "share" / "mmep" / "bench-worlds";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-bench-worlds";
}

void AppState::open_mojang_downloader() {
    mods_manager_tab = 3;
    show_mods_manager_modal = true;
    if (mojang.all_versions.empty()) {
        mojang.all_versions = mmep::net::frozen_mojang_manifest_entries();
        mojang.manifest_source = mmep::net::ManifestSource::FrozenBuildSnapshot;
    }
    if (!mojang.auto_fetch_attempted && !is_mojang_job_running()) {
        mojang.auto_fetch_attempted = true;
        start_mojang_fetch_manifest();
    }
}

void AppState::start_mojang_fetch_manifest() {
    join_mojang_worker_if_needed();
    if (is_mojang_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей операции Mojang.");
        return;
    }

    const std::filesystem::path cache_file = mojang_data_dir() / "version_manifest_cache.json";

    {
        std::lock_guard lock(mojang.mutex);
        mojang.running = true;
        mojang.worker_finished = false;
        mojang.stage = "Загрузка манифеста версий (Mojang Live → резервные зеркала → кэш)...";
        mojang.progress_now = 0;
        mojang.progress_total = 0;
    }

    if (mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
    }
    mojang_worker_thread_ = std::thread([this, cache_file]() {
        auto res = mmep::net::fetch_mojang_manifest_resilient(cache_file);
        {
            std::lock_guard lock(mojang.mutex);
            const std::size_t total = res.versions.size();
            const auto src = res.source;
            mojang.ready_manifest = std::move(res);
            switch (src) {
                case mmep::net::ManifestSource::LiveMojangPiston:
                    mojang.completion_severity = StatusSeverity::Success;
                    mojang.completion_message =
                        "Загружен официальный манифест Mojang Live: версий " + std::to_string(total) + ".";
                    break;
                case mmep::net::ManifestSource::MirrorLauncherMeta:
                    mojang.completion_severity = StatusSeverity::Info;
                    mojang.completion_message =
                        "Манифест загружен через резерв launchermeta.mojang.com: версий " + std::to_string(total) + ".";
                    break;
                case mmep::net::ManifestSource::MirrorPrismMeta:
                    mojang.completion_severity = StatusSeverity::Info;
                    mojang.completion_message =
                        "Манифест загружен через резерв Prism Meta: версий " + std::to_string(total) + ".";
                    break;
                case mmep::net::ManifestSource::LocalDiskCache:
                    mojang.completion_severity = StatusSeverity::Warning;
                    mojang.completion_message =
                        "Нет доступа к серверам манифестов — открыт локальный кэш (" + std::to_string(total) + " версий).";
                    break;
                case mmep::net::ManifestSource::FrozenBuildSnapshot:
                    mojang.completion_severity = StatusSeverity::Warning;
                    mojang.completion_message =
                        "Нет доступа к сети — открыт встроенный каталог сборки (" +
                        std::string(mmep::net::kFrozenMojangLatestRelease) + ", " +
                        std::to_string(total) + " версий).";
                    break;
            }
            mojang.has_completion_notice = true;
            mojang.running = false;
            mojang.worker_finished = true;
            mojang.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_mojang_install_version(const mmep::net::MojangVersionEntry& entry) {
    join_mojang_worker_if_needed();
    if (is_mojang_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей загрузки Mojang.");
        return;
    }

    const std::filesystem::path data_dir = mojang_data_dir();
    const std::uint64_t snap_doc_id =
        (session != nullptr && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;
    {
        std::lock_guard lock(mojang.mutex);
        mojang.target_doc_id = snap_doc_id;
        mojang.running = true;
        mojang.worker_finished = false;
        mojang.stage = "Подготовка загрузки Minecraft " + entry.id + "...";
        mojang.progress_now = 0;
        mojang.progress_total = 0;
    }

    if (mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
    }
    mojang_worker_thread_ = std::thread([this, entry, data_dir]() {
        auto on_status = [this](std::string_view st) {
            std::lock_guard lock(mojang.mutex);
            mojang.stage = std::string(st);
        };
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(mojang.mutex);
            mojang.progress_now = now;
            mojang.progress_total = total;
        };

        auto inst = mmep::net::install_mojang_version(entry, data_dir, on_status, on_progress);
        {
            std::lock_guard lock(mojang.mutex);
            if (!inst) {
                mojang.completion_severity = StatusSeverity::Error;
                mojang.completion_message =
                    "Ошибка скачивания client.jar (" + entry.id + "): " + inst.error().message;
            } else {
                const auto& r = inst.value();
                mojang.ready_client_jar = r.client_jar;
                if (r.programmer_art_installed && !r.programmer_art_zip.empty()) {
                    mojang.ready_programmer_art_zip = r.programmer_art_zip;
                }
                mojang.completion_severity = StatusSeverity::Success;
                mojang.completion_message =
                    "Клиент Minecraft " + r.version_id + " " +
                    (r.client_was_cached ? "подключён из кэша (SHA-1 OK)" : "скачан и проверен по SHA-1") +
                    (r.ru_lang_installed ? " + ru_ru.json" : "") +
                    (r.programmer_art_installed ? " + Programmer Art" : "") + ".";
            }
            mojang.has_completion_notice = true;
            mojang.running = false;
            mojang.worker_finished = true;
            mojang.stage.clear();
        }
        wake_ui_loop();
    });
}


} // namespace mmep::desktop
