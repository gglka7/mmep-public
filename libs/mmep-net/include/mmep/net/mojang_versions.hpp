// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/net/http_client.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::net {

inline constexpr std::string_view kMojangManifestUrl =
    "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";
inline constexpr std::string_view kMojangLauncherMetaManifestUrl =
    "https://launchermeta.mojang.com/mc/game/version_manifest_v2.json";
inline constexpr std::string_view kPrismMetaMinecraftIndexUrl =
    "https://meta.prismlauncher.org/v1/net.minecraft/index.json";
inline constexpr std::string_view kPrismMetaMinecraftBaseUrl =
    "https://meta.prismlauncher.org/v1/net.minecraft/";
inline constexpr std::string_view kFrozenMojangLatestRelease = "26.4.1";

enum class ManifestSource {
    LiveMojangPiston = 0,
    MirrorLauncherMeta,
    MirrorPrismMeta,
    LocalDiskCache,
    FrozenBuildSnapshot,
};

[[nodiscard]] std::string_view manifest_source_name(ManifestSource source) noexcept;

struct MojangVersionEntry {
    std::string id;
    std::string type;         // "release", "snapshot", "old_beta", "old_alpha"
    std::string url;
    std::string release_time; // ISO-8601 UTC timestamp
    std::string sha1;
    std::string direct_client_url;  // Optional direct Mojang CDN client.jar fallback URL
    std::string direct_client_sha1; // Mandatory SHA-1 when using direct_client_url
};

struct ManifestFetchResult {
    std::vector<MojangVersionEntry> versions;
    ManifestSource source = ManifestSource::LiveMojangPiston;
    std::string diagnostic_note;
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

[[nodiscard]] io::Result<std::vector<MojangVersionEntry>> parse_prism_meta_index(
    std::string_view json_text);

// Build-time frozen catalog of official Mojang CDN URLs + SHA-1 hashes (1.12.2 .. 26.4.1).
// Contains metadata only (0 bytes of Mojang binaries or assets).
[[nodiscard]] std::vector<MojangVersionEntry> frozen_mojang_manifest_entries();
[[nodiscard]] std::optional<MojangVersionEntry> find_frozen_mojang_entry(std::string_view version_id);

[[nodiscard]] io::Result<std::vector<MojangVersionEntry>> load_cached_mojang_manifest(
    const std::filesystem::path& cache_file);
[[nodiscard]] io::Result<bool> save_cached_mojang_manifest(
    const std::filesystem::path& cache_file,
    const std::vector<MojangVersionEntry>& entries);

[[nodiscard]] std::vector<MojangVersionEntry> filter_and_sort_versions(
    const std::vector<MojangVersionEntry>& all_versions,
    const VersionFilterOptions& options);

// Network operations (only invoked on explicit user action)
// Resilient manifest fetch: Live Piston Meta -> LauncherMeta mirror -> Prism Meta mirror ->
// local disk cache -> build-time frozen catalog (never fails completely).
[[nodiscard]] ManifestFetchResult fetch_mojang_manifest_resilient(
    const std::filesystem::path& cache_file = {},
    const HttpOptions& http_options = {});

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
