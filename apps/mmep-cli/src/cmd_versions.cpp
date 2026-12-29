// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_versions.hpp"
#include "cli_utils.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/net/mojang_versions.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace mmep::cli {

int cmd_versions(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            std::cout << "Usage: mmep-cli versions [--search <query>] [--snapshots] [--all] [--limit <N>]\n";
            return 0;
        }
    }
    net::VersionFilterOptions opt;
    std::size_t limit = 20;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--search" && i + 1 < argc) {
            opt.search_query = argv[++i];
        } else if (arg == "--snapshots") {
            opt.show_snapshots = true;
        } else if (arg == "--all") {
            opt.show_releases = true;
            opt.show_snapshots = true;
            opt.show_betas = true;
            opt.show_alphas = true;
            opt.show_others = true;
        } else if (arg == "--limit" && i + 1 < argc) {
            const std::string_view sv(argv[++i]);
            std::int64_t parsed = 0;
            const auto r = std::from_chars(sv.data(), sv.data() + sv.size(), parsed);
            if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size() || parsed <= 0 || parsed > 100000) {
                spdlog::error("Invalid --limit value '{}' (must be integer in 1..100000)", sv);
                return 1;
            }
            limit = static_cast<std::size_t>(parsed);
        } else {
            spdlog::error("Unknown option or missing value for versions: '{}'", arg);
            return 1;
        }
    }

    auto manifest = net::fetch_mojang_manifest();
    if (!manifest) {
        spdlog::error("Failed fetching Mojang manifest: {}", manifest.error().message);
        return 1;
    }

    const auto filtered = net::filter_and_sort_versions(manifest.value(), opt);
    const std::size_t count = std::min(filtered.size(), limit);

    nlohmann::json arr = nlohmann::json::array();
    for (std::size_t i = 0; i < count; ++i) {
        arr.push_back({
            {"id", filtered[i].id},
            {"type", filtered[i].type},
            {"release_time", filtered[i].release_time}
        });
    }

    nlohmann::json out = {
        {"total_matched", filtered.size()},
        {"shown", count},
        {"versions", std::move(arr)}
    };
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

int cmd_install_version(int argc, char** argv) {
    auto print_help = []() {
        std::cout << "Usage: mmep-cli install-version <version_id> [--data-dir <mc-data-dir>]\n";
    };
    if (argc < 3) {
        print_help();
        return 1;
    }
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            print_help();
            return 0;
        }
    }

    const std::string target_id = argv[2];
    if (target_id.empty() || target_id.starts_with('-')) {
        spdlog::error("Missing or invalid <version_id>: '{}'", target_id);
        print_help();
        return 1;
    }
    std::filesystem::path data_dir = "mc-data";

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--data-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--data-dir cannot be empty");
                return 1;
            }
            data_dir = io::path_from_utf8(v);
        } else {
            spdlog::error("Unknown option or missing value for install-version: '{}'", arg);
            return 1;
        }
    }

    spdlog::info("Note: Mojang assets are downloaded directly from official Mojang servers for local use under Minecraft EULA.");

    auto manifest = net::fetch_mojang_manifest();
    if (!manifest) {
        spdlog::error("Failed fetching Mojang manifest: {}", manifest.error().message);
        return 1;
    }

    const net::MojangVersionEntry* found = nullptr;
    for (const auto& entry : manifest.value()) {
        if (entry.id == target_id) {
            found = &entry;
            break;
        }
    }
    if (found == nullptr) {
        spdlog::error("Version '{}' not found in Mojang manifest", target_id);
        return 1;
    }

    int last_pct = -1;
    auto on_status = [](std::string_view status) {
        spdlog::info("{}", status);
    };
    auto on_progress = [&](std::uint64_t now, std::uint64_t total) {
        if (total == 0) {
            return;
        }
        const int pct = static_cast<int>((now * 100ULL) / total);
        if (pct / 20 != last_pct / 20 && pct > last_pct) {
            last_pct = pct;
            spdlog::info("Download progress: {}% ({:.1f} / {:.1f} MiB)",
                         pct,
                         static_cast<double>(now) / (1024.0 * 1024.0),
                         static_cast<double>(total) / (1024.0 * 1024.0));
        }
    };

    auto res = net::install_mojang_version(*found, data_dir, on_status, on_progress);
    if (!res) {
        spdlog::error("Version installation failed: {}", res.error().message);
        return 1;
    }

    const auto& inst = res.value();
    nlohmann::json out = {
        {"version_id", inst.version_id},
        {"client_jar", io::path_to_utf8(inst.client_jar)},
        {"client_was_cached", inst.client_was_cached},
        {"ru_lang_installed", inst.ru_lang_installed}
    };
    if (inst.ru_lang_installed) {
        out["ru_lang_json"] = io::path_to_utf8(inst.ru_lang_json);
    }
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

} // namespace mmep::cli
