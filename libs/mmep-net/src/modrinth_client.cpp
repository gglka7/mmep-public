// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/modrinth_client.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <set>

namespace mmep::net {
namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string trim_ascii(std::string_view sv) {
    std::size_t b = 0;
    std::size_t e = sv.size();
    while (b < e && std::isspace(static_cast<unsigned char>(sv[b])) != 0) {
        ++b;
    }
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])) != 0) {
        --e;
    }
    return std::string(sv.substr(b, e - b));
}

bool is_valid_hex_string(std::string_view sv, std::size_t expected_len) noexcept {
    if (sv.size() != expected_len) {
        return false;
    }
    for (unsigned char c : sv) {
        const bool hex = (c >= '0' && c <= '9') ||
                         (c >= 'a' && c <= 'f') ||
                         (c >= 'A' && c <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

bool has_valid_expected_hash(std::string_view expected_sha512, std::string_view expected_sha1) noexcept {
    const bool has512 = !expected_sha512.empty();
    const bool has1 = !expected_sha1.empty();
    if (!has512 && !has1) {
        return false;
    }
    if (has512 && !is_valid_hex_string(expected_sha512, 128)) {
        return false;
    }
    if (has1 && !is_valid_hex_string(expected_sha1, 40)) {
        return false;
    }
    return true;
}

bool verify_file_hashes(
    const std::filesystem::path& path,
    std::string_view expected_sha512,
    std::string_view expected_sha1) {
    if (!has_valid_expected_hash(expected_sha512, expected_sha1)) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return false;
    }
    if (!expected_sha512.empty()) {
        auto actual = io::sha512_file_hex(path);
        if (!actual || to_lower_ascii(actual.value()) != to_lower_ascii(expected_sha512)) {
            return false;
        }
    }
    if (!expected_sha1.empty()) {
        auto actual = io::sha1_file_hex(path);
        if (!actual || to_lower_ascii(actual.value()) != to_lower_ascii(expected_sha1)) {
            return false;
        }
    }
    return true;
}

static constexpr std::string_view kAllowedModrinthHosts[] = {
    "cdn.modrinth.com",
    "cdn-raw.modrinth.com",
    "api.modrinth.com",
    "github.com",
    "raw.githubusercontent.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
    "gitlab.com",
    "edge.forgecdn.net",
    "mediafilez.forgecdn.net",
};

std::vector<std::string> allowed_modrinth_hosts_vec() {
    std::vector<std::string> out;
    out.reserve(std::size(kAllowedModrinthHosts));
    for (std::string_view h : kAllowedModrinthHosts) {
        out.emplace_back(h);
    }
    return out;
}

bool is_allowed_modrinth_download_url(std::string_view url) noexcept {
    return is_url_host_allowed(url, kAllowedModrinthHosts);
}

io::Result<std::string> sanitize_single_filename(std::string_view name) {
    if (name.empty()) {
        return io::make_error("Empty filename in Modrinth metadata");
    }
    if (name == "." || name == "..") {
        return io::make_error("Invalid filename: " + std::string(name));
    }
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c < 0x20U) {
            return io::make_error("Unsafe character in filename: " + std::string(name));
        }
    }
    return std::string(name);
}

void collect_asset_path_if_applicable(
    const std::filesystem::path& abs_path,
    const std::filesystem::path& install_root,
    std::set<std::filesystem::path>& mods_set,
    std::set<std::filesystem::path>& rps_set) {
    std::error_code ec;
    const auto rel = std::filesystem::relative(abs_path, install_root, ec);
    if (ec || rel.empty()) {
        return;
    }
    const std::string top = to_lower_ascii(io::path_to_utf8(*rel.begin()));
    const std::string ext = to_lower_ascii(io::path_to_utf8(abs_path.extension()));
    if (top == "mods" && ext == ".jar") {
        mods_set.insert(abs_path);
    } else if (top == "resourcepacks") {
        if (ext == ".zip" || std::filesystem::is_directory(abs_path, ec)) {
            rps_set.insert(abs_path);
        } else {
            // Detect unpacked resource pack directories inside overrides/resourcepacks/<pack>/...
            auto it = rel.begin();
            ++it;
            if (it != rel.end()) {
                const auto pack_dir = install_root / "resourcepacks" / *it;
                if (std::filesystem::is_directory(pack_dir, ec) && !ec &&
                    std::filesystem::is_regular_file(pack_dir / "pack.mcmeta", ec) && !ec) {
                    rps_set.insert(pack_dir);
                }
            }
        }
    }
}

