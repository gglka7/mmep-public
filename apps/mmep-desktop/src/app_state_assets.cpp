// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"
#include "app_state_internal.hpp"
#include "mmep_embedded_docs_gen.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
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
#include <unordered_set>

namespace mmep::desktop {
using namespace mmep::desktop::detail;

void AppState::refresh_local_instances() {
    std::vector<std::filesystem::path> extra_dirs;
    extra_dirs.reserve(settings.custom_launcher_dirs.size());
    for (const auto& d : settings.custom_launcher_dirs) {
        if (!d.empty()) {
            extra_dirs.push_back(mmep::io::path_from_utf8(d));
        }
    }
    local_instances = mmep::assets::discover_local_instances(extra_dirs);
    if (selected_instance_idx >= static_cast<int>(local_instances.size())) {
        selected_instance_idx = local_instances.empty() ? -1 : 0;
    }
    log_status(
        StatusSeverity::Info,
        "Найдено локальных инстансов: " + std::to_string(local_instances.size()));
}

void AppState::scan_and_add_instance(const std::filesystem::path& dir) {
    auto scanned = mmep::assets::scan_instance_directory(dir);
    if (!scanned) {
        log_status(
            StatusSeverity::Error,
            "Не удалось просканировать инстанс: " + scanned.error().message);
        return;
    }

    auto inst = std::move(scanned.value());
    const std::string name = inst.name;
    local_instances.push_back(std::move(inst));
    selected_instance_idx = static_cast<int>(local_instances.size()) - 1;
    apply_instance_assets(local_instances.back());
    log_status(StatusSeverity::Success, "Инстанс добавлен и смонтирован в VFS: " + name);
}

void AppState::apply_instance_assets(const mmep::assets::DiscoveredInstance& inst) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущего экспорта перед сменой VFS.");
        return;
    }

    const std::filesystem::path prev_vanilla_jar = asset_profile.vanilla_client_jar;
    asset_profile = mmep::assets::build_profile_from_instance(inst);
    if (asset_profile.vanilla_client_jar.empty() && !prev_vanilla_jar.empty()) {
        asset_profile.vanilla_client_jar = prev_vanilla_jar;
    }
    if (!asset_profile.vanilla_client_jar.empty()) {
        settings.default_vanilla_client_jar = mmep::io::path_to_utf8(asset_profile.vanilla_client_jar);
    }
    if (session != nullptr) {
        asset_profile.target_pack_format = infer_pack_format(session->world_data_version());
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Ассеты инстанса \"" + inst.name + "\" подключены: модов " +
            std::to_string(asset_profile.mods.size()) + ", ресурспаков " +
            std::to_string(asset_profile.resource_packs.size()));
}

void AppState::set_vanilla_jar(const std::filesystem::path& jar_path, bool make_global_default) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой client.jar.");
        return;
    }
    dismiss_missing_jar_banner = false;
    if (session != nullptr && !make_global_default) {
        // Меняем JAR строго для текущей вкладки и запоминаем привязку за этим миром!
        session_client_jar = jar_path;
        WorldAssetBinding b{};
        if (const auto* existing = find_world_asset_binding(current_world_dir)) {
            b = *existing;
        }
        b.world_path = mmep::io::path_to_utf8(current_world_dir);
        b.client_jar = mmep::io::path_to_utf8(jar_path);
        upsert_world_asset_binding(current_world_dir, b);
        save_settings();
        rebuild_vfs();
        log_status(
            StatusSeverity::Success,
            "Подключен client.jar для этой карты: " + format_client_jar_label(jar_path));
        return;
    }
    asset_profile.vanilla_client_jar = jar_path;
    if (make_global_default) {
        session_client_jar.clear();
    }
    settings.default_vanilla_client_jar = mmep::io::path_to_utf8(jar_path);
    save_settings();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Подключен общий client.jar: " + format_client_jar_label(jar_path));
}

ImTextureID AppState::get_block_icon_ui(std::string_view block_id) {
    ensure_editor_asset_caches();
    return thumbnails.get_block_icon(
        block_id, vfs_generation, editor_models_.get(), editor_textures_.get());
}

namespace {
std::string normalize_world_binding_key(const std::filesystem::path& world_dir) {
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(world_dir, ec);
    return mmep::io::path_to_utf8(ec ? world_dir : canon);
}

bool looks_like_pre_114_jar_path(const std::filesystem::path& jar_path) {
    const std::string low = to_lower_ascii(format_client_jar_label(jar_path));
    for (const std::string_view tok : {
             "1.8", "1.9", "1.10", "1.11", "1.12", "1.13",
             "15w", "16w", "17w", "18w", "1.rv", "b1.", "a1.", "c0.", "inf-", "in-"}) {
        if (low.find(tok) != std::string::npos) {
            return true;
        }
    }
    return false;
}
} // namespace

const WorldAssetBinding* AppState::find_world_asset_binding(
    const std::filesystem::path& world_dir) const {
    const std::string key = normalize_world_binding_key(world_dir);
    for (const auto& b : settings.world_asset_bindings) {
        if (b.world_path == key || b.world_path == mmep::io::path_to_utf8(world_dir)) {
            return &b;
        }
    }
    return nullptr;
}

void AppState::upsert_world_asset_binding(
    const std::filesystem::path& world_dir,
    const WorldAssetBinding& binding) {
    const std::string key = normalize_world_binding_key(world_dir);
    WorldAssetBinding copy = binding;
    copy.world_path = key;
    for (auto& existing : settings.world_asset_bindings) {
        if (existing.world_path == key || existing.world_path == mmep::io::path_to_utf8(world_dir)) {
            existing = std::move(copy);
            return;
        }
    }
    // Raise cap to 256 and never evict worlds carrying camera bookmarks or explicit open-mode overrides first!
    constexpr std::size_t kMaxWorldBindings = 256;
    if (settings.world_asset_bindings.size() >= kMaxWorldBindings) {
        auto victim = std::find_if(
            settings.world_asset_bindings.begin(),
            settings.world_asset_bindings.end(),
            [](const WorldAssetBinding& b) {
                return b.camera_bookmarks.empty() && b.open_mode_override == 0;
            });
        if (victim != settings.world_asset_bindings.end()) {
            settings.world_asset_bindings.erase(victim);
        }
    }
    settings.world_asset_bindings.push_back(std::move(copy));
}

void AppState::remove_world_asset_binding(const std::filesystem::path& world_dir) {
    const std::string key = normalize_world_binding_key(world_dir);
    settings.world_asset_bindings.erase(
        std::remove_if(
            settings.world_asset_bindings.begin(),
            settings.world_asset_bindings.end(),
            [&](const WorldAssetBinding& b) {
                return b.world_path == key || b.world_path == mmep::io::path_to_utf8(world_dir);
            }),
        settings.world_asset_bindings.end());
}

