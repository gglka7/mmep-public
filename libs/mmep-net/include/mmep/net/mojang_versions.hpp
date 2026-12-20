// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/net/http_client.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::net {

inline constexpr std::string_view kMojangManifestUrl =
    "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";

struct MojangVersionEntry {
    std::string id;
    std::string type;         // "release", "snapshot", "old_beta", "old_alpha"
    std::string url;
    std::string release_time; // ISO-8601 UTC timestamp
    std::string sha1;
};

struct VersionFilterOptions {
    std::string search_query; // Supports normalized queries like "1164" or "1 20 1" -> "1.20.1"
    bool show_releases = true;
    bool show_snapshots = false;
    bool show_betas = false;
    bool show_alphas = false;
    bool show_others = false;
    bool newest_first = true;
};

struct InstalledVersionResult {
    std::string version_id;
    std::filesystem::path version_dir;
    std::filesystem::path client_jar;
    std::filesystem::path ru_lang_json;
    std::filesystem::path programmer_art_zip;
    bool client_was_cached = false;
    bool ru_lang_installed = false;
    bool programmer_art_installed = false;
};

using StatusCallback = std::function<void(std::string_view status_text)>;

// Offline pure helpers (used by GUI, CLI, and unit tests)
[[nodiscard]] io::Result<std::vector<MojangVersionEntry>> parse_mojang_manifest(
    std::string_view json_text);

[[nodiscard]] std::vector<MojangVersionEntry> filter_and_sort_versions(
    const std::vector<MojangVersionEntry>& all_versions,
    const VersionFilterOptions& options);

// Network operations (only invoked on explicit user action)
[[nodiscard]] io::Result<std::vector<MojangVersionEntry>> fetch_mojang_manifest(
    const HttpOptions& http_options = {});

// Downloads and SHA-1 verifies client.jar (plus ru_ru.json via assetIndex) into <mc_data_dir>/versions/<id>/.
// Reuses existing cached client.jar automatically if SHA-1 already matches.
[[nodiscard]] io::Result<InstalledVersionResult> install_mojang_version(
    const MojangVersionEntry& entry,
    const std::filesystem::path& mc_data_dir,
    const StatusCallback& on_status = {},
    const ProgressCallback& on_progress = {},
    const HttpOptions& http_options = {});

} // namespace mmep::net