io::Result<bool> write_bytes_atomic(
    const std::filesystem::path& target,
    std::span<const std::uint8_t> bytes) {
    return io::write_file_atomic_durable(target, bytes);
}

} // namespace

std::string_view modrinth_project_type_facet(ModrinthProjectType type) noexcept {
    switch (type) {
        case ModrinthProjectType::Mod:          return "mod";
        case ModrinthProjectType::ResourcePack: return "resourcepack";
        case ModrinthProjectType::Modpack:      return "modpack";
        case ModrinthProjectType::Any:
        default:                                return {};
    }
}

std::string_view modrinth_sort_index_str(ModrinthSortIndex index) noexcept {
    switch (index) {
        case ModrinthSortIndex::Downloads: return "downloads";
        case ModrinthSortIndex::Follows:   return "follows";
        case ModrinthSortIndex::Newest:    return "newest";
        case ModrinthSortIndex::Updated:   return "updated";
        case ModrinthSortIndex::Relevance:
        default:                           return "relevance";
    }
}

const ModrinthVersionFile* ModrinthVersion::primary_file() const noexcept {
    for (const auto& f : files) {
        if (f.primary) {
            return &f;
        }
    }
    return files.empty() ? nullptr : &files.front();
}

std::size_t ModrinthVersion::required_dependency_count() const noexcept {
    std::size_t n = 0;
    for (const auto& d : dependencies) {
        if (d.dependency_type == "required" && (!d.project_id.empty() || !d.version_id.empty())) {
            ++n;
        }
    }
    return n;
}

std::string url_encode(std::string_view input) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size() * 2);
    for (unsigned char c : input) {
        const bool unreserved =
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4U) & 0x0FU]);
            out.push_back(kHex[c & 0x0FU]);
        }
    }
    return out;
}

bool is_safe_http_url(std::string_view url) noexcept {
    return is_safe_https_url(url);
}

io::Result<std::filesystem::path> sanitize_mrpack_relative_path(std::string_view rel_path) {
    if (rel_path.empty()) {
        return io::make_error("Empty relative path in mrpack");
    }
    if (rel_path.front() == '/' || rel_path.front() == '\\') {
        return io::make_error("Absolute path rejected in mrpack: " + std::string(rel_path));
    }
    for (unsigned char c : rel_path) {
        if (c < 0x20U) {
            return io::make_error("Control character rejected in mrpack path");
        }
    }

    std::filesystem::path clean;
    std::size_t pos = 0;
    while (pos < rel_path.size()) {
        std::size_t next = rel_path.find_first_of("/\\", pos);
        if (next == std::string_view::npos) {
            next = rel_path.size();
        }
        const std::string_view seg = rel_path.substr(pos, next - pos);
        pos = (next < rel_path.size()) ? (next + 1) : next;

        if (seg.empty() || seg == ".") {
            continue;
        }
        if (seg == "..") {
            return io::make_error("Path traversal ('..') rejected in mrpack: " + std::string(rel_path));
        }
        if (seg.find(':') != std::string_view::npos) {
            return io::make_error("Drive/colon segment rejected in mrpack: " + std::string(rel_path));
        }
        clean /= io::path_from_utf8(seg);
    }

    if (clean.empty()) {
        return io::make_error("Normalized mrpack path is empty");
    }
    return clean;
}

