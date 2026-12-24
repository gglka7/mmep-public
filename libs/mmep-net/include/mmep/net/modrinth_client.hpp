// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/net/http_client.hpp"
#include "mmep/net/mojang_versions.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::net {

inline constexpr std::string_view kModrinthApiBaseUrl = "https://api.modrinth.com/v2";

enum class ModrinthProjectType {
    Any = 0,
    Mod,
    ResourcePack,
    Modpack,
};

enum class ModrinthSortIndex {
    Relevance = 0,
    Downloads,
    Follows,
    Newest,
    Updated,
};

[[nodiscard]] std::string_view modrinth_project_type_facet(ModrinthProjectType type) noexcept;
[[nodiscard]] std::string_view modrinth_sort_index_str(ModrinthSortIndex index) noexcept;

struct ModrinthSearchQuery {
    std::string query;
    ModrinthProjectType project_type = ModrinthProjectType::Mod;
    std::string game_version; // Optional Minecraft version, e.g. "1.20.1"
    std::string loader;       // Optional loader, e.g. "fabric", "forge", "neoforge", "quilt"
    std::string category;     // Optional Modrinth category slug, e.g. "16x", "vanilla-like", "decoration"
    ModrinthSortIndex sort = ModrinthSortIndex::Relevance;
    std::uint32_t limit = 20;
    std::uint32_t offset = 0;
};

struct ModrinthProjectHit {
    std::string project_id;
    std::string slug;
    std::string project_type; // "mod", "resourcepack", "modpack", ...
    std::string title;
    std::string description;
    std::string author;
    std::uint64_t downloads = 0;
    std::string latest_version;
    std::vector<std::string> versions;
    std::vector<std::string> categories;
    std::string icon_url;
};

struct ModrinthSearchResult {
    std::vector<ModrinthProjectHit> hits;
    std::uint32_t offset = 0;
    std::uint32_t limit = 0;
    std::uint32_t total_hits = 0;
};

struct ModrinthVersionFile {
    std::string filename;
    std::string url;
    std::string sha512;
    std::string sha1;
    std::uint64_t size = 0;
    bool primary = false;
};

struct ModrinthDependency {
    std::string version_id;
    std::string project_id;
    std::string file_name;
    std::string dependency_type; // "required", "optional", "incompatible", "embedded"
};

struct ModrinthVersion {
    std::string id;
    std::string project_id;
    std::string name;
    std::string version_number;
    std::string version_type; // "release", "beta", "alpha"
    std::string date_published;
    std::vector<std::string> game_versions;
    std::vector<std::string> loaders;
    std::vector<ModrinthVersionFile> files;
    std::vector<ModrinthDependency> dependencies;

    [[nodiscard]] const ModrinthVersionFile* primary_file() const noexcept;
    [[nodiscard]] std::size_t required_dependency_count() const noexcept;
};

// Modrinth .mrpack (modrinth.index.json) data model
struct MrpackFileEntry {
    std::string path; // Relative path inside instance dir (e.g. "mods/foo.jar")
    std::string sha512;
    std::string sha1;
    std::uint64_t file_size = 0;
    std::string env_client; // "required", "optional", "unsupported", or empty
    std::string env_server;
    std::vector<std::string> downloads;
};

struct MrpackIndex {
    int format_version = 1;
    std::string game;
    std::string version_id;
    std::string name;
    std::string summary;
    std::unordered_map<std::string, std::string> dependencies;
    std::vector<MrpackFileEntry> files;
};

struct MrpackInstallResult {
    MrpackIndex index;
    std::filesystem::path install_dir;
    std::vector<std::filesystem::path> downloaded_files;
    std::vector<std::filesystem::path> cached_files;
    std::vector<std::filesystem::path> extracted_overrides;
    std::vector<std::filesystem::path> mod_jars;
    std::vector<std::filesystem::path> resource_packs;
    std::size_t skipped_server_only = 0;
};

// Pure offline helpers (URL encoding, query builders, JSON parsers, security sanitizers)
[[nodiscard]] std::string url_encode(std::string_view input);

[[nodiscard]] bool is_safe_http_url(std::string_view url) noexcept;

[[nodiscard]] io::Result<std::filesystem::path> sanitize_mrpack_relative_path(
    std::string_view rel_path);

[[nodiscard]] std::string build_modrinth_search_url(
    const ModrinthSearchQuery& query,
    std::string_view api_base = kModrinthApiBaseUrl);

[[nodiscard]] std::string build_modrinth_versions_url(
    std::string_view project_id_or_slug,
    std::string_view game_version = {},
    std::string_view loader = {},
    std::string_view api_base = kModrinthApiBaseUrl);

[[nodiscard]] io::Result<ModrinthSearchResult> parse_modrinth_search_response(
    std::string_view json_text);

[[nodiscard]] io::Result<std::vector<ModrinthVersion>> parse_modrinth_versions_response(
    std::string_view json_text);

[[nodiscard]] io::Result<ModrinthVersion> parse_modrinth_version_response(
    std::string_view json_text);

[[nodiscard]] io::Result<MrpackIndex> parse_mrpack_index(
    std::string_view json_text);

// Extracts overrides/ and client-overrides/ from a .mrpack ZIP archive into target_dir,
// enforcing strict zip-slip protection and letting client-overrides/ win over overrides/.
[[nodiscard]] io::Result<std::vector<std::filesystem::path>> extract_mrpack_overrides(
    const io::ZipArchive& zip,
    const std::filesystem::path& target_dir);

// Network operations (only invoked on explicit user action)
[[nodiscard]] io::Result<ModrinthSearchResult> search_modrinth(
    const ModrinthSearchQuery& query,
    const HttpOptions& http_options = {});

[[nodiscard]] io::Result<std::vector<ModrinthVersion>> fetch_modrinth_versions(
    std::string_view project_id_or_slug,
    std::string_view game_version = {},
    std::string_view loader = {},
    const HttpOptions& http_options = {});

[[nodiscard]] io::Result<ModrinthVersion> fetch_modrinth_version_by_id(
    std::string_view version_id,
    const HttpOptions& http_options = {});

// Downloads a Modrinth version file into dest_dir/<sanitized filename> with mandatory
// SHA-512 verification (fallback SHA-1 if SHA-512 absent). Reuses cached file on hash match.
[[nodiscard]] io::Result<std::filesystem::path> download_modrinth_file(
    const ModrinthVersionFile& file,
    const std::filesystem::path& dest_dir,
    bool* was_cached = nullptr,
    const ProgressCallback& on_progress = {},
    const HttpOptions& http_options = {});

// Installs a .mrpack archive into install_dir:
// 1. Parses modrinth.index.json
// 2. Downloads client-compatible files[] with SHA-512 verification (trying mirrors)
// 3. Extracts overrides/ and client-overrides/ safely
// 4. Collects resulting mod JARs and resource pack paths for immediate AssetVfs mounting
[[nodiscard]] io::Result<MrpackInstallResult> install_mrpack_archive(
    const std::filesystem::path& mrpack_path,
    const std::filesystem::path& install_dir,
    const StatusCallback& on_status = {},
    const ProgressCallback& on_progress = {},
    const HttpOptions& http_options = {});

} // namespace mmep::net
