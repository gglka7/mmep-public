// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_modrinth.hpp"
#include "cli_utils.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/net/modrinth_client.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace mmep::cli {
namespace {

std::optional<net::ModrinthProjectType> parse_project_type(std::string_view s) {
    const std::string low = to_lower_ascii(s);
    if (low == "mod")          return net::ModrinthProjectType::Mod;
    if (low == "resourcepack") return net::ModrinthProjectType::ResourcePack;
    if (low == "modpack")      return net::ModrinthProjectType::Modpack;
    if (low == "any")          return net::ModrinthProjectType::Any;
    return std::nullopt;
}

} // namespace

int cmd_modrinth_search(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            std::cout << "Usage: mmep-cli modrinth-search [query] [--type mod|resourcepack|modpack|any] [--mc <ver>] [--loader <loader>] [--limit <1..100>]\n";
            return 0;
        }
    }
    net::ModrinthSearchQuery q;
    q.project_type = net::ModrinthProjectType::Mod;
    q.limit = 15;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--type" && i + 1 < argc) {
            auto pt = parse_project_type(argv[++i]);
            if (!pt) {
                spdlog::error("Invalid --type '{}' (expected mod|resourcepack|modpack|any)", argv[i]);
                return 1;
            }
            q.project_type = *pt;
        } else if (arg == "--mc" && i + 1 < argc) {
            q.game_version = argv[++i];
        } else if (arg == "--loader" && i + 1 < argc) {
            q.loader = argv[++i];
        } else if (arg == "--limit" && i + 1 < argc) {
            std::int32_t lim = 0;
            if (!parse_i32_exact(argv[++i], lim) || lim < 1 || lim > 100) {
                spdlog::error("Invalid --limit value '{}' (expected integer in 1..100)", argv[i]);
                return 1;
            }
            q.limit = static_cast<std::uint32_t>(lim);
        } else if (arg.starts_with('-')) {
            spdlog::error("Unknown option or missing value for modrinth-search: '{}'", arg);
            return 1;
        } else {
            if (!q.query.empty()) {
                q.query.push_back(' ');
            }
            q.query.append(arg);
        }
    }

    auto res = net::search_modrinth(q);
    if (!res) {
        spdlog::error("Modrinth search failed: {}", res.error().message);
        return 1;
    }

    nlohmann::json hits = nlohmann::json::array();
    for (const auto& h : res.value().hits) {
        hits.push_back({
            {"project_id", h.project_id},
            {"slug", h.slug},
            {"project_type", h.project_type},
            {"title", h.title},
            {"author", h.author},
            {"downloads", h.downloads},
            {"description", h.description},
        });
    }

    nlohmann::json out = {
        {"total_hits", res.value().total_hits},
        {"shown", res.value().hits.size()},
        {"hits", std::move(hits)},
    };
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

int cmd_modrinth_download(int argc, char** argv) {
    auto print_help = []() {
        std::cout << "Usage: mmep-cli modrinth-download <slug-or-id> [--out-dir <dir>] [--mc <ver>] [--loader <loader>]\n";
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

    const std::string project = argv[2];
    if (project.empty() || project.starts_with('-')) {
        spdlog::error("Missing or invalid <slug-or-id>: '{}'", project);
        print_help();
        return 1;
    }
    std::filesystem::path out_dir = "modrinth-downloads";
    std::string mc_ver;
    std::string loader;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--out-dir cannot be empty");
                return 1;
            }
            out_dir = io::path_from_utf8(v);
        } else if (arg == "--mc" && i + 1 < argc) {
            mc_ver = argv[++i];
        } else if (arg == "--loader" && i + 1 < argc) {
            loader = argv[++i];
        } else {
            spdlog::error("Unknown option or missing value for modrinth-download: '{}'", arg);
            return 1;
        }
    }

    auto versions = net::fetch_modrinth_versions(project, mc_ver, loader);
    if (!versions) {
        spdlog::error("Failed fetching Modrinth versions: {}", versions.error().message);
        return 1;
    }
    if (versions.value().empty()) {
        spdlog::error("No matching Modrinth versions found for '{}'", project);
        return 1;
    }

    const auto& ver = versions.value().front();
    const auto* file = ver.primary_file();
    if (file == nullptr) {
        spdlog::error("Selected version '{}' has no downloadable files", ver.version_number);
        return 1;
    }

    bool cached = false;
    auto dl = net::download_modrinth_file(*file, out_dir, &cached);
    if (!dl) {
        spdlog::error("Modrinth download failed: {}", dl.error().message);
        return 1;
    }

    nlohmann::json out = {
        {"project", project},
        {"version_id", ver.id},
        {"version_number", ver.version_number},
        {"file", io::path_to_utf8(dl.value())},
        {"sha512", file->sha512},
        {"cached", cached},
    };
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

int cmd_install_mrpack(int argc, char** argv) {
    auto print_help = []() {
        std::cout << "Usage: mmep-cli install-mrpack <file.mrpack> [--out-dir <dir>]\n";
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

    const std::string_view mrpack_arg(argv[2]);
    if (mrpack_arg.empty() || mrpack_arg.starts_with('-')) {
        spdlog::error("Missing or invalid <file.mrpack>: '{}'", mrpack_arg);
        print_help();
        return 1;
    }
    const std::filesystem::path mrpack_path = io::path_from_utf8(mrpack_arg);
    std::filesystem::path out_dir = mrpack_path.stem();
    const std::string stem_u8 = io::path_to_utf8(out_dir);
    if (stem_u8.empty() || stem_u8 == "." || stem_u8 == "..") {
        out_dir = "mrpack-install";
    }

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--out-dir cannot be empty");
                return 1;
            }
            out_dir = io::path_from_utf8(v);
        } else {
            spdlog::error("Unknown option or missing value for install-mrpack: '{}'", arg);
            return 1;
        }
    }

    auto res = net::install_mrpack_archive(
        mrpack_path,
        out_dir,
        [](std::string_view status) { spdlog::info("{}", status); });
    if (!res) {
        spdlog::error("install-mrpack failed: {}", res.error().message);
        return 1;
    }

    const auto& inst = res.value();
    nlohmann::json out = {
        {"name", inst.index.name},
        {"version_id", inst.index.version_id},
        {"install_dir", io::path_to_utf8(inst.install_dir)},
        {"downloaded_files", inst.downloaded_files.size()},
        {"cached_files", inst.cached_files.size()},
        {"extracted_overrides", inst.extracted_overrides.size()},
        {"skipped_server_only", inst.skipped_server_only},
        {"mod_jars", inst.mod_jars.size()},
        {"resource_packs", inst.resource_packs.size()},
    };
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

} // namespace mmep::cli