std::string build_modrinth_search_url(
    const ModrinthSearchQuery& query,
    std::string_view api_base) {
    std::string url(api_base);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url += "/search?";

    bool has_param = false;
    auto add_param = [&](std::string_view key, std::string_view raw_val) {
        if (has_param) {
            url.push_back('&');
        }
        url.append(key);
        url.push_back('=');
        url.append(url_encode(raw_val));
        has_param = true;
    };

    const std::string q = trim_ascii(query.query);
    if (!q.empty()) {
        add_param("query", q);
    }

    nlohmann::json facets = nlohmann::json::array();
    const std::string_view type_facet = modrinth_project_type_facet(query.project_type);
    if (!type_facet.empty()) {
        facets.push_back(nlohmann::json::array({"project_type:" + std::string(type_facet)}));
    }
    const std::string gv = trim_ascii(query.game_version);
    if (!gv.empty()) {
        facets.push_back(nlohmann::json::array({"versions:" + gv}));
    }
    const std::string loader = to_lower_ascii(trim_ascii(query.loader));
    if (!loader.empty() && loader != "any" && query.project_type != ModrinthProjectType::ResourcePack) {
        facets.push_back(nlohmann::json::array({"categories:" + loader}));
    }
    const std::string cat = to_lower_ascii(trim_ascii(query.category));
    if (!cat.empty() && cat != "any") {
        facets.push_back(nlohmann::json::array({"categories:" + cat}));
    }
    if (!facets.empty()) {
        add_param("facets", facets.dump());
    }

    add_param("index", modrinth_sort_index_str(query.sort));
    const std::uint32_t clamped_limit = std::clamp<std::uint32_t>(query.limit, 1U, 100U);
    add_param("limit", std::to_string(clamped_limit));
    if (query.offset > 0) {
        add_param("offset", std::to_string(query.offset));
    }

    return url;
}

std::string build_modrinth_versions_url(
    std::string_view project_id_or_slug,
    std::string_view game_version,
    std::string_view loader,
    std::string_view api_base) {
    std::string url(api_base);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url += "/project/";
    url += url_encode(trim_ascii(project_id_or_slug));
    url += "/version";

    bool has_param = false;
    auto add_json_array_param = [&](std::string_view key, const std::string& val) {
        if (val.empty()) {
            return;
        }
        url.push_back(has_param ? '&' : '?');
        url.append(key);
        url.push_back('=');
        const nlohmann::json arr = nlohmann::json::array({val});
        url.append(url_encode(arr.dump()));
        has_param = true;
    };

    const std::string gv = trim_ascii(game_version);
    const std::string ld = to_lower_ascii(trim_ascii(loader));
    if (!ld.empty() && ld != "any") {
        add_json_array_param("loaders", ld);
    }
    if (!gv.empty()) {
        add_json_array_param("game_versions", gv);
    }

    return url;
}

io::Result<ModrinthSearchResult> parse_modrinth_search_response(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.is_object() || !j.contains("hits") || !j["hits"].is_array()) {
            return io::make_error("Modrinth search response missing 'hits' array");
        }
        ModrinthSearchResult res;
        res.offset = j.value("offset", 0U);
        res.limit = j.value("limit", 0U);
        res.total_hits = j.value("total_hits", 0U);
        res.hits.reserve(j["hits"].size());

        for (const auto& item : j["hits"]) {
            if (!item.is_object()) {
                continue;
            }
            ModrinthProjectHit hit;
            hit.project_id = item.value("project_id", "");
            hit.slug = item.value("slug", "");
            hit.project_type = item.value("project_type", "");
            hit.title = item.value("title", "");
            hit.description = item.value("description", "");
            hit.author = item.value("author", "");
            hit.downloads = item.value("downloads", 0ULL);
            hit.latest_version = item.value("latest_version", "");
            if (item.contains("icon_url") && item["icon_url"].is_string()) {
                hit.icon_url = item["icon_url"].get<std::string>();
            }
            if (item.contains("versions") && item["versions"].is_array()) {
                for (const auto& v : item["versions"]) {
                    if (v.is_string()) {
                        hit.versions.push_back(v.get<std::string>());
                    }
                }
            }
            if (item.contains("categories") && item["categories"].is_array()) {
                for (const auto& c : item["categories"]) {
                    if (c.is_string()) {
                        hit.categories.push_back(c.get<std::string>());
                    }
                }
            }
            if (!hit.project_id.empty() || !hit.slug.empty()) {
                res.hits.push_back(std::move(hit));
            }
        }
        return res;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Modrinth search JSON: ") + e.what());
    }
}