void AppState::apply_world_asset_binding_on_open(const std::filesystem::path& world_dir) {
    bool need_rebuild = false;
    std::error_code ec;

    // 1. Явная сохранённая привязка ассетов для этого мира
    // (если WorldAssetBinding создан только ради закладок камеры или open_mode_override,
    //  не блокируем авто-подхват инстанса лаунчера!)
    const auto* b = find_world_asset_binding(world_dir);
    const bool has_explicit_asset_binding =
        (b != nullptr) &&
        (!b->client_jar.empty() ||
         b->isolate_global_assets ||
         b->has_programmer_art_override ||
         !b->mods.empty() ||
         !b->resource_packs.empty());
    if (has_explicit_asset_binding) {
        if (!b->client_jar.empty()) {
            const auto jp = mmep::io::path_from_utf8(b->client_jar);
            if (std::filesystem::is_regular_file(jp, ec) && !ec) {
                session_client_jar = jp;
                need_rebuild = true;
            }
        }
        if (b->isolate_global_assets) {
            session_isolate_global_assets = true;
            need_rebuild = true;
        }
        if (b->has_programmer_art_override) {
            if (!b->use_programmer_art) {
                session_use_programmer_art = false;
                need_rebuild = true;
            } else if (!programmer_art_path.empty()) {
                session_use_programmer_art = true;
                need_rebuild = true;
            }
        }
        for (const auto& mp : b->mods) {
            const auto p = mmep::io::path_from_utf8(mp.path);
            if (std::filesystem::exists(p, ec) && !ec) {
                const std::string fname = mmep::io::path_to_utf8(p.filename());
                mmep::assets::SourceDescriptor desc{};
                desc.id = make_unique_source_id(local_mods, "local_mod", fname);
                desc.display_name = fname;
                desc.layer = mmep::assets::SourceLayer::Mod;
                desc.path = p;
                desc.enabled = mp.enabled;
                local_mods.push_back(std::move(desc));
                need_rebuild = true;
            }
        }
        for (const auto& rp : b->resource_packs) {
            const auto p = mmep::io::path_from_utf8(rp.path);
            if (std::filesystem::exists(p, ec) && !ec) {
                const std::string fname = mmep::io::path_to_utf8(p.filename());
                mmep::assets::SourceDescriptor desc{};
                desc.id = make_unique_source_id(local_resource_packs, "local_rp", fname);
                desc.display_name = fname;
                desc.layer = mmep::assets::SourceLayer::ResourcePack;
                desc.path = p;
                desc.enabled = rp.enabled;
                local_resource_packs.push_back(std::move(desc));
                need_rebuild = true;
            }
        }
    } else if (settings.auto_mount_instance_mods) {
        // 2. Авто-подхват инстанса лаунчера (строго для этой вкладки!)
        const std::string wkey = normalize_world_binding_key(world_dir);
        for (const auto& inst : local_instances) {
            bool owns_world = false;
            for (const auto& iw : inst.worlds) {
                if (normalize_world_binding_key(iw.path) == wkey) {
                    owns_world = true;
                    break;
                }
            }
            if (!owns_world) {
                continue;
            }
            const int dv = (world_summary.data_version > 0)
                ? world_summary.data_version
                : (session != nullptr ? session->world_data_version() : 0);
            if (inst.vanilla_client_jar.has_value() &&
                std::filesystem::is_regular_file(*inst.vanilla_client_jar, ec) && !ec &&
                (dv >= 1451 || settings.prefer_legacy_jar_for_old_worlds ||
                 looks_like_pre_114_jar_path(*inst.vanilla_client_jar))) {
                session_client_jar = *inst.vanilla_client_jar;
                need_rebuild = true;
            }
            if (!inst.mods.empty() || !inst.resource_packs.empty()) {
                for (const auto& m : inst.mods) {
                    if (!m.enabled) continue;
                    const std::string base_id = m.id.empty() ? mmep::io::path_to_utf8(m.path.filename()) : m.id;
                    mmep::assets::SourceDescriptor desc{};
                    desc.id = make_unique_source_id(local_mods, "inst_mod", base_id);
                    desc.display_name = m.display_name.empty() ? mmep::io::path_to_utf8(m.path.filename()) : m.display_name;
                    desc.layer = mmep::assets::SourceLayer::Mod;
                    desc.path = m.path;
                    desc.enabled = true;
                    local_mods.push_back(std::move(desc));
                    need_rebuild = true;
                }
                for (const auto& rp : inst.resource_packs) {
                    if (!rp.enabled) continue;
                    const std::string fname = mmep::io::path_to_utf8(rp.path.filename());
                    mmep::assets::SourceDescriptor desc{};
                    desc.id = make_unique_source_id(local_resource_packs, "inst_rp", fname);
                    desc.display_name = rp.name.empty() ? fname : rp.name;
                    desc.layer = mmep::assets::SourceLayer::ResourcePack;
                    desc.path = rp.path;
                    desc.enabled = true;
                    local_resource_packs.push_back(std::move(desc));
                    need_rebuild = true;
                }
            }
            break;
        }
    }

    // 2a. Авто-подбор локального client.jar из лаунчеров по версии/снапшоту карты (включая 20w14infinite, 26.3 и др.)
    if (session_client_jar.empty() && !discovered_client_jars.empty()) {
        std::vector<std::string> wanted_versions;
        auto push_ver = [&](std::string v) {
            v = to_lower_ascii(v);
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            if (!v.empty() && v != "unknown" &&
                std::find(wanted_versions.begin(), wanted_versions.end(), v) == wanted_versions.end()) {
                wanted_versions.push_back(std::move(v));
            }
        };
        if (!world_summary.mc_version_label.empty()) {
            // mc_version_label может иметь вид "20w14infinite" или "1.20.1 (Snapshot)" -> пробуем целиком и первый токен
            push_ver(world_summary.mc_version_label);
            const auto sp = world_summary.mc_version_label.find(' ');
            if (sp != std::string::npos) {
                push_ver(world_summary.mc_version_label.substr(0, sp));
            }
        }
        if (const std::string inferred = infer_world_mc_version_id(); !inferred.empty()) {
            push_ver(inferred);
        }
        const int dv = (world_summary.data_version > 0)
            ? world_summary.data_version
            : (session != nullptr ? session->world_data_version() : 0);
        const bool allow_legacy = (dv >= 1451 || settings.prefer_legacy_jar_for_old_worlds);
        for (const auto& wv : wanted_versions) {
            std::filesystem::path matched_jar;
            for (const auto& cand : discovered_client_jars) {
                if (!std::filesystem::is_regular_file(cand, ec) || ec) continue;
                if (!allow_legacy && looks_like_pre_114_jar_path(cand)) continue;
                const std::string stem = to_lower_ascii(mmep::io::path_to_utf8(cand.stem()));
                const std::string parent = cand.has_parent_path()
                    ? to_lower_ascii(mmep::io::path_to_utf8(cand.parent_path().filename()))
                    : std::string{};
                if (stem == wv || parent == wv ||
                    stem == ("minecraft-" + wv + "-client") ||
                    stem == (wv + "-client")) {
                    matched_jar = cand;
                    break;
                }
            }
            if (!matched_jar.empty()) {
                session_client_jar = matched_jar;
                need_rebuild = true;
                spdlog::info(
                    "Автоматически подобран локальный client.jar под версию карты ({}): {}",
                    wv,
                    mmep::io::path_to_utf8(matched_jar));
                break;
            }
        }
    }

    // 2b. Автопоиск встроенных/серверных ресурспаков карты (<world>/resources.zip, <world>/datapacks/,
    //     <world>/resourcepacks/, server.properties SHA-1 -> downloads/)
    {
        auto has_local_rp_path = [&](const std::filesystem::path& cand) -> bool {
            std::error_code cec;
            const auto cn = std::filesystem::weakly_canonical(cand, cec);
            for (const auto& ex : local_resource_packs) {
                std::error_code eec;
                const auto en = std::filesystem::weakly_canonical(ex.path, eec);
                if ((!cec && !eec && cn == en) || ex.path == cand) {
                    return true;
                }
            }
            return false;
        };
        auto mount_embedded_rp = [&](const std::filesystem::path& rp_path, std::string display_label, bool allow_dir = false) {
            const bool ok_file = std::filesystem::is_regular_file(rp_path, ec) && !ec;
            const bool ok_dir = allow_dir && std::filesystem::is_directory(rp_path, ec) && !ec;
            if ((!ok_file && !ok_dir) || has_local_rp_path(rp_path)) {
                return;
            }
            mmep::assets::SourceDescriptor desc{};
            desc.id = make_unique_source_id(local_resource_packs, "embedded_rp", display_label);
            desc.display_name = std::move(display_label);
            desc.layer = mmep::assets::SourceLayer::ResourcePack;
            desc.path = rp_path;
            desc.enabled = true;
            // Insert at back (lower priority than user-added manual packs, above Vanilla & Mods)
            local_resource_packs.push_back(std::move(desc));
            need_rebuild = true;
            spdlog::info("Автоподключён ресурспак карты: {}", mmep::io::path_to_utf8(rp_path));
        };

        auto pack_contains_visual_assets = [](const std::filesystem::path& p) -> bool {
            std::error_code pec;
            if (std::filesystem::is_symlink(p, pec) || pec) return false;
            if (std::filesystem::is_directory(p, pec) && !pec) {
                if (std::filesystem::is_directory(p / "assets", pec) && !pec) {
                    return true;
                }
                std::size_t sub_checked = 0;
                auto sub_it = std::filesystem::directory_iterator(
                    p, std::filesystem::directory_options::skip_permission_denied, pec);
                const auto sub_end = std::filesystem::directory_iterator();
                for (; !pec && sub_it != sub_end; sub_it.increment(pec)) {
                    if (++sub_checked > 32) break;
                    std::error_code fec;
                    if (sub_it->is_directory(fec) && !fec &&
                        std::filesystem::is_directory(sub_it->path() / "assets", fec) && !fec) {
                        return true;
                    }
                }
                return false;
            }
            if (!std::filesystem::is_regular_file(p, pec) || pec) return false;
            const auto sz = std::filesystem::file_size(p, pec);
            if (pec || sz < 32 || sz > 250ULL * 1024ULL * 1024ULL) return false;
            const std::string ext = to_lower_ascii(mmep::io::path_to_utf8(p.extension()));
            if (ext != ".zip" && ext != ".jar") return false;
            auto zip_res = mmep::io::ZipArchive::open_file(p);
            if (!zip_res) return false;
            for (const auto& name : zip_res.value().list_entries()) {
                if (name.find("..") != std::string::npos) continue;
                if (name.starts_with("assets/") || name.find("/assets/") != std::string::npos) {
                    return true;
                }
            }
            return false;
        };

        // Источник 1: <world>/resources.zip (стандартный встроенный пак одиночной/серверной карты)
        mount_embedded_rp(world_dir / "resources.zip", "resources.zip (карта)");

        // Источник 1b: <world>/datapacks/* (гибридные датапаки с assets/ или overlay*/assets/) и <world>/resourcepacks/* (26.1+)
        for (const auto& [subdir_name, tag] : std::array<std::pair<const char*, const char*>, 2>{
                 std::pair{"datapacks", "датапак"},
                 std::pair{"resourcepacks", "ресурспак карты"}}) {
            const auto scan_dir = world_dir / subdir_name;
            if (!std::filesystem::is_directory(scan_dir, ec) || ec) continue;
            std::vector<std::filesystem::path> entries;
            std::error_code it_ec;
            auto it = std::filesystem::directory_iterator(
                scan_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
            const auto end = std::filesystem::directory_iterator();
            for (; !it_ec && it != end; it.increment(it_ec)) {
                if (entries.size() >= 64) break;
                entries.push_back(it->path());
            }
            std::sort(entries.begin(), entries.end());
            for (const auto& p : entries) {
                if (pack_contains_visual_assets(p)) {
                    const std::string label =
                        mmep::io::path_to_utf8(p.filename()) + " (" + tag + ")";
                    mount_embedded_rp(p, label, true);
                }
            }
        }

        // Источник 2: server.properties resource-pack-sha1 -> .minecraft/downloads/ или server-resource-packs/
        std::filesystem::path server_props;
        if (std::filesystem::is_regular_file(world_dir / "server.properties", ec) && !ec) {
            server_props = world_dir / "server.properties";
        } else if (world_dir.has_parent_path() &&
                   std::filesystem::is_regular_file(world_dir.parent_path() / "server.properties", ec) && !ec) {
            server_props = world_dir.parent_path() / "server.properties";
        }
        if (!server_props.empty()) {
            std::string target_sha1;
            std::ifstream pin(server_props, std::ios::binary);
            std::string line;
            while (std::getline(pin, line)) {
                if (line.starts_with("resource-pack-sha1=")) {
                    target_sha1 = to_lower_ascii(line.substr(19));
                    while (!target_sha1.empty() &&
                           (target_sha1.back() == '\r' || target_sha1.back() == '\n' || target_sha1.back() == ' ')) {
                        target_sha1.pop_back();
                    }
                    break;
                }
            }
            if (target_sha1.size() == 40) {
                std::vector<std::filesystem::path> cache_dirs;
                for (const auto& inst : local_instances) {
                    if (!inst.game_dir.empty()) {
                        cache_dirs.push_back(inst.game_dir / "downloads");
                        cache_dirs.push_back(inst.game_dir / "server-resource-packs");
                    }
                }
#ifdef _WIN32
                if (const std::string appdata = get_env_str("APPDATA"); !appdata.empty()) {
                    const auto mc = mmep::io::path_from_utf8(appdata) / ".minecraft";
                    cache_dirs.push_back(mc / "downloads");
                    cache_dirs.push_back(mc / "server-resource-packs");
                }
#elif defined(__APPLE__)
                if (const std::string home = get_env_str("HOME"); !home.empty()) {
                    const auto mc = mmep::io::path_from_utf8(home) / "Library" / "Application Support" / "minecraft";
                    cache_dirs.push_back(mc / "downloads");
                    cache_dirs.push_back(mc / "server-resource-packs");
                }
#else
                if (const std::string home = get_env_str("HOME"); !home.empty()) {
                    const auto mc = mmep::io::path_from_utf8(home) / ".minecraft";
                    cache_dirs.push_back(mc / "downloads");
                    cache_dirs.push_back(mc / "server-resource-packs");
                }
#endif
                bool found_sha1_pack = false;
                // Pass 1 (O(1) disk I/O): match filename/stem == target_sha1 directly (MC 1.20.3+ downloads/<uuid>/<sha1>)
                // before falling back to bounded SHA-1 hashing of small legacy cache files.
                std::vector<std::pair<std::filesystem::path, std::uintmax_t>> fallback_candidates;
                for (const auto& cdir : cache_dirs) {
                    if (found_sha1_pack || !std::filesystem::is_directory(cdir, ec) || ec) {
                        continue;
                    }
                    std::size_t scanned = 0;
                    for (auto it = std::filesystem::recursive_directory_iterator(
                             cdir, std::filesystem::directory_options::skip_permission_denied, ec);
                         !ec && it != std::filesystem::recursive_directory_iterator() && scanned < 128;
                         it.increment(ec)) {
                        std::error_code fec;
                        if (!it->is_regular_file(fec) || fec) continue;
                        const auto fsz = it->file_size(fec);
                        if (fec || fsz < 64 || fsz > 250ULL * 1024ULL * 1024ULL) continue;
                        ++scanned;
                        const std::string fname_low = to_lower_ascii(mmep::io::path_to_utf8(it->path().filename()));
                        const std::string stem_low = to_lower_ascii(mmep::io::path_to_utf8(it->path().stem()));
                        if (fname_low == target_sha1 || stem_low == target_sha1) {
                            if (auto h = mmep::io::sha1_file_hex(it->path());
                                h && to_lower_ascii(h.value()) == target_sha1) {
                                mount_embedded_rp(it->path(), "Серверный ресурспак (SHA-1 кэш)");
                                found_sha1_pack = true;
                                break;
                            }
                        } else if (fsz <= 16ULL * 1024ULL * 1024ULL && fallback_candidates.size() < 16) {
                            fallback_candidates.emplace_back(it->path(), fsz);
                        }
                    }
                }
                if (!found_sha1_pack) {
                    // Pass 2: strictly cap total synchronous SHA-1 bytes on the UI thread to 32 MiB
                    constexpr std::uintmax_t kMaxUiThreadHashBytes = 32ULL * 1024ULL * 1024ULL;
                    std::uintmax_t hashed_bytes = 0;
                    for (const auto& [cand_path, cand_sz] : fallback_candidates) {
                        if (hashed_bytes + cand_sz > kMaxUiThreadHashBytes) {
                            continue;
                        }
                        hashed_bytes += cand_sz;
                        if (auto h = mmep::io::sha1_file_hex(cand_path);
                            h && to_lower_ascii(h.value()) == target_sha1) {
                            mount_embedded_rp(cand_path, "Серверный ресурспак (SHA-1 кэш)");
                            found_sha1_pack = true;
                            break;
                        }
                    }
                }
            }
        }
    }

    // 3. Programmer Art строго по факту: для миров <1.14 на современном JAR >=1.14 и если пак существует
    if (!session_use_programmer_art.has_value()) {
        const int dv = (world_summary.data_version > 0)
            ? world_summary.data_version
            : (session != nullptr ? session->world_data_version() : 0);
        const auto& eff_jar = effective_vanilla_jar();
        const bool is_old_world = (dv > 0 && dv < 1952);
        const bool pa_exists = !programmer_art_path.empty() &&
            std::filesystem::is_regular_file(programmer_art_path, ec) && !ec;
        if (is_old_world && pa_exists && !eff_jar.empty() && !looks_like_pre_114_jar_path(eff_jar)) {
            session_use_programmer_art = true;
            need_rebuild = true;
        }
    }

    if (need_rebuild) {
        rebuild_vfs();
    }
}

void AppState::toggle_programmer_art(bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед переключением текстур.");
        return;
    }

    if (enabled) {
        std::error_code ec;
        if (programmer_art_path.empty() || !std::filesystem::is_regular_file(programmer_art_path, ec) || ec) {
            discovered_programmer_art_packs = discover_local_programmer_art_packs();
            if (!discovered_programmer_art_packs.empty()) {
                programmer_art_path = discovered_programmer_art_packs.front();
            } else {
                use_programmer_art = false;
                settings.use_programmer_art = false;
                log_status(
                    StatusSeverity::Warning,
                    "Официальный пак Programmer Art не найден локально. Скачайте любую версию в «Менеджер ресурсов → Клиент JAR (Mojang)» — programmer_art.zip загрузится автоматически.");
                return;
            }
        }
    }

    if (use_programmer_art == enabled) {
        return;
    }
    use_programmer_art = enabled;
    settings.use_programmer_art = enabled;
    settings.programmer_art_path = mmep::io::path_to_utf8(programmer_art_path);
    save_settings();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        enabled ? "Текстуры переключены: Ванильный Programmer Art (классические текстуры поверх client.jar)."
                : "Текстуры переключены: Современная Ванилла (client.jar).");
}