namespace {

ModrinthVersion parse_modrinth_version_object(const nlohmann::json& item) {
    ModrinthVersion v;
    v.id = item.value("id", "");
    v.project_id = item.value("project_id", "");
    v.name = item.value("name", "");
    v.version_number = item.value("version_number", "");
    v.version_type = item.value("version_type", "");
    v.date_published = item.value("date_published", "");

    if (item.contains("game_versions") && item["game_versions"].is_array()) {
        for (const auto& gv : item["game_versions"]) {
            if (gv.is_string()) {
                v.game_versions.push_back(gv.get<std::string>());
            }
        }
    }
    if (item.contains("loaders") && item["loaders"].is_array()) {
        for (const auto& ld : item["loaders"]) {
            if (ld.is_string()) {
                v.loaders.push_back(ld.get<std::string>());
            }
        }
    }
    if (item.contains("files") && item["files"].is_array()) {
        for (const auto& fobj : item["files"]) {
            if (!fobj.is_object()) {
                continue;
            }
            ModrinthVersionFile vf;
            vf.filename = fobj.value("filename", "");
            vf.url = fobj.value("url", "");
            vf.size = fobj.value("size", 0ULL);
            vf.primary = fobj.value("primary", false);
            if (fobj.contains("hashes") && fobj["hashes"].is_object()) {
                const auto& h = fobj["hashes"];
                vf.sha512 = h.value("sha512", "");
                vf.sha1 = h.value("sha1", "");
            }
            if (!vf.filename.empty() && !vf.url.empty()) {
                v.files.push_back(std::move(vf));
            }
        }
    }
    if (item.contains("dependencies") && item["dependencies"].is_array()) {
        for (const auto& dobj : item["dependencies"]) {
            if (!dobj.is_object()) {
                continue;
            }
            ModrinthDependency dep;
            if (dobj.contains("version_id") && dobj["version_id"].is_string()) {
                dep.version_id = dobj["version_id"].get<std::string>();
            }
            if (dobj.contains("project_id") && dobj["project_id"].is_string()) {
                dep.project_id = dobj["project_id"].get<std::string>();
            }
            if (dobj.contains("file_name") && dobj["file_name"].is_string()) {
                dep.file_name = dobj["file_name"].get<std::string>();
            }
            if (dobj.contains("dependency_type") && dobj["dependency_type"].is_string()) {
                dep.dependency_type = to_lower_ascii(dobj["dependency_type"].get<std::string>());
            }
            if (!dep.dependency_type.empty() && (!dep.project_id.empty() || !dep.version_id.empty())) {
                v.dependencies.push_back(std::move(dep));
            }
        }
    }
    return v;
}

} // namespace

io::Result<std::vector<ModrinthVersion>> parse_modrinth_versions_response(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.is_array()) {
            return io::make_error("Modrinth versions response is not a JSON array");
        }
        std::vector<ModrinthVersion> out;
        out.reserve(j.size());

        for (const auto& item : j) {
            if (!item.is_object()) {
                continue;
            }
            ModrinthVersion v = parse_modrinth_version_object(item);
            if (!v.id.empty()) {
                out.push_back(std::move(v));
            }
        }
        return out;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Modrinth versions JSON: ") + e.what());
    }
}

io::Result<ModrinthVersion> parse_modrinth_version_response(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.is_object()) {
            return io::make_error("Modrinth single version response is not a JSON object");
        }
        ModrinthVersion v = parse_modrinth_version_object(j);
        if (v.id.empty()) {
            return io::make_error("Modrinth single version response missing 'id'");
        }
        return v;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Modrinth version JSON: ") + e.what());
    }
}

io::Result<MrpackIndex> parse_mrpack_index(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.is_object()) {
            return io::make_error("modrinth.index.json root is not an object");
        }
        MrpackIndex idx;
        idx.format_version = j.value("formatVersion", 1);
        idx.game = j.value("game", "");
        idx.version_id = j.value("versionId", "");
        idx.name = j.value("name", "");
        idx.summary = j.value("summary", "");

        if (idx.format_version != 1) {
            return io::make_error(
                "Unsupported mrpack formatVersion: " + std::to_string(idx.format_version));
        }
        if (!idx.game.empty() && idx.game != "minecraft") {
            return io::make_error("Unsupported mrpack game: " + idx.game);
        }

        if (j.contains("dependencies") && j["dependencies"].is_object()) {
            for (const auto& [k, v] : j["dependencies"].items()) {
                if (v.is_string()) {
                    idx.dependencies[k] = v.get<std::string>();
                }
            }
        }

        if (j.contains("files") && j["files"].is_array()) {
            idx.files.reserve(j["files"].size());
            for (const auto& fobj : j["files"]) {
                if (!fobj.is_object()) {
                    continue;
                }
                MrpackFileEntry entry;
                entry.path = fobj.value("path", "");
                entry.file_size = fobj.value("fileSize", 0ULL);
                if (fobj.contains("hashes") && fobj["hashes"].is_object()) {
                    const auto& h = fobj["hashes"];
                    entry.sha512 = h.value("sha512", "");
                    entry.sha1 = h.value("sha1", "");
                }
                if (fobj.contains("env") && fobj["env"].is_object()) {
                    const auto& env = fobj["env"];
                    entry.env_client = env.value("client", "");
                    entry.env_server = env.value("server", "");
                }
                if (fobj.contains("downloads") && fobj["downloads"].is_array()) {
                    for (const auto& u : fobj["downloads"]) {
                        if (u.is_string()) {
                            entry.downloads.push_back(u.get<std::string>());
                        }
                    }
                }
                if (!entry.path.empty()) {
                    idx.files.push_back(std::move(entry));
                }
            }
        }

        return idx;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing modrinth.index.json: ") + e.what());
    }
}

io::Result<std::vector<std::filesystem::path>> extract_mrpack_overrides(
    const io::ZipArchive& zip,
    const std::filesystem::path& target_dir) {
    const auto entries = zip.list_entries();
    std::vector<std::pair<std::string, std::string_view>> ordered;
    // Extract overrides/ first, then client-overrides/ so client-overrides take precedence.
    for (const auto& name : entries) {
        if (name.ends_with('/')) {
            continue;
        }
        if (name.starts_with("overrides/")) {
            ordered.emplace_back(name, std::string_view(name).substr(10));
        }
    }
    for (const auto& name : entries) {
        if (name.ends_with('/')) {
            continue;
        }
        if (name.starts_with("client-overrides/")) {
            ordered.emplace_back(name, std::string_view(name).substr(17));
        }
    }

    constexpr std::size_t kMaxOverrideEntries = 4096;
    constexpr std::uint64_t kMaxOverrideTotalBytes = 512ULL * 1024ULL * 1024ULL;
    if (ordered.size() > kMaxOverrideEntries) {
        return io::make_error(
            "mrpack overrides exceed safety entry limit (" + std::to_string(kMaxOverrideEntries) + ")");
    }

    std::vector<std::filesystem::path> extracted;
    extracted.reserve(ordered.size());
    std::uint64_t total_extracted_bytes = 0;

    for (const auto& [zip_entry, sub_rel] : ordered) {
        auto clean_rel = sanitize_mrpack_relative_path(sub_rel);
        if (!clean_rel) {
            return clean_rel.error();
        }
        const std::size_t remaining_budget = static_cast<std::size_t>(
            kMaxOverrideTotalBytes - total_extracted_bytes);
        auto bytes = zip.read_entry(zip_entry, remaining_budget);
        if (!bytes) {
            return bytes.error();
        }
        if (bytes.value().size() > kMaxOverrideTotalBytes ||
            total_extracted_bytes > kMaxOverrideTotalBytes - bytes.value().size()) {
            return io::make_error("mrpack overrides exceed safety uncompressed byte budget (512 MiB)");
        }
        total_extracted_bytes += bytes.value().size();
        const std::filesystem::path dst = target_dir / clean_rel.value();
        auto wr = write_bytes_atomic(dst, bytes.value());
        if (!wr) {
            return wr.error();
        }
        extracted.push_back(dst);
    }
    return extracted;
}