void AppState::add_mod_source(const std::filesystem::path& path) {
    add_mod_sources_batch({path});
}

void AppState::add_mod_sources_batch(const std::vector<std::filesystem::path>& paths) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед добавлением модов.");
        return;
    }
    if (paths.empty()) {
        return;
    }

    std::size_t added = 0;
    std::string last_name;
    for (const auto& path : paths) {
        if (path.empty()) {
            continue;
        }
        const bool already_present = std::any_of(
            asset_profile.mods.begin(),
            asset_profile.mods.end(),
            [&](const auto& existing) { return existing.path == path; });
        if (already_present) {
            continue;
        }
        const std::string filename = mmep::io::path_to_utf8(path.filename());
        const std::string lower = to_lower_ascii(filename);

        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = path;
        desc.enabled = !lower.ends_with(".disabled");
        desc.order_in_layer = static_cast<int>(asset_profile.mods.size());

        asset_profile.mods.push_back(std::move(desc));
        last_name = filename;
        ++added;
    }

    if (added == 0) {
        log_status(StatusSeverity::Info, "Выбранные моды уже присутствуют в списке.");
        return;
    }

    persist_asset_stack_if_enabled();
    rebuild_vfs();
    if (added == 1) {
        log_status(StatusSeverity::Success, "Добавлен мод: " + last_name);
    } else {
        log_status(
            StatusSeverity::Success,
            "Добавлено локальных модов: " + std::to_string(added) +
                " (всего: " + std::to_string(asset_profile.mods.size()) + ")");
    }
}

void AppState::set_all_mods_enabled(bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (asset_profile.mods.empty()) {
        return;
    }
    for (auto& m : asset_profile.mods) {
        m.enabled = enabled;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Info,
        enabled ? "Все моды включены." : "Все моды отключены.");
}

void AppState::clear_all_mods() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (asset_profile.mods.empty()) {
        return;
    }
    asset_profile.mods.clear();
    selected_mod_idx = -1;
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(StatusSeverity::Info, "Список локальных модов очищен.");
}