io::Result<ModrinthSearchResult> search_modrinth(
    const ModrinthSearchQuery& query,
    const HttpOptions& http_options) {
    const std::string url = build_modrinth_search_url(query);
    auto body = http_get_string(url, http_options);
    if (!body) {
        return body.error();
    }
    return parse_modrinth_search_response(body.value());
}

io::Result<std::vector<ModrinthVersion>> fetch_modrinth_versions(
    std::string_view project_id_or_slug,
    std::string_view game_version,
    std::string_view loader,
    const HttpOptions& http_options) {
    if (trim_ascii(project_id_or_slug).empty()) {
        return io::make_error("Empty Modrinth project ID or slug");
    }
    const std::string url = build_modrinth_versions_url(project_id_or_slug, game_version, loader);
    auto body = http_get_string(url, http_options);
    if (!body) {
        return body.error();
    }
    return parse_modrinth_versions_response(body.value());
}

io::Result<ModrinthVersion> fetch_modrinth_version_by_id(
    std::string_view version_id,
    const HttpOptions& http_options) {
    const std::string vid = trim_ascii(version_id);
    if (vid.empty()) {
        return io::make_error("Empty Modrinth version ID");
    }
    std::string url(kModrinthApiBaseUrl);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url += "/version/";
    url += url_encode(vid);
    auto body = http_get_string(url, http_options);
    if (!body) {
        return body.error();
    }
    return parse_modrinth_version_response(body.value());
}

io::Result<std::filesystem::path> download_modrinth_file(
    const ModrinthVersionFile& file,
    const std::filesystem::path& dest_dir,
    bool* was_cached,
    const ProgressCallback& on_progress,
    const HttpOptions& http_options) {
    if (was_cached != nullptr) {
        *was_cached = false;
    }
    if (!is_allowed_modrinth_download_url(file.url)) {
        return io::make_error("Rejected unsafe or untrusted Modrinth download URL: " + file.url);
    }
    if (!has_valid_expected_hash(file.sha512, file.sha1)) {
        return io::make_error(
            "Refusing to download Modrinth file without valid SHA-512/SHA-1 hash: " + file.filename);
    }
    auto safe_name = sanitize_single_filename(file.filename);
    if (!safe_name) {
        return safe_name.error();
    }

    std::error_code ec;
    std::filesystem::create_directories(dest_dir, ec);
    if (ec) {
        return io::make_error("Failed creating Modrinth download directory: " + ec.message());
    }

    const std::filesystem::path target_path = dest_dir / io::path_from_utf8(safe_name.value());

    // Reuse cached file if SHA-512 (or SHA-1) already matches
    if (verify_file_hashes(target_path, file.sha512, file.sha1)) {
        if (was_cached != nullptr) {
            *was_cached = true;
        }
        return target_path;
    }

    HttpOptions verified_opts = http_options;
    if (verified_opts.allowed_hosts.empty()) {
        verified_opts.allowed_hosts = allowed_modrinth_hosts_vec();
    }
    verified_opts.verify_before_commit = [&file](const std::filesystem::path& tmp_path) {
        return verify_file_hashes(tmp_path, file.sha512, file.sha1);
    };
    auto dl = http_download_file(file.url, target_path, on_progress, verified_opts);
    if (!dl) {
        return dl.error();
    }

    return target_path;
}