void AppState::move_mod(std::size_t idx, int delta) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (idx >= asset_profile.mods.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(asset_profile.mods.size())) {
        return;
    }
    std::swap(asset_profile.mods[idx], asset_profile.mods[static_cast<std::size_t>(target)]);
    for (std::size_t i = 0; i < asset_profile.mods.size(); ++i) {
        asset_profile.mods[i].order_in_layer = static_cast<int>(i);
    }
    if (selected_mod_idx == static_cast<int>(idx)) {
        selected_mod_idx = target;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::add_mods_from_directory(const std::filesystem::path& dir_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед добавлением папки модов.");
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        log_status(StatusSeverity::Error, "Папка модов не найдена: " + mmep::io::path_to_utf8(dir_path));
        return;
    }

    auto collect_mod_files = [](const std::filesystem::path& scan_dir) {
        std::vector<std::filesystem::path> found;
        std::error_code scan_ec;
        if (!std::filesystem::is_directory(scan_dir, scan_ec) || scan_ec) {
            return found;
        }
        std::error_code it_ec;
        auto it = std::filesystem::directory_iterator(
            scan_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
        const auto end = std::filesystem::directory_iterator();
        for (; !it_ec && it != end; it.increment(it_ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) {
                continue;
            }
            const std::string lower = to_lower_ascii(mmep::io::path_to_utf8(it->path().filename()));
            if (lower.ends_with(".jar") || lower.ends_with(".zip") || lower.ends_with(".jar.disabled")) {
                found.push_back(it->path());
            }
        }
        std::sort(found.begin(), found.end());
        return found;
    };

    std::filesystem::path effective_dir = dir_path;
    std::vector<std::filesystem::path> files = collect_mod_files(dir_path);
    if (files.empty()) {
        const std::array<std::filesystem::path, 3> candidates = {
            dir_path / "mods",
            dir_path / "minecraft" / "mods",
            dir_path / ".minecraft" / "mods",
        };
        for (const auto& cand : candidates) {
            auto sub_files = collect_mod_files(cand);
            if (!sub_files.empty()) {
                effective_dir = cand;
                files = std::move(sub_files);
                break;
            }
        }
    }

    if (files.empty()) {
        log_status(
            StatusSeverity::Warning,
            "В папке «" + mmep::io::path_to_utf8(dir_path.filename()) +
                "» (и подпапках mods/) не найдено файлов .jar / .zip.");
        return;
    }

    std::size_t added = 0;
    for (const auto& file_path : files) {
        const bool already_present = std::any_of(
            asset_profile.mods.begin(),
            asset_profile.mods.end(),
            [&](const auto& existing) { return existing.path == file_path; });
        if (already_present) {
            continue;
        }

        const std::string filename = mmep::io::path_to_utf8(file_path.filename());
        const std::string lower = to_lower_ascii(filename);

        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = file_path;
        desc.enabled = !lower.ends_with(".disabled");
        desc.order_in_layer = static_cast<int>(asset_profile.mods.size());
        asset_profile.mods.push_back(std::move(desc));
        ++added;
    }

    if (added == 0) {
        log_status(
            StatusSeverity::Info,
            "Все найденные моды (" + std::to_string(files.size()) + ") уже присутствуют в списке.");
        return;
    }

    persist_asset_stack_if_enabled();
    rebuild_vfs();
    const std::string sub_hint =
        (effective_dir != dir_path)
            ? (" (из подпапки " + mmep::io::path_to_utf8(effective_dir.filename()) + "/)")
            : "";
    log_status(
        StatusSeverity::Success,
        "Добавлено модов из папки" + sub_hint + ": " + std::to_string(added) +
            " (всего в стеке: " + std::to_string(asset_profile.mods.size()) + ")");
}

void AppState::add_resource_pack_source(const std::filesystem::path& path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    const std::string filename = mmep::io::path_to_utf8(path.filename());

    mmep::assets::SourceDescriptor desc{};
    desc.id = make_unique_source_id(asset_profile.resource_packs, "rp", filename);
    desc.display_name = filename;
    desc.layer = mmep::assets::SourceLayer::ResourcePack;
    desc.path = path;
    desc.enabled = true;

    // Вставляем в начало списка (наивысший приоритет, как в Minecraft)
    asset_profile.resource_packs.insert(asset_profile.resource_packs.begin(), std::move(desc));
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Добавлен ресурспак: " + filename);
}

void AppState::set_mod_enabled(std::size_t idx, bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    if (idx >= asset_profile.mods.size()) {
        return;
    }
    cancel_and_join_map_worker();
    asset_profile.mods[idx].enabled = enabled;
    persist_asset_stack_if_enabled();
    if (session != nullptr && session_isolate_global_assets) {
        return; // Global mods are not mounted on isolated world tabs
    }
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.mods[idx].id, enabled)) {
        reload_mod_adapters_from_vfs();
        vfs_indexed_files = vfs->indexed_file_count();
        reset_editor_asset_caches();
        rebuild_vfs_block_index();
        refresh_views_after_vfs_change();
    } else {
        rebuild_vfs();
    }
}

void AppState::set_resource_pack_enabled(std::size_t idx, bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    cancel_and_join_map_worker();
    asset_profile.resource_packs[idx].enabled = enabled;
    persist_asset_stack_if_enabled();
    if (session != nullptr && session_isolate_global_assets) {
        return; // Global resource packs are not mounted on isolated world tabs
    }
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.resource_packs[idx].id, enabled)) {
        reload_mod_adapters_from_vfs();
        vfs_indexed_files = vfs->indexed_file_count();
        reset_editor_asset_caches();
        rebuild_vfs_block_index();
        refresh_views_after_vfs_change();
    } else {
        rebuild_vfs();
    }
}

void AppState::move_resource_pack(std::size_t idx, int delta) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(asset_profile.resource_packs.size())) {
        return;
    }
    std::swap(
        asset_profile.resource_packs[idx],
        asset_profile.resource_packs[static_cast<std::size_t>(target)]);
    if (selected_rp_idx == static_cast<int>(idx)) {
        selected_rp_idx = target;
    } else if (selected_rp_idx == target) {
        selected_rp_idx = static_cast<int>(idx);
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::remove_mod(std::size_t idx) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    if (idx >= asset_profile.mods.size()) {
        return;
    }
    asset_profile.mods.erase(asset_profile.mods.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_mod_idx >= static_cast<int>(asset_profile.mods.size())) {
        selected_mod_idx = static_cast<int>(asset_profile.mods.size()) - 1;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::remove_resource_pack(std::size_t idx) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    asset_profile.resource_packs.erase(
        asset_profile.resource_packs.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_rp_idx >= static_cast<int>(asset_profile.resource_packs.size())) {
        selected_rp_idx = static_cast<int>(asset_profile.resource_packs.size()) - 1;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::rebuild_vfs() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед пересборкой VFS.");
        return;
    }
    cancel_and_join_map_worker();

    // Объединяем Общие ресурсы (Ванила + глобальные моды/паки) и Локальные ресурсы текущей сессии мира.
    // При session_isolate_global_assets==true текущая сессия полностью изолирована от глобальных модов/паков!
    mmep::assets::AssetProfile combined = asset_profile;
    if (session != nullptr) {
        if (!session_client_jar.empty()) {
            combined.vanilla_client_jar = session_client_jar;
        }
        if (session_isolate_global_assets) {
            combined.mods.clear();
            combined.resource_packs.clear();
        }
    }

    const int global_mod_cnt = static_cast<int>(combined.mods.size());
    for (int i = 0; i < global_mod_cnt; ++i) {
        combined.mods[static_cast<std::size_t>(i)].layer = mmep::assets::SourceLayer::Mod;
        combined.mods[static_cast<std::size_t>(i)].order_in_layer = i;
    }
    for (std::size_t i = 0; i < local_mods.size(); ++i) {
        auto copy = local_mods[i];
        copy.layer = mmep::assets::SourceLayer::Mod;
        copy.order_in_layer = global_mod_cnt + static_cast<int>(i);
        combined.mods.push_back(std::move(copy));
    }

    const int global_rp_cnt = static_cast<int>(combined.resource_packs.size());
    const int local_rp_cnt = static_cast<int>(local_resource_packs.size());
    for (std::size_t i = 0; i < asset_profile.resource_packs.size(); ++i) {
        asset_profile.resource_packs[i].layer = mmep::assets::SourceLayer::ResourcePack;
        asset_profile.resource_packs[i].order_in_layer =
            static_cast<int>(asset_profile.resource_packs.size()) - static_cast<int>(i);
    }
    for (int i = 0; i < global_rp_cnt; ++i) {
        combined.resource_packs[static_cast<std::size_t>(i)].layer =
            mmep::assets::SourceLayer::ResourcePack;
        combined.resource_packs[static_cast<std::size_t>(i)].order_in_layer = global_rp_cnt - i;
    }
    for (int i = 0; i < local_rp_cnt; ++i) {
        auto copy = local_resource_packs[static_cast<std::size_t>(i)];
        copy.layer = mmep::assets::SourceLayer::ResourcePack;
        copy.order_in_layer = global_rp_cnt + (local_rp_cnt - i);
        combined.resource_packs.push_back(std::move(copy));
    }
    for (std::size_t i = 0; i < asset_profile.mods.size(); ++i) {
        asset_profile.mods[i].layer = mmep::assets::SourceLayer::Mod;
        asset_profile.mods[i].order_in_layer = static_cast<int>(i);
    }

    auto fresh_vfs = std::make_shared<mmep::assets::AssetVfs>();
    fresh_vfs->set_target_pack_format(combined.target_pack_format);

    auto res = mmep::assets::apply_profile_to_vfs(combined, *fresh_vfs);
    if (!res) {
        log_status(
            StatusSeverity::Warning,
            "Предупреждение при монтировании Asset VFS: " + res.error().message);
    }

    // Встроенный Mojang Programmer Art монтируется в слой VanillaBase (order=10):
    // строго НАД современной ваниллой (order=0) и строго ПОД модами и ресурспаками (как в Minecraft!).
    const bool active_prog_art = effective_use_programmer_art();
    if (active_prog_art && !programmer_art_path.empty()) {
        std::error_code pa_ec;
        if (std::filesystem::is_regular_file(programmer_art_path, pa_ec) && !pa_ec) {
            mmep::assets::SourceDescriptor pa_desc{};
            pa_desc.id = "vanilla:programmer_art";
            pa_desc.display_name = "Programmer Art";
            pa_desc.layer = mmep::assets::SourceLayer::VanillaBase;
            pa_desc.path = programmer_art_path;
            pa_desc.enabled = true;
            pa_desc.order_in_layer = 10;
            auto pa_res = fresh_vfs->add_path_source(std::move(pa_desc));
            if (!pa_res) {
                log_status(
                    StatusSeverity::Warning,
                    "Не удалось подключить Programmer Art: " + pa_res.error().message);
            }
        }
    }

    auto fresh_adapters = std::make_shared<mmep::assets::ModAdapterRegistry>();
    fresh_adapters->load_builtin_defaults();
    (void)fresh_adapters->load_from_vfs(*fresh_vfs);
    {
        if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
            (void)fresh_adapters->load_from_directory(mmep::io::path_from_utf8(base) / "adapters");
        }
        const auto cfg_dir = resolve_settings_file_path().parent_path();
        if (!cfg_dir.empty()) {
            (void)fresh_adapters->load_from_directory(cfg_dir / "adapters");
        }
    }
    mod_adapters = std::move(fresh_adapters);
    mesh_options.adapters = mod_adapters.get();

    vfs = std::move(fresh_vfs);
    mounted_vfs_session_sig_ = compute_active_session_vfs_sig();
    vfs_indexed_files = vfs->indexed_file_count();
    reset_editor_asset_caches();
    rebuild_vfs_block_index();

    refresh_views_after_vfs_change();
}

void AppState::reload_mod_adapters_from_vfs() {
    auto fresh_adapters = std::make_shared<mmep::assets::ModAdapterRegistry>();
    fresh_adapters->load_builtin_defaults();
    if (vfs != nullptr) {
        (void)fresh_adapters->load_from_vfs(*vfs);
    }
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        (void)fresh_adapters->load_from_directory(mmep::io::path_from_utf8(base) / "adapters");
    }
    const auto cfg_dir = resolve_settings_file_path().parent_path();
    if (!cfg_dir.empty()) {
        (void)fresh_adapters->load_from_directory(cfg_dir / "adapters");
    }
    mod_adapters = std::move(fresh_adapters);
    mesh_options.adapters = mod_adapters.get();
}

void AppState::reset_editor_asset_caches() {
    editor_models_.reset();
    editor_textures_.reset();
    editor_biomes_.reset();
    streaming_atlas_.reset();
    clear_ram_mesh_cache();
    streaming_scene_initialized = false;
    release_unused_heap_memory();
}

void AppState::ensure_editor_asset_caches() {
    if (vfs == nullptr) {
        return;
    }
    if (!editor_models_) {
        editor_models_ = std::make_unique<mmep::assets::ModelResolver>(*vfs);
    }
    if (!editor_textures_) {
        editor_textures_ = std::make_unique<mmep::assets::TextureRegistry>(*vfs);
    }
    if (!editor_biomes_) {
        editor_biomes_ = std::make_unique<mmep::assets::BiomeColorRegistry>(*vfs);
    }
}

void AppState::ensure_streaming_atlas() {
    if (!streaming_atlas_) {
        // Всегда используем 4096x4096 (64 МиБ RGBA8 на GPU), чтобы исключить переполнение атласа
        // на современных версиях Minecraft (1.21+/26.x), ресурспаках 32x/64x и модовых картах (P1-10).
        streaming_atlas_ = std::make_unique<mmep::render::DynamicTextureAtlas>(4096, 4096, 8);
    }
}

void AppState::rebuild_vfs_block_index() {
    ++vfs_generation;
    vfs_mounted_namespaces.clear();
    missing_mods_cache_valid_ = false;

    auto collect_mod_ids = [&](const std::vector<mmep::assets::SourceDescriptor>& mods) {
        for (const auto& m : mods) {
            if (!m.enabled || m.path.empty()) {
                continue;
            }
            const auto& meta = mod_meta_cache.get(m.path);
            if (!meta.mod_id.empty()) {
                vfs_mounted_namespaces.insert(to_lower_ascii(meta.mod_id));
            }
        }
    };
    collect_mod_ids(local_mods);
    if (session == nullptr || !session_isolate_global_assets) {
        collect_mod_ids(asset_profile.mods);
    }

    if (vfs == nullptr || vfs_indexed_files == 0) {
        vfs_block_ids = default_fallback_block_ids();
        return;
    }

    const auto paths = vfs->list_paths("assets/");
    std::set<std::string> unique_blocks;
    unique_blocks.insert("minecraft:air");

    constexpr std::string_view kAssetsPrefix = "assets/";
    constexpr std::string_view kBlockstatesSeg = "/blockstates/";
    constexpr std::string_view kJsonExt = ".json";

    for (const auto& p : paths) {
        const std::string_view sv(p);
        if (!sv.starts_with(kAssetsPrefix)) {
            continue;
        }
        const std::size_t first_slash = sv.find('/', kAssetsPrefix.size());
        if (first_slash == std::string_view::npos || first_slash == kAssetsPrefix.size()) {
            continue;
        }
        const std::string_view ns = sv.substr(kAssetsPrefix.size(), first_slash - kAssetsPrefix.size());
        vfs_mounted_namespaces.insert(to_lower_ascii(ns));

        if (!sv.ends_with(kJsonExt)) {
            continue;
        }
        const std::string_view after_ns = sv.substr(first_slash);
        if (!after_ns.starts_with(kBlockstatesSeg)) {
            continue;
        }
        const std::size_t name_start = first_slash + kBlockstatesSeg.size();
        const std::size_t name_len = sv.size() - name_start - kJsonExt.size();
        if (name_len == 0) {
            continue;
        }
        const std::string_view block_name = sv.substr(name_start, name_len);
        if (block_name.find('/') != std::string_view::npos) {
            continue;
        }
        unique_blocks.insert(std::string(ns) + ":" + std::string(block_name));
    }

    if (unique_blocks.size() <= 1) {
        vfs_block_ids = default_fallback_block_ids();
        return;
    }

    vfs_block_ids.assign(unique_blocks.begin(), unique_blocks.end());
}

void AppState::save_asset_profile(const std::filesystem::path& json_path) {
    auto serialized = mmep::assets::serialize_asset_profile(asset_profile);
    if (!serialized) {
        log_status(
            StatusSeverity::Error,
            "Ошибка сериализации профиля ассетов: " + serialized.error().message);
        return;
    }

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(serialized.value().data());
    auto wr = mmep::io::write_file_atomic_durable(
        json_path,
        std::span<const std::uint8_t>(bytes, serialized.value().size()));
    if (!wr) {
        log_status(
            StatusSeverity::Error,
            "Ошибка атомарной записи профиля: " + wr.error().message);
        return;
    }

    log_status(
        StatusSeverity::Success,
        "Профиль ассетов сохранён: " + mmep::io::path_to_utf8(json_path.filename()));
}

std::filesystem::path AppState::user_adapters_dir() const {
    const auto cfg_dir = resolve_settings_file_path().parent_path();
    if (cfg_dir.empty()) {
        return {};
    }
    return cfg_dir / "adapters";
}

void AppState::save_missing_blocks_adapter_template(const std::filesystem::path& json_path) {
    if (json_path.empty()) {
        pending_adapter_template_missing.reset();
        return;
    }

    std::filesystem::path out_path = json_path;
    if (!out_path.has_extension()) {
        out_path += ".json";
    }

    std::map<std::string, std::size_t> missing_counts;
    if (pending_adapter_template_missing.has_value()) {
        missing_counts = std::move(*pending_adapter_template_missing);
        pending_adapter_template_missing.reset();
    } else {
        std::lock_guard lock(job.mutex);
        if (job.has_mesh_stats) {
            missing_counts = job.last_mesh_stats.missing_block_counts;
        }
    }

    const std::string payload = mmep::assets::generate_missing_blocks_adapter_template_v2(missing_counts);

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(payload.data());
    auto wr = mmep::io::write_file_atomic_durable(
        out_path,
        std::span<const std::uint8_t>(bytes, payload.size()));
    if (!wr) {
        log_status(
            StatusSeverity::Error,
            "Не удалось сохранить шаблон mmep_adapter.json: " + wr.error().message);
        return;
    }

    const std::string msg =
        "Шаблон mmep_adapter.json (API v2) сохранён (" +
        std::to_string(missing_counts.size()) + " видов блоков): " +
        mmep::io::path_to_utf8(out_path.filename());
    log_status(StatusSeverity::Success, msg);
    show_toast(msg, out_path.parent_path());
}

void AppState::reload_mod_adapters() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    cancel_and_join_map_worker();
    reload_mod_adapters_from_vfs();
    ++vfs_generation;
    reset_editor_asset_caches();
    refresh_views_after_vfs_change();

    const std::size_t total = mod_adapters ? mod_adapters->total_rule_count() : 0;
    const std::size_t geom = mod_adapters ? mod_adapters->geometry_template_count() : 0;
    log_status(
        StatusSeverity::Success,
        "Адаптеры модов (API v2) перезагружены: правил " + std::to_string(total) +
            " (шаблонов геометрии: " + std::to_string(geom) + ")");
}

std::filesystem::path AppState::user_plugins_dir() const {
    const auto cfg_dir = resolve_settings_file_path().parent_path();
    if (cfg_dir.empty()) {
        return {};
    }
    return cfg_dir / "plugins";
}

void AppState::reload_lua_plugins_from_disk() {
    auto fresh_lua = std::make_shared<mmep::mod_codecs::LuaPluginRegistry>();
    std::unordered_set<std::string> disabled(
        settings.disabled_lua_plugins.begin(),
        settings.disabled_lua_plugins.end());

    // Пользовательская папка plugins/ имеет приоритет (загружается первой, предотвращая дубли)
    const auto udir = user_plugins_dir();
    if (!udir.empty()) {
        (void)fresh_lua->load_from_directory(udir, disabled);
    }
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        const auto bdir = mmep::io::path_from_utf8(base) / "plugins";
        std::error_code ec1, ec2;
        if (udir.empty() || !std::filesystem::equivalent(bdir, udir, ec1) || ec1) {
            (void)ec2;
            (void)fresh_lua->load_from_directory(bdir, disabled);
        }
    }

    lua_plugins = fresh_lua;
    mod_codecs_registry = mmep::mod_codecs::build_codec_registry_with_lua(std::move(fresh_lua));
    mesh_options.mod_codecs = mod_codecs_registry.get();
    lua_plugin_delete_confirm_id.clear();
    if (selected_lua_plugin_idx >= static_cast<int>(lua_plugins->total_plugin_count())) {
        selected_lua_plugin_idx = static_cast<int>(lua_plugins->total_plugin_count()) - 1;
    }
}

void AppState::reload_lua_plugins() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    cancel_and_join_map_worker();
    reload_lua_plugins_from_disk();
    ++vfs_generation;
    reset_editor_asset_caches();
    refresh_views_after_vfs_change();

    const std::size_t total = lua_plugins ? lua_plugins->total_plugin_count() : 0;
    const std::size_t active = lua_plugins ? lua_plugins->active_plugin_count() : 0;
    log_status(
        StatusSeverity::Success,
        "Плагины MMEP (Lua 5.4) перезагружены: активно " + std::to_string(active) +
            " из " + std::to_string(total));
}