io::Result<MrpackInstallResult> install_mrpack_archive(
    const std::filesystem::path& mrpack_path,
    const std::filesystem::path& install_dir,
    const StatusCallback& on_status,
    const ProgressCallback& on_progress,
    const HttpOptions& http_options) {
    auto notify = [&](std::string_view msg) {
        if (on_status) {
            on_status(msg);
        }
    };

    notify("Открытие .mrpack архива...");
    auto zip_res = io::ZipArchive::open_file(mrpack_path);
    if (!zip_res) {
        return zip_res.error();
    }
    const auto& zip = zip_res.value();

    auto idx_str = zip.read_entry_string("modrinth.index.json");
    if (!idx_str) {
        return io::make_error("mrpack archive missing modrinth.index.json: " + idx_str.error().message);
    }

    auto idx_res = parse_mrpack_index(idx_str.value());
    if (!idx_res) {
        return idx_res.error();
    }

    std::error_code ec;
    std::filesystem::create_directories(install_dir, ec);
    if (ec) {
        return io::make_error("Failed creating mrpack install directory: " + ec.message());
    }

    MrpackInstallResult result;
    result.index = std::move(idx_res.value());
    result.install_dir = install_dir;

    std::set<std::filesystem::path> mods_set;
    std::set<std::filesystem::path> rps_set;

    constexpr std::size_t kMaxMrpackFiles = 4096;
    const std::size_t total_files = result.index.files.size();
    if (total_files > kMaxMrpackFiles) {
        return io::make_error("mrpack index exceeds safety file limit (4096 entries)");
    }
    for (std::size_t i = 0; i < total_files; ++i) {
        const auto& f = result.index.files[i];
        if (to_lower_ascii(f.env_client) == "unsupported") {
            ++result.skipped_server_only;
            continue;
        }

        auto clean_rel = sanitize_mrpack_relative_path(f.path);
        if (!clean_rel) {
            return clean_rel.error();
        }
        if (!has_valid_expected_hash(f.sha512, f.sha1)) {
            return io::make_error(
                "Refusing mrpack file entry without valid SHA-512/SHA-1 hash: " + f.path);
        }

        const std::filesystem::path target_path = install_dir / clean_rel.value();

        if (verify_file_hashes(target_path, f.sha512, f.sha1)) {
            result.cached_files.push_back(target_path);
            collect_asset_path_if_applicable(target_path, install_dir, mods_set, rps_set);
            continue;
        }

        if (f.downloads.empty()) {
            return io::make_error("mrpack file entry has no download URLs: " + f.path);
        }

        notify("[" + std::to_string(i + 1) + "/" + std::to_string(total_files) + "] " + f.path);

        bool ok = false;
        std::string last_err;
        HttpOptions verified_opts = http_options;
        if (verified_opts.allowed_hosts.empty()) {
            verified_opts.allowed_hosts = allowed_modrinth_hosts_vec();
        }
        if (f.file_size > 0) {
            verified_opts.max_download_bytes = std::min(verified_opts.max_download_bytes, f.file_size);
        }
        verified_opts.verify_before_commit = [&f](const std::filesystem::path& tmp_path) {
            return verify_file_hashes(tmp_path, f.sha512, f.sha1);
        };
        for (const auto& url : f.downloads) {
            if (!is_allowed_modrinth_download_url(url)) {
                last_err = "Rejected unsafe or untrusted download URL: " + url;
                continue;
            }
            auto dl = http_download_file(url, target_path, on_progress, verified_opts);
            if (!dl) {
                last_err = dl.error().message;
                continue;
            }
            ok = true;
            break;
        }
        if (!ok) {
            return io::make_error("Failed downloading mrpack entry '" + f.path + "': " + last_err);
        }

        result.downloaded_files.push_back(target_path);
        collect_asset_path_if_applicable(target_path, install_dir, mods_set, rps_set);
    }

    notify("Распаковка overrides/ и client-overrides/...");
    auto overrides = extract_mrpack_overrides(zip, install_dir);
    if (!overrides) {
        return overrides.error();
    }
    for (const auto& p : overrides.value()) {
        collect_asset_path_if_applicable(p, install_dir, mods_set, rps_set);
    }
    result.extracted_overrides = std::move(overrides.value());

    result.mod_jars.assign(mods_set.begin(), mods_set.end());
    result.resource_packs.assign(rps_set.begin(), rps_set.end());
    return result;
}

} // namespace mmep::net