void AppState::set_lua_plugin_enabled(std::string_view plugin_id, bool enabled) {
    if (plugin_id.empty()) return;
    auto& dis = settings.disabled_lua_plugins;
    const std::string pid(plugin_id);
    if (enabled) {
        std::erase(dis, pid);
    } else if (std::find(dis.begin(), dis.end(), pid) == dis.end()) {
        dis.push_back(pid);
    }
    save_settings();
    reload_lua_plugins();
}

void AppState::set_all_lua_plugins_enabled(bool enabled) {
    if (!lua_plugins) return;
    settings.disabled_lua_plugins.clear();
    if (!enabled) {
        for (const auto& p : lua_plugins->plugins()) {
            settings.disabled_lua_plugins.push_back(p.id);
        }
    }
    save_settings();
    reload_lua_plugins();
}

void AppState::import_lua_plugin_files(const std::vector<std::filesystem::path>& paths) {
    if (paths.empty()) return;
    const auto udir = user_plugins_dir();
    if (udir.empty()) {
        log_status(StatusSeverity::Error, "Не удалось определить папку plugins/ для установки плагинов.");
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(udir, ec);
    if (ec) {
        log_status(StatusSeverity::Error, "Не удалось создать папку plugins/: " + ec.message());
        return;
    }

    std::size_t copied = 0;
    for (const auto& src : paths) {
        std::string ext = mmep::io::path_to_utf8(src.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (ext != ".lua") {
            log_status(StatusSeverity::Warning, "Пропущен файл (ожидается .lua): " + mmep::io::path_to_utf8(src.filename()));
            continue;
        }
        auto bytes_res = mmep::io::read_file_bytes(src, mmep::mod_codecs::LuaPluginRegistry::kMaxPluginFileBytes);
        if (!bytes_res) {
            log_status(StatusSeverity::Error, "Не удалось прочитать плагин " + mmep::io::path_to_utf8(src.filename()) + ": " + bytes_res.error().message);
            continue;
        }
        const auto dst = udir / src.filename();
        auto wr = mmep::io::write_file_atomic_durable(dst, bytes_res.value());
        if (!wr) {
            log_status(StatusSeverity::Error, "Не удалось установить плагин " + mmep::io::path_to_utf8(src.filename()) + ": " + wr.error().message);
            continue;
        }
        const std::string stem = mmep::io::path_to_utf8(dst.stem());
        std::erase(settings.disabled_lua_plugins, stem);
        ++copied;
    }

    if (copied > 0) {
        save_settings();
        reload_lua_plugins();
        const std::string msg = "Установлено Lua-плагинов MMEP: " + std::to_string(copied);
        log_status(StatusSeverity::Success, msg);
        show_toast(msg, udir);
    }
}

void AppState::save_starter_lua_plugin_template(const std::filesystem::path& lua_path) {
    if (lua_path.empty()) return;
    std::filesystem::path out_path = lua_path;
    if (!out_path.has_extension()) {
        out_path += ".lua";
    }

    std::vector<std::string> sample_blocks;
    {
        std::lock_guard lock(job.mutex);
        if (job.has_mesh_stats) {
            for (const auto& [bid, cnt] : job.last_mesh_stats.missing_block_counts) {
                (void)cnt;
                sample_blocks.push_back(bid);
                if (sample_blocks.size() >= 12) break;
            }
        }
    }

    const std::string stem = mmep::io::path_to_utf8(out_path.stem());
    const std::string payload = mmep::mod_codecs::generate_starter_lua_plugin_template(
        stem.empty() ? "My Mod Connected Blocks" : stem,
        sample_blocks);

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }
    const auto* raw = reinterpret_cast<const std::uint8_t*>(payload.data());
    auto wr = mmep::io::write_file_atomic_durable(out_path, std::span<const std::uint8_t>(raw, payload.size()));
    if (!wr) {
        log_status(StatusSeverity::Error, "Не удалось сохранить шаблон Lua-плагина: " + wr.error().message);
        return;
    }
    reload_lua_plugins();
    const std::string msg = "Шаблон Lua-плагина сохранён: " + mmep::io::path_to_utf8(out_path.filename());
    log_status(StatusSeverity::Success, msg);
    show_toast(msg, out_path.parent_path());
}

void AppState::delete_lua_plugin_file(std::string_view plugin_id) {
    if (!lua_plugins || plugin_id.empty()) return;
    std::filesystem::path target_path;
    for (const auto& p : lua_plugins->plugins()) {
        if (p.id == plugin_id) {
            target_path = p.file_path;
            break;
        }
    }
    if (target_path.empty()) return;

    const auto udir = user_plugins_dir();
    std::error_code ec1, ec2, ec3;
    const auto u_canon = std::filesystem::weakly_canonical(udir, ec1);
    const auto t_canon = std::filesystem::weakly_canonical(target_path, ec2);
    const auto rel = (!ec1 && !ec2 && !u_canon.empty() && !t_canon.empty())
        ? std::filesystem::relative(t_canon, u_canon, ec3)
        : std::filesystem::path{};
    if (ec1 || ec2 || ec3 || rel.empty() || rel.is_absolute() ||
        mmep::io::path_to_utf8(*rel.begin()) == "..") {
        log_status(
            StatusSeverity::Warning,
            "Удалять через менеджер можно только плагины из пользовательской папки plugins/.");
        return;
    }

    std::error_code rm_ec;
    if (!std::filesystem::remove(t_canon, rm_ec) || rm_ec) {
        log_status(StatusSeverity::Error, "Не удалось удалить плагин: " + rm_ec.message());
        return;
    }
    std::erase(settings.disabled_lua_plugins, std::string(plugin_id));
    save_settings();
    reload_lua_plugins();
    log_status(StatusSeverity::Info, "Плагин удалён: " + std::string(plugin_id));
}

std::filesystem::path AppState::find_lua_skill_doc() const {
    std::vector<std::filesystem::path> candidates;
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        const auto bp = mmep::io::path_from_utf8(base);
        candidates.push_back(bp / "docs" / "MMEP_LUA_SKILL.md");
        candidates.push_back(bp / "MMEP_LUA_SKILL.md");
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec && !cwd.empty()) {
        candidates.push_back(cwd / "docs" / "MMEP_LUA_SKILL.md");
    }
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec) && !ec) {
            return c;
        }
    }
    return {};
}

std::string_view AppState::embedded_lua_skill_markdown() const noexcept {
    return embedded_docs::lua_skill_md();
}

std::string_view AppState::embedded_modding_api_markdown() const noexcept {
    return embedded_docs::modding_api_md();
}

std::filesystem::path AppState::materialize_embedded_doc(bool is_lua_skill) const {
    const std::string fname = is_lua_skill ? "MMEP_LUA_SKILL.md" : "MODDING_API.md";
    std::error_code ec;
    // 1. Prefer on-disk docs/ next to executable or CWD if available
    std::vector<std::filesystem::path> candidates;
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        const auto bp = mmep::io::path_from_utf8(base);
        candidates.push_back(bp / "docs" / fname);
        candidates.push_back(bp / fname);
    }
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec && !cwd.empty()) {
        candidates.push_back(cwd / "docs" / fname);
    }
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec) && !ec) {
            return c;
        }
    }
    // 2. Fallback: write the built-in embedded markdown into user data dir so standalone binaries always work
    const auto pdir = user_plugins_dir();
    const std::filesystem::path docs_dir = pdir.empty()
        ? (std::filesystem::temp_directory_path(ec) / "mmep-docs")
        : (pdir.parent_path() / "docs");
    std::filesystem::create_directories(docs_dir, ec);
    const auto out_path = docs_dir / fname;
    const std::string_view content = is_lua_skill ? embedded_lua_skill_markdown() : embedded_modding_api_markdown();
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(content.data()), content.size());
    if (auto wr = mmep::io::write_file_atomic_durable(out_path, bytes); wr) {
        return out_path;
    }
    return {};
}

void AppState::save_embedded_doc(bool is_lua_skill, const std::filesystem::path& target_path) {
    if (target_path.empty()) return;
    std::filesystem::path out_path = target_path;
    if (!out_path.has_extension()) {
        out_path += ".md";
    }
    const std::string_view content = is_lua_skill ? embedded_lua_skill_markdown() : embedded_modding_api_markdown();
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(content.data()), content.size());
    auto wr = mmep::io::write_file_atomic_durable(out_path, bytes);
    if (!wr) {
        log_status(StatusSeverity::Error, "Не удалось сохранить документ: " + wr.error().message);
        return;
    }
    const std::string msg = "Документация сохранена: " + mmep::io::path_to_utf8(out_path.filename());
    log_status(StatusSeverity::Success, msg);
    show_toast(msg, out_path.parent_path());
}

void AppState::load_asset_profile(const std::filesystem::path& json_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед загрузкой профиля ассетов.");
        return;
    }

    std::ifstream in(json_path, std::ios::binary);
    if (!in) {
        log_status(
            StatusSeverity::Error,
            "Не удалось открыть файл профиля: " + mmep::io::path_to_utf8(json_path));
        return;
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = mmep::assets::parse_asset_profile(buffer.str());
    if (!parsed) {
        log_status(
            StatusSeverity::Error,
            "Ошибка разбора JSON профиля: " + parsed.error().message);
        return;
    }

    asset_profile = std::move(parsed.value());
    if (!asset_profile.vanilla_client_jar.empty()) {
        settings.default_vanilla_client_jar = mmep::io::path_to_utf8(asset_profile.vanilla_client_jar);
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Профиль ассетов загружен: " + mmep::io::path_to_utf8(json_path.filename()));
}

// ============================================================================
// Локальные ресурсы текущей сессии мира (отделены от глобального стека и settings.json)
// ============================================================================

const std::filesystem::path& AppState::effective_vanilla_jar() const noexcept {
    if (session != nullptr && !session_client_jar.empty()) {
        return session_client_jar;
    }
    return asset_profile.vanilla_client_jar;
}

bool AppState::effective_use_programmer_art() const noexcept {
    if (session != nullptr && session_use_programmer_art.has_value()) {
        return *session_use_programmer_art;
    }
    return use_programmer_art;
}

void AppState::set_session_isolate_global_assets(bool isolate) {
    if (session == nullptr || session_isolate_global_assets == isolate) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой ресурсов сессии.");
        return;
    }
    session_isolate_global_assets = isolate;
    mark_session_modified();
    rebuild_vfs();
    log_status(
        StatusSeverity::Info,
        isolate ? "Сессия карты изолирована: используются только локальные моды и ресурспаки этой карты."
                : "Сессия карты объединена с общим стеком модов и ресурспаков.");
}

void AppState::set_session_vanilla_jar(const std::filesystem::path& jar_path) {
    if (session == nullptr) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой client.jar сессии.");
        return;
    }
    session_client_jar = jar_path;
    mark_session_modified();
    rebuild_vfs();
    if (jar_path.empty()) {
        log_status(StatusSeverity::Info, "Для текущей карты возвращён общий client.jar.");
    } else {
        log_status(
            StatusSeverity::Success,
            "Локальный client.jar для этой карты: " + mmep::io::path_to_utf8(jar_path.filename()));
    }
}

void AppState::set_session_programmer_art(std::optional<bool> enabled) {
    if (session == nullptr) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (enabled.has_value() && *enabled) {
        std::error_code ec;
        if (programmer_art_path.empty() || !std::filesystem::is_regular_file(programmer_art_path, ec) || ec) {
            discovered_programmer_art_packs = discover_local_programmer_art_packs();
            if (!discovered_programmer_art_packs.empty()) {
                programmer_art_path = discovered_programmer_art_packs.front();
            } else {
                log_status(
                    StatusSeverity::Warning,
                    "Официальный пак Programmer Art не найден локально. Скачайте любую версию клиента в «Ресурсы → Клиент JAR (Mojang)».");
                return;
            }
        }
    }
    session_use_programmer_art = enabled;
    mark_session_modified();
    rebuild_vfs();
    if (!enabled.has_value()) {
        log_status(StatusSeverity::Info, "Для карты возвращён общий стиль ванильных текстур.");
    } else {
        log_status(
            StatusSeverity::Success,
            *enabled ? "Для этой карты включён Programmer Art (не меняет другие вкладки)."
                     : "Для этой карты выбрана Современная Ванилла (не меняет другие вкладки).");
    }
}

void AppState::apply_instance_assets_to_session(
    const mmep::assets::DiscoveredInstance& inst,
    bool isolate_global) {
    if (session == nullptr) {
        apply_instance_assets(inst);
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой ресурсов сессии.");
        return;
    }

    auto prof = mmep::assets::build_profile_from_instance(inst);
    local_mods = std::move(prof.mods);
    local_resource_packs = std::move(prof.resource_packs);
    for (std::size_t i = 0; i < local_mods.size(); ++i) {
        local_mods[i].id = "lmod:" + std::to_string(i) + ":" + local_mods[i].display_name;
    }
    for (std::size_t i = 0; i < local_resource_packs.size(); ++i) {
        local_resource_packs[i].id = "lrp:" + std::to_string(i) + ":" + local_resource_packs[i].display_name;
    }
    if (!prof.vanilla_client_jar.empty()) {
        session_client_jar = prof.vanilla_client_jar;
    }
    session_isolate_global_assets = isolate_global;
    selected_local_mod_idx = -1;
    mark_session_modified();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "В сессию карты подключена сборка «" + inst.name + "» (" +
            std::to_string(local_mods.size()) + " модов, " +
            std::to_string(local_resource_packs.size()) + " паков" +
            (isolate_global ? ", изоляция от общих ВКЛ" : "") + ").");
}

void AppState::clear_session_assets() {
    if (session == nullptr) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods.clear();
    local_resource_packs.clear();
    session_isolate_global_assets = false;
    session_client_jar.clear();
    session_use_programmer_art.reset();
    selected_local_mod_idx = -1;
    mark_session_modified();
    rebuild_vfs();
    log_status(StatusSeverity::Info, "Локальные ресурсы сессии сброшены (используется общий стек).");
}

void AppState::add_local_mod_source(const std::filesystem::path& path) {
    add_local_mod_sources_batch({path});
}

void AppState::add_local_mod_sources_batch(const std::vector<std::filesystem::path>& paths) {
    if (session == nullptr || paths.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::size_t added = 0;
    std::string last_fname;
    for (const auto& path : paths) {
        if (path.empty()) {
            continue;
        }
        std::error_code ec;
        const auto norm = std::filesystem::weakly_canonical(path, ec);
        const auto& final_p = ec ? path : norm;
        bool dup = false;
        for (const auto& existing : local_mods) {
            if (existing.path == final_p) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        const std::string fname = mmep::io::path_to_utf8(final_p.filename());
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(local_mods, "lmod", fname);
        desc.display_name = fname;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = final_p;
        desc.enabled = true;
        desc.order_in_layer = static_cast<int>(local_mods.size());
        local_mods.push_back(std::move(desc));
        last_fname = fname;
        ++added;
    }
    if (added == 0) {
        return;
    }
    mark_session_modified();
    rebuild_vfs();
    if (added == 1) {
        log_status(StatusSeverity::Success, "Локальный мод карты добавлен: " + last_fname);
    } else {
        log_status(
            StatusSeverity::Success,
            "Локальные моды карты добавлены: +" + std::to_string(added) +
                " (всего: " + std::to_string(local_mods.size()) + ")");
    }
}

void AppState::add_local_mods_from_directory(const std::filesystem::path& dir_path) {
    if (session == nullptr || dir_path.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        return;
    }
    std::size_t added = 0;
    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        dir_path, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        const auto& entry = *it;
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) {
            continue;
        }
        const std::string fname = mmep::io::path_to_utf8(entry.path().filename());
        std::string lower = fname;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (!lower.ends_with(".jar") && !lower.ends_with(".zip")) {
            continue;
        }
        const auto norm = std::filesystem::weakly_canonical(entry.path(), ec);
        const auto& final_p = ec ? entry.path() : norm;
        bool dup = false;
        for (const auto& ex : local_mods) {
            if (ex.path == final_p) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(local_mods, "lmod", fname);
        desc.display_name = fname;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = final_p;
        desc.enabled = true;
        desc.order_in_layer = static_cast<int>(local_mods.size());
        local_mods.push_back(std::move(desc));
        ++added;
    }
    if (added > 0) {
        mark_session_modified();
        rebuild_vfs();
        log_status(
            StatusSeverity::Success,
            "Локальные моды карты добавлены из папки: +" + std::to_string(added));
    }
}

void AppState::add_local_resource_pack_source(const std::filesystem::path& path) {
    add_local_resource_pack_sources_batch({path});
}

void AppState::add_local_resource_pack_sources_batch(const std::vector<std::filesystem::path>& paths) {
    if (session == nullptr || paths.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::size_t added = 0;
    std::string last_fname;
    for (const auto& path : paths) {
        if (path.empty()) {
            continue;
        }
        std::error_code ec;
        const auto norm = std::filesystem::weakly_canonical(path, ec);
        const auto& final_p = ec ? path : norm;
        bool dup = false;
        for (const auto& existing : local_resource_packs) {
            if (existing.path == final_p) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        const std::string fname = mmep::io::path_to_utf8(final_p.filename());
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(local_resource_packs, "lrp", fname);
        desc.display_name = fname;
        desc.layer = mmep::assets::SourceLayer::ResourcePack;
        desc.path = final_p;
        desc.enabled = true;
        local_resource_packs.insert(local_resource_packs.begin(), std::move(desc));
        last_fname = fname;
        ++added;
    }
    if (added == 0) {
        return;
    }
    mark_session_modified();
    rebuild_vfs();
    if (added == 1) {
        log_status(StatusSeverity::Success, "Локальный ресурспак карты добавлен: " + last_fname);
    } else {
        log_status(StatusSeverity::Success, "Локальные ресурспаки карты добавлены: +" + std::to_string(added));
    }
}

void AppState::set_local_mod_enabled(std::size_t idx, bool enabled) {
    if (idx >= local_mods.size() || local_mods[idx].enabled == enabled) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods[idx].enabled = enabled;
    mark_session_modified();
    rebuild_vfs();
}

void AppState::move_local_mod(std::size_t idx, int delta) {
    if (idx >= local_mods.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(local_mods.size())) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::swap(local_mods[idx], local_mods[static_cast<std::size_t>(target)]);
    for (std::size_t i = 0; i < local_mods.size(); ++i) {
        local_mods[i].order_in_layer = static_cast<int>(i);
    }
    if (selected_local_mod_idx == static_cast<int>(idx)) {
        selected_local_mod_idx = target;
    }
    mark_session_modified();
    rebuild_vfs();
}

void AppState::remove_local_mod(std::size_t idx) {
    if (idx >= local_mods.size()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods.erase(local_mods.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_local_mod_idx >= static_cast<int>(local_mods.size())) {
        selected_local_mod_idx = static_cast<int>(local_mods.size()) - 1;
    }
    mark_session_modified();
    rebuild_vfs();
}

void AppState::clear_local_mods() {
    if (local_mods.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods.clear();
    selected_local_mod_idx = -1;
    mark_session_modified();
    rebuild_vfs();
}

void AppState::set_local_resource_pack_enabled(std::size_t idx, bool enabled) {
    if (idx >= local_resource_packs.size() || local_resource_packs[idx].enabled == enabled) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_resource_packs[idx].enabled = enabled;
    mark_session_modified();
    rebuild_vfs();
}

void AppState::move_local_resource_pack(std::size_t idx, int delta) {
    if (idx >= local_resource_packs.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(local_resource_packs.size())) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::swap(
        local_resource_packs[idx],
        local_resource_packs[static_cast<std::size_t>(target)]);
    mark_session_modified();
    rebuild_vfs();
}

void AppState::remove_local_resource_pack(std::size_t idx) {
    if (idx >= local_resource_packs.size()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_resource_packs.erase(local_resource_packs.begin() + static_cast<std::ptrdiff_t>(idx));
    mark_session_modified();
    rebuild_vfs();
}

std::string AppState::infer_world_mc_version_id() const {
    if (session == nullptr) {
        return {};
    }

    auto normalize_ver_label = [](std::string s) -> std::string {
        auto trim = [](std::string& v) {
            while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
            while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
        };
        trim(s);
        if (s.empty()) {
            return {};
        }
        auto replace_all_ci = [](std::string& target, std::string_view from_lower, std::string_view to) {
            for (;;) {
                std::string low = to_lower_ascii(target);
                const std::size_t pos = low.find(from_lower);
                if (pos == std::string::npos) {
                    break;
                }
                target.replace(pos, from_lower.size(), to);
            }
        };
        replace_all_ci(s, " snapshot ", "-snapshot-");
        replace_all_ci(s, " pre-release ", "-pre");
        replace_all_ci(s, " release candidate ", "-rc");
        trim(s);

        // Отсекаем описательные диапазоны вроде "1.20.x", "26.4+ (Snapshot)", "1.2 – 1.8.9",
        // но РАЗРЕШАЕМ реальные версии Mojang с пробелами вроде "3D Shareware v1.34"!
        if (s.find(" – ") != std::string::npos || s.find(" - ") != std::string::npos ||
            s.find('+') != std::string::npos || s.find('(') != std::string::npos ||
            s.find(')') != std::string::npos || s.find("...") != std::string::npos) {
            return {};
        }
        // Отсекаем суффикс ".x" (например "1.20.x")
        if (s.find(".x") != std::string::npos || s.find(".X") != std::string::npos) {
            return {};
        }
        bool has_digit = false;
        for (unsigned char c : s) {
            if (std::isdigit(c)) {
                has_digit = true;
            } else if (!(std::isalpha(c) || c == '.' || c == '-' || c == '_' || c == ' ')) {
                return {};
            }
        }
        if (!has_digit || s == "26.4-snapshot") {
            return {};
        }
        return s;
    };

    if (std::string v = normalize_ver_label(world_summary.mc_version_label); !v.empty()) {
        return v;
    }

    const std::int32_t dv = (world_summary.data_version > 0)
        ? world_summary.data_version
        : session->world_data_version();
    switch (dv) {
        case 5141: return "26.4.1";
        case 5136: return "26.4";
        case 5120: return "26.4-snapshot-2";
        case 5119: return "26.4-snapshot-1";
        case 5023: return "26.3";
        case 4903: return "26.2";
        case 4790: return "26.1.2";
        case 4440: return "1.21.8";
        case 4189: return "1.21.4";
        case 3955: return "1.21.1";
        case 3839: return "1.20.6";
        case 3700: return "1.20.4";
        case 3465: return "1.20.1";
        case 3337: return "1.19.4";
        case 2975: return "1.18.2";
        case 2586: return "1.16.5";
        case 1343: return "1.12.2";
        default:   return {};
    }
}

std::vector<MissingModReport> AppState::compute_missing_mods_report() const {
    std::vector<MissingModReport> out;
    if (session == nullptr) {
        return out;
    }

    auto extract_non_vanilla_ns = [](std::string_view block_id) -> std::string {
        const std::size_t colon = block_id.find(':');
        if (colon == std::string_view::npos || colon == 0) {
            return {};
        }
        std::string ns = to_lower_ascii(block_id.substr(0, colon));
        if (ns.empty() || ns == "minecraft" || ns == "legacy" || ns == "realms" || ns == "vanilla") {
            return {};
        }
        return ns;
    };

    std::map<std::string, MissingModReport> by_ns;
    std::map<std::string, std::set<std::string>> unique_ids_by_ns;

    auto push_sample = [](MissingModReport& rep, const std::string& block_id) {
        if (rep.sample_blocks.size() >= 5) {
            return;
        }
        if (std::find(rep.sample_blocks.begin(), rep.sample_blocks.end(), block_id) == rep.sample_blocks.end()) {
            rep.sample_blocks.push_back(block_id);
        }
    };

    // 1. Заявленные моды из level.dat (DataPacks/Enabled и FML/ModList)
    for (const auto& raw_id : world_summary.declared_mod_ids) {
        const std::string ns = to_lower_ascii(raw_id);
        if (ns.empty() || ns == "minecraft" || ns == "vanilla" || ns == "realms" || ns == "legacy") {
            continue;
        }
        auto& rep = by_ns[ns];
        rep.mod_namespace = ns;
        rep.declared_in_level_dat = true;
    }

    // 2. Все неванильные пространства имён из загруженных чанков сессии (BlockStateInterner)
    const auto& interner = session->block_interner();
    const std::size_t n_states = interner.size();
    for (std::size_t i = 0; i < n_states; ++i) {
        const auto& bs = interner.get(static_cast<mmep::world::RuntimeStateId>(i));
        const std::string ns = extract_non_vanilla_ns(bs.id);
        if (ns.empty()) {
            continue;
        }
        unique_ids_by_ns[ns].insert(bs.id);
        auto& rep = by_ns[ns];
        rep.mod_namespace = ns;
        push_sample(rep, bs.id);
    }
    for (auto& [ns, ids] : unique_ids_by_ns) {
        by_ns[ns].unique_ids = ids.size();
    }

    // 3. Недостающие модели блоков из последней 3D-сцены (Mesher missing_block_counts)
    std::map<std::string, std::size_t> missing_snapshot;
    {
        std::lock_guard lock(job.mutex);
        if (job.has_mesh_stats) {
            missing_snapshot = job.last_mesh_stats.missing_block_counts;
        }
    }
    for (const auto& [block_id, cnt] : missing_snapshot) {
        const std::string ns = extract_non_vanilla_ns(block_id);
        if (ns.empty()) {
            continue;
        }
        auto& rep = by_ns[ns];
        rep.mod_namespace = ns;
        rep.missing_blocks += cnt;
        push_sample(rep, block_id);
    }

    // 4. Сверка со смонтированными пространствами имён в Asset VFS
    for (auto& [ns, rep] : by_ns) {
        rep.mounted_in_vfs = vfs_mounted_namespaces.contains(ns);
        if (!rep.mounted_in_vfs || rep.missing_blocks > 0) {
            out.push_back(std::move(rep));
        }
    }

    std::sort(out.begin(), out.end(), [](const MissingModReport& a, const MissingModReport& b) {
        const bool a_dp = a.is_datapack_or_server_only();
        const bool b_dp = b.is_datapack_or_server_only();
        if (a_dp != b_dp) return !a_dp && b_dp; // Реальные недостающие клиентские моды всегда выше 0-блоковых датапаков!
        if (a.missing_blocks != b.missing_blocks) return a.missing_blocks > b.missing_blocks;
        if (a.mounted_in_vfs != b.mounted_in_vfs) return !a.mounted_in_vfs && b.mounted_in_vfs;
        if (a.unique_ids != b.unique_ids) return a.unique_ids > b.unique_ids;
        if (a.declared_in_level_dat != b.declared_in_level_dat) return a.declared_in_level_dat && !b.declared_in_level_dat;
        return a.mod_namespace < b.mod_namespace;
    });
    return out;
}

const std::vector<MissingModReport>& AppState::cached_missing_mods_report() const {
    MissingModsCacheKey key{};
    key.session_ptr = session.get();
    key.interner_size = (session != nullptr) ? session->block_interner().size() : 0;
    key.vfs_gen = vfs_generation;
    key.declared_count = world_summary.declared_mod_ids.size();
    {
        std::lock_guard lock(job.mutex);
        if (job.has_mesh_stats) {
            key.missing_total = job.last_mesh_stats.missing_model_blocks;
            key.missing_unique = job.last_mesh_stats.missing_block_counts.size();
        }
    }
    if (!missing_mods_cache_valid_ || !(key == missing_mods_cache_key_)) {
        missing_mods_cache_ = compute_missing_mods_report();
        missing_mods_cache_key_ = key;
        missing_mods_cache_valid_ = true;
    }
    return missing_mods_cache_;
}

void AppState::open_modrinth_for_resource_packs(bool target_session) {
    modrinth.project_type = mmep::net::ModrinthProjectType::ResourcePack;
    modrinth.category_idx = 0;
    modrinth.offset = 0;
    modrinth.append_next_results = false;
    modrinth.mount_into_session = (target_session && session != nullptr);
    if (modrinth.game_version.empty() && session != nullptr) {
        modrinth.game_version = infer_world_mc_version_id();
    }
    set_studio_workspace(StudioWorkspace::Resources, 4);
    start_modrinth_search();
}

void AppState::open_modrinth_for_missing_mod(std::string_view mod_namespace, bool target_session) {
    modrinth.project_type = mmep::net::ModrinthProjectType::Mod;
    std::string q(mod_namespace);
    std::replace(q.begin(), q.end(), '_', ' ');
    modrinth.query = std::move(q);
    modrinth.loader_idx = 0;
    modrinth.category_idx = 0;
    modrinth.offset = 0;
    modrinth.append_next_results = false;
    modrinth.mount_into_session = (target_session && session != nullptr);
    if (session != nullptr) {
        if (const std::string ver = infer_world_mc_version_id(); !ver.empty()) {
            modrinth.game_version = ver;
        }
    }
    set_studio_workspace(StudioWorkspace::Resources, 4);
    start_modrinth_search();
}


} // namespace mmep::desktop
