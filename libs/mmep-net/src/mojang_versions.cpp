// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/mojang_versions.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/net/modrinth_client.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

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

std::string normalize_version_query(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        if (ch == '.' || ch == ' ' || ch == '\t') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

bool matches_type_filter(std::string_view type, const VersionFilterOptions& opt) noexcept {
    if (type == "release")   return opt.show_releases;
    if (type == "snapshot")  return opt.show_snapshots;
    if (type == "old_beta")  return opt.show_betas;
    if (type == "old_alpha") return opt.show_alphas;
    return opt.show_others;
}

bool is_valid_sha1_hex(std::string_view sv) noexcept {
    if (sv.size() != 40) {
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

bool is_safe_version_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128 || id == "." || id == "..") {
        return false;
    }
    if (id.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : id) {
        if (c < 0x20U || c == 0x7FU || c == '/' || c == '\\' || c == ':') {
            return false;
        }
    }
    return true;
}

static constexpr std::string_view kAllowedMojangHosts[] = {
    "piston-meta.mojang.com",
    "piston-data.mojang.com",
    "launchermeta.mojang.com",
    "launcher.mojang.com",
    "libraries.minecraft.net",
    "resources.download.minecraft.net",
    "meta.prismlauncher.org",
};

std::vector<std::string> allowed_mojang_hosts_vec() {
    std::vector<std::string> out;
    out.reserve(std::size(kAllowedMojangHosts));
    for (std::string_view h : kAllowedMojangHosts) {
        out.emplace_back(h);
    }
    return out;
}

bool is_allowed_mojang_url(std::string_view url) noexcept {
    return is_url_host_allowed(url, kAllowedMojangHosts);
}

bool verify_file_sha1(const std::filesystem::path& path, std::string_view expected_sha1) {
    if (!is_valid_sha1_hex(expected_sha1)) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return false;
    }
    auto actual = io::sha1_file_hex(path);
    if (!actual) {
        return false;
    }
    return to_lower_ascii(actual.value()) == to_lower_ascii(expected_sha1);
}

bool extract_client_download_from_json(
    const nlohmann::json& detail,
    std::string& out_client_url,
    std::string& out_client_sha1,
    std::string& out_asset_index_url) {
    // 1. Official Mojang version JSON: downloads.client.{url, sha1}
    if (detail.contains("downloads") && detail["downloads"].is_object() &&
        detail["downloads"].contains("client") && detail["downloads"]["client"].is_object() &&
        detail["downloads"]["client"].contains("url") && detail["downloads"]["client"]["url"].is_string()) {
        out_client_url = detail["downloads"]["client"]["url"].get<std::string>();
        out_client_sha1 = detail["downloads"]["client"].value("sha1", "");
    }
    // 2. Prism Launcher Meta JSON: mainJar.downloads.artifact.{url, sha1}
    else if (detail.contains("mainJar") && detail["mainJar"].is_object() &&
             detail["mainJar"].contains("downloads") && detail["mainJar"]["downloads"].is_object() &&
             detail["mainJar"]["downloads"].contains("artifact") && detail["mainJar"]["downloads"]["artifact"].is_object() &&
             detail["mainJar"]["downloads"]["artifact"].contains("url") &&
             detail["mainJar"]["downloads"]["artifact"]["url"].is_string()) {
        out_client_url = detail["mainJar"]["downloads"]["artifact"]["url"].get<std::string>();
        out_client_sha1 = detail["mainJar"]["downloads"]["artifact"].value("sha1", "");
    } else {
        return false;
    }

    if (detail.contains("assetIndex") && detail["assetIndex"].is_object() &&
        detail["assetIndex"].contains("url") && detail["assetIndex"]["url"].is_string()) {
        out_asset_index_url = detail["assetIndex"]["url"].get<std::string>();
    }
    return !out_client_url.empty();
}

} // namespace

std::string_view manifest_source_name(ManifestSource source) noexcept {
    switch (source) {
        case ManifestSource::LiveMojangPiston:    return "Mojang Live (piston-meta)";
        case ManifestSource::MirrorLauncherMeta:  return "Mojang Mirror (launchermeta)";
        case ManifestSource::MirrorPrismMeta:     return "Prism Meta Mirror";
        case ManifestSource::LocalDiskCache:      return "Local Disk Cache";
        case ManifestSource::FrozenBuildSnapshot: return "Built-in Frozen Catalog";
    }
    return "Unknown";
}

io::Result<std::vector<MojangVersionEntry>> parse_mojang_manifest(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.contains("versions") || !j["versions"].is_array()) {
            return io::make_error("Mojang manifest missing 'versions' array");
        }
        std::vector<MojangVersionEntry> out;
        out.reserve(j["versions"].size());
        for (const auto& item : j["versions"]) {
            if (!item.is_object()) {
                continue;
            }
            MojangVersionEntry e;
            e.id = item.value("id", "");
            e.type = item.value("type", "");
            e.url = item.value("url", "");
            e.release_time = item.value("releaseTime", "");
            e.sha1 = item.value("sha1", "");
            e.direct_client_url = item.value("directClientUrl", "");
            e.direct_client_sha1 = item.value("directClientSha1", "");
            if (is_safe_version_id(e.id) && (!e.url.empty() || !e.direct_client_url.empty())) {
                out.push_back(std::move(e));
            }
        }
        return out;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Mojang manifest JSON: ") + e.what());
    }
}

io::Result<std::vector<MojangVersionEntry>> parse_prism_meta_index(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        if (!j.contains("versions") || !j["versions"].is_array()) {
            return io::make_error("Prism Meta index missing 'versions' array");
        }
        std::vector<MojangVersionEntry> out;
        out.reserve(j["versions"].size());
        for (const auto& item : j["versions"]) {
            if (!item.is_object()) {
                continue;
            }
            MojangVersionEntry e;
            e.id = item.value("version", "");
            e.type = item.value("type", "");
            e.release_time = item.value("releaseTime", "");
            if (is_safe_version_id(e.id)) {
                e.url = std::string(kPrismMetaMinecraftBaseUrl) + url_encode(e.id) + ".json";
                out.push_back(std::move(e));
            }
        }
        if (out.empty()) {
            return io::make_error("Prism Meta index contained zero versions");
        }
        return out;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Prism Meta index JSON: ") + e.what());
    }
}

std::vector<MojangVersionEntry> frozen_mojang_manifest_entries() {
    // Official Mojang CDN metadata snapshot frozen at build time (no copyrighted binaries/assets).
    // Covers popular modding milestones from 1.12.2 through current 26.4.1.
    return {
        {
            "26.4.1", "release",
            "https://piston-meta.mojang.com/v1/packages/2e78ccd27d8b41f8450ba452a9d47689ee544578/26.4.1.json",
            "2026-12-17T14:36:40+00:00", "2e78ccd27d8b41f8450ba452a9d47689ee544578",
            "https://piston-data.mojang.com/v1/objects/c51ee711a01fe08367403248f57ab6be85b372ac/client.jar",
            "c51ee711a01fe08367403248f57ab6be85b372ac"
        },
        {
            "26.4", "release",
            "https://piston-meta.mojang.com/v1/packages/939140a66838424aa7b3e2e2457bdfba2577f29c/26.4.json",
            "2026-12-08T09:55:40+00:00", "939140a66838424aa7b3e2e2457bdfba2577f29c",
            "https://piston-data.mojang.com/v1/objects/4c2bf9e253762186ec9d85a4583ace96caa2a82e/client.jar",
            "4c2bf9e253762186ec9d85a4583ace96caa2a82e"
        },
        {
            "26.4-snapshot-2", "snapshot",
            "https://piston-meta.mojang.com/v1/packages/be98c7c4f948d9cd3599b281cfb0aa28d6fecca7/26.4-snapshot-2.json",
            "2026-09-29T11:32:57+00:00", "be98c7c4f948d9cd3599b281cfb0aa28d6fecca7",
            "https://piston-data.mojang.com/v1/objects/57390e151851510972714846a752c6b8307f7fae/client.jar",
            "57390e151851510972714846a752c6b8307f7fae"
        },
        {
            "26.3", "release",
            "https://piston-meta.mojang.com/v1/packages/8a56e718e635b6285e362744be29149f3402cc6c/26.3.json",
            "2026-09-15T11:23:02+00:00", "8a56e718e635b6285e362744be29149f3402cc6c",
            "https://piston-data.mojang.com/v1/objects/e877b6a07acd633fb3bb475002175cec036e7b87/client.jar",
            "e877b6a07acd633fb3bb475002175cec036e7b87"
        },
        {
            "26.2", "release",
            "https://piston-meta.mojang.com/v1/packages/fee09fdb5a5345b3299abdf8c3bf3510ecbb145a/26.2.json",
            "2026-06-16T12:03:33+00:00", "fee09fdb5a5345b3299abdf8c3bf3510ecbb145a",
            "https://piston-data.mojang.com/v1/objects/2dc72797acbc1b63fc16a11c4ac393605f453754/client.jar",
            "2dc72797acbc1b63fc16a11c4ac393605f453754"
        },
        {
            "26.1.2", "release",
            "https://piston-meta.mojang.com/v1/packages/b3013c0ca7ee49df3f76426290d178dab9bfd01e/26.1.2.json",
            "2026-04-09T10:12:23+00:00", "b3013c0ca7ee49df3f76426290d178dab9bfd01e",
            "https://piston-data.mojang.com/v1/objects/4e618f09a0c649dde3fdf829df443ce0b8831e65/client.jar",
            "4e618f09a0c649dde3fdf829df443ce0b8831e65"
        },
        {
            "1.21.11", "release",
            "https://piston-meta.mojang.com/v1/packages/4d5135cf09ae5cffc9af649d7a5ab24934ebca7b/1.21.11.json",
            "2025-12-09T12:23:30+00:00", "4d5135cf09ae5cffc9af649d7a5ab24934ebca7b",
            "https://piston-data.mojang.com/v1/objects/ba2df812c2d12e0219c489c4cd9a5e1f0760f5bd/client.jar",
            "ba2df812c2d12e0219c489c4cd9a5e1f0760f5bd"
        },
        {
            "1.21.8", "release",
            "https://piston-meta.mojang.com/v1/packages/80d62686a577c7f19fe0dc2abce2cbcea524d774/1.21.8.json",
            "2025-07-17T12:04:02+00:00", "80d62686a577c7f19fe0dc2abce2cbcea524d774",
            "https://piston-data.mojang.com/v1/objects/a19d9badbea944a4369fd0059e53bf7286597576/client.jar",
            "a19d9badbea944a4369fd0059e53bf7286597576"
        },
        {
            "1.21.5", "release",
            "https://piston-meta.mojang.com/v1/packages/cbed808d267492ef7afb8a2576640c9f4ea317db/1.21.5.json",
            "2025-03-25T12:14:58+00:00", "cbed808d267492ef7afb8a2576640c9f4ea317db",
            "https://piston-data.mojang.com/v1/objects/b88808bbb3da8d9f453694b5d8f74a3396f1a533/client.jar",
            "b88808bbb3da8d9f453694b5d8f74a3396f1a533"
        },
        {
            "1.21.4", "release",
            "https://piston-meta.mojang.com/v1/packages/a564ad80fc1a102f6a85be5e02489b972abc51f7/1.21.4.json",
            "2024-12-03T10:12:57+00:00", "a564ad80fc1a102f6a85be5e02489b972abc51f7",
            "https://piston-data.mojang.com/v1/objects/a7e5a6024bfd3cd614625aa05629adf760020304/client.jar",
            "a7e5a6024bfd3cd614625aa05629adf760020304"
        },
        {
            "1.21.1", "release",
            "https://piston-meta.mojang.com/v1/packages/467f556e32880aa59b8eb2d209e83d96202cf94a/1.21.1.json",
            "2024-08-08T12:24:45+00:00", "467f556e32880aa59b8eb2d209e83d96202cf94a",
            "https://piston-data.mojang.com/v1/objects/30c73b1c5da787909b2f73340419fdf13b9def88/client.jar",
            "30c73b1c5da787909b2f73340419fdf13b9def88"
        },
        {
            "1.20.6", "release",
            "https://piston-meta.mojang.com/v1/packages/2518df1b7e3054b24a09ccf8d22b2cdab74a42a5/1.20.6.json",
            "2024-04-29T12:40:45+00:00", "2518df1b7e3054b24a09ccf8d22b2cdab74a42a5",
            "https://piston-data.mojang.com/v1/objects/05b6f1c6b46a29d6ea82b4e0d42190e42402030f/client.jar",
            "05b6f1c6b46a29d6ea82b4e0d42190e42402030f"
        },
        {
            "1.20.4", "release",
            "https://piston-meta.mojang.com/v1/packages/3a2363d905815b524c8853f60d7b38cb264309c6/1.20.4.json",
            "2023-12-07T12:56:20+00:00", "3a2363d905815b524c8853f60d7b38cb264309c6",
            "https://piston-data.mojang.com/v1/objects/fd19469fed4a4b4c15b2d5133985f0e3e7816a8a/client.jar",
            "fd19469fed4a4b4c15b2d5133985f0e3e7816a8a"
        },
        {
            "1.20.1", "release",
            "https://piston-meta.mojang.com/v1/packages/7d22ec1fc932b4fcd0606ad7d076e47c31bb98c9/1.20.1.json",
            "2023-06-12T13:25:51+00:00", "7d22ec1fc932b4fcd0606ad7d076e47c31bb98c9",
            "https://piston-data.mojang.com/v1/objects/0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838/client.jar",
            "0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838"
        },
        {
            "1.19.4", "release",
            "https://piston-meta.mojang.com/v1/packages/b9e082c2eab298e272a48877fd5c51deea627ecb/1.19.4.json",
            "2023-03-14T12:56:18+00:00", "b9e082c2eab298e272a48877fd5c51deea627ecb",
            "https://piston-data.mojang.com/v1/objects/958928a560c9167687bea0cefeb7375da1e552a8/client.jar",
            "958928a560c9167687bea0cefeb7375da1e552a8"
        },
        {
            "1.19.2", "release",
            "https://piston-meta.mojang.com/v1/packages/9ffd2bd611f007a11d9f1429f74b3d01bb8e84eb/1.19.2.json",
            "2022-08-05T11:57:05+00:00", "9ffd2bd611f007a11d9f1429f74b3d01bb8e84eb",
            "https://piston-data.mojang.com/v1/objects/055b30d860ead928cba3849ba920c88b6950b654/client.jar",
            "055b30d860ead928cba3849ba920c88b6950b654"
        },
        {
            "1.18.2", "release",
            "https://piston-meta.mojang.com/v1/packages/1a561f13f2d007d968f01636e726bbb5aabbf01f/1.18.2.json",
            "2022-02-28T10:42:45+00:00", "1a561f13f2d007d968f01636e726bbb5aabbf01f",
            "https://piston-data.mojang.com/v1/objects/2e9a3e3107cca00d6bc9c97bf7d149cae163ef21/client.jar",
            "2e9a3e3107cca00d6bc9c97bf7d149cae163ef21"
        },
        {
            "1.16.5", "release",
            "https://piston-meta.mojang.com/v1/packages/fba9f7833e858a1257d810d21a3a9e3c967f9077/1.16.5.json",
            "2021-01-14T16:05:32+00:00", "fba9f7833e858a1257d810d21a3a9e3c967f9077",
            "https://piston-data.mojang.com/v1/objects/37fd3c903861eeff3bc24b71eed48f828b5269c8/client.jar",
            "37fd3c903861eeff3bc24b71eed48f828b5269c8"
        },
        {
            "1.12.2", "release",
            "https://piston-meta.mojang.com/v1/packages/832d95b9f40699d4961394dcf6cf549e65f15dc5/1.12.2.json",
            "2017-09-18T08:39:46+00:00", "832d95b9f40699d4961394dcf6cf549e65f15dc5",
            "https://piston-data.mojang.com/v1/objects/0f275bc1547d01fa5f56ba34bdc87d981ee12daf/client.jar",
            "0f275bc1547d01fa5f56ba34bdc87d981ee12daf"
        },
    };
}

std::optional<MojangVersionEntry> find_frozen_mojang_entry(std::string_view version_id) {
    const auto frozen = frozen_mojang_manifest_entries();
    for (const auto& e : frozen) {
        if (e.id == version_id) {
            return e;
        }
    }
    return std::nullopt;
}

io::Result<std::vector<MojangVersionEntry>> load_cached_mojang_manifest(
    const std::filesystem::path& cache_file) {
    std::error_code ec;
    if (cache_file.empty() || !std::filesystem::is_regular_file(cache_file, ec) || ec) {
        return io::make_error("Manifest cache file does not exist");
    }
    std::ifstream in(cache_file, std::ios::binary);
    if (!in) {
        return io::make_error("Cannot open manifest cache file");
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (auto parsed = parse_mojang_manifest(text); parsed.ok() && !parsed.value().empty()) {
        return parsed;
    }
    return parse_prism_meta_index(text);
}

io::Result<bool> save_cached_mojang_manifest(
    const std::filesystem::path& cache_file,
    const std::vector<MojangVersionEntry>& entries) {
    if (cache_file.empty() || entries.empty()) {
        return false;
    }
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& e : entries) {
        nlohmann::json obj = {
            {"id", e.id},
            {"type", e.type},
            {"url", e.url},
            {"releaseTime", e.release_time},
            {"sha1", e.sha1}
        };
        if (!e.direct_client_url.empty()) {
            obj["directClientUrl"] = e.direct_client_url;
        }
        if (!e.direct_client_sha1.empty()) {
            obj["directClientSha1"] = e.direct_client_sha1;
        }
        arr.push_back(std::move(obj));
    }
    nlohmann::json root = {{"versions", std::move(arr)}};
    const std::string dumped = root.dump();
    std::error_code ec;
    if (cache_file.has_parent_path()) {
        std::filesystem::create_directories(cache_file.parent_path(), ec);
    }
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t*>(dumped.data()),
        dumped.size());
    return io::write_file_atomic_durable(cache_file, bytes);
}

std::vector<MojangVersionEntry> filter_and_sort_versions(
    const std::vector<MojangVersionEntry>& all_versions,
    const VersionFilterOptions& options) {
    const bool is_searching = !options.search_query.empty();
    const std::string lower_q = to_lower_ascii(options.search_query);
    const std::string norm_q = normalize_version_query(options.search_query);

    std::vector<MojangVersionEntry> out;
    out.reserve(all_versions.size());

    for (const auto& v : all_versions) {
        if (is_searching) {
            const std::string lower_id = to_lower_ascii(v.id);
            const std::string norm_id = normalize_version_query(v.id);
            const bool direct_match = (lower_id.find(lower_q) != std::string::npos);
            const bool norm_match = !norm_q.empty() && (norm_id.find(norm_q) != std::string::npos);
            if (!direct_match && !norm_match) {
                continue;
            }
        } else {
            if (!matches_type_filter(v.type, options)) {
                continue;
            }
        }
        out.push_back(v);
    }

    // Chronological sorting by ISO-8601 releaseTime
    std::stable_sort(out.begin(), out.end(), [&](const MojangVersionEntry& a, const MojangVersionEntry& b) {
        if (a.release_time != b.release_time) {
            return options.newest_first
                       ? (a.release_time > b.release_time)
                       : (a.release_time < b.release_time);
        }
        return a.id > b.id;
    });

    return out;
}

ManifestFetchResult fetch_mojang_manifest_resilient(
    const std::filesystem::path& cache_file,
    const HttpOptions& http_options) {
    std::string first_err;

    // 1. Primary official Mojang Piston Meta
    if (auto body = http_get_string(kMojangManifestUrl, http_options)) {
        if (auto parsed = parse_mojang_manifest(body.value()); parsed.ok() && !parsed.value().empty()) {
            (void)save_cached_mojang_manifest(cache_file, parsed.value());
            return ManifestFetchResult{
                std::move(parsed.value()),
                ManifestSource::LiveMojangPiston,
                {}
            };
        } else if (!parsed.ok()) {
            first_err = "piston-meta parse: " + parsed.error().message;
        }
    } else {
        first_err = "piston-meta: " + body.error().message;
    }

    // 2. Reserve mirror 1: Official Mojang LauncherMeta
    if (auto body = http_get_string(kMojangLauncherMetaManifestUrl, http_options)) {
        if (auto parsed = parse_mojang_manifest(body.value()); parsed.ok() && !parsed.value().empty()) {
            (void)save_cached_mojang_manifest(cache_file, parsed.value());
            return ManifestFetchResult{
                std::move(parsed.value()),
                ManifestSource::MirrorLauncherMeta,
                "Primary API failed (" + first_err + "); loaded via launchermeta.mojang.com"
            };
        }
    }

    // 3. Reserve mirror 2: Prism Launcher Meta (official Mojang CDN links + SHA-1)
    if (auto body = http_get_string(kPrismMetaMinecraftIndexUrl, http_options)) {
        if (auto parsed = parse_prism_meta_index(body.value()); parsed.ok() && !parsed.value().empty()) {
            (void)save_cached_mojang_manifest(cache_file, parsed.value());
            return ManifestFetchResult{
                std::move(parsed.value()),
                ManifestSource::MirrorPrismMeta,
                "Mojang manifests failed (" + first_err + "); loaded via meta.prismlauncher.org"
            };
        }
    }

    // 4. Local disk cache from previous successful fetch
    if (!cache_file.empty()) {
        if (auto cached = load_cached_mojang_manifest(cache_file); cached.ok() && !cached.value().empty()) {
            return ManifestFetchResult{
                std::move(cached.value()),
                ManifestSource::LocalDiskCache,
                "All online manifest endpoints unreachable (" + first_err + "); using local disk cache"
            };
        }
    }

    // 5. Guaranteed build-time frozen catalog fallback
    return ManifestFetchResult{
        frozen_mojang_manifest_entries(),
        ManifestSource::FrozenBuildSnapshot,
        "Online manifests unreachable (" + first_err + "); using built-in frozen catalog (" +
            std::string(kFrozenMojangLatestRelease) + ")"
    };
}

io::Result<std::vector<MojangVersionEntry>> fetch_mojang_manifest(const HttpOptions& http_options) {
    // Try primary + official/Prism mirrors before failing (preserves strict error return for CLI callers)
    std::string err;
    if (auto body = http_get_string(kMojangManifestUrl, http_options)) {
        auto parsed = parse_mojang_manifest(body.value());
        if (parsed.ok()) return parsed;
        err = parsed.error().message;
    } else {
        err = body.error().message;
    }
    if (auto body = http_get_string(kMojangLauncherMetaManifestUrl, http_options)) {
        if (auto parsed = parse_mojang_manifest(body.value()); parsed.ok()) return parsed;
    }
    if (auto body = http_get_string(kPrismMetaMinecraftIndexUrl, http_options)) {
        if (auto parsed = parse_prism_meta_index(body.value()); parsed.ok()) return parsed;
    }
    return io::make_error("All Mojang manifest endpoints failed: " + err);
}

io::Result<InstalledVersionResult> install_mojang_version(
    const MojangVersionEntry& entry,
    const std::filesystem::path& mc_data_dir,
    const StatusCallback& on_status,
    const ProgressCallback& on_progress,
    const HttpOptions& http_options) {
    if (!is_safe_version_id(entry.id)) {
        return io::make_error("Rejected unsafe Minecraft version ID: " + entry.id);
    }

    auto notify = [&](std::string_view msg) {
        if (on_status) {
            on_status(msg);
        }
    };

    std::string client_url;
    std::string client_sha1;
    std::string asset_index_url;
    std::string last_meta_err;

    HttpOptions mojang_opts = http_options;
    if (mojang_opts.allowed_hosts.empty()) {
        mojang_opts.allowed_hosts = allowed_mojang_hosts_vec();
    }

    auto try_fetch_detail = [&](std::string_view url, std::string_view expected_meta_sha1) -> bool {
        if (url.empty()) return false;
        if (!is_allowed_mojang_url(url)) {
            last_meta_err = "Rejected untrusted metadata URL: " + std::string(url);
            return false;
        }
        auto body = http_get_string(url, mojang_opts);
        if (!body) {
            last_meta_err = body.error().message;
            return false;
        }
        if (!expected_meta_sha1.empty()) {
            if (!is_valid_sha1_hex(expected_meta_sha1)) {
                last_meta_err = "Malformed expected SHA-1 for version metadata JSON";
                return false;
            }
            const std::span<const std::uint8_t> raw_bytes(
                reinterpret_cast<const std::uint8_t*>(body.value().data()),
                body.value().size());
            const std::string actual_sha1 = io::sha1_hex(raw_bytes);
            if (to_lower_ascii(actual_sha1) != to_lower_ascii(expected_meta_sha1)) {
                last_meta_err = "SHA-1 mismatch for version metadata JSON (" + entry.id + ")";
                return false;
            }
        }
        try {
            const auto detail = nlohmann::json::parse(body.value());
            return extract_client_download_from_json(detail, client_url, client_sha1, asset_index_url);
        } catch (const std::exception& e) {
            last_meta_err = e.what();
            return false;
        }
    };

    notify("Fetching version metadata for " + entry.id + "...");
    bool resolved = try_fetch_detail(entry.url, entry.sha1);

    // Reserve mirror fallback for version metadata (Prism Meta)
    if (!resolved) {
        const std::string prism_ver_url =
            std::string(kPrismMetaMinecraftBaseUrl) + url_encode(entry.id) + ".json";
        if (entry.url != prism_ver_url) {
            notify("Primary metadata unavailable, trying Prism Meta mirror for " + entry.id + "...");
            resolved = try_fetch_detail(prism_ver_url, {});
        }
    }

    // Direct build-time frozen CDN link fallback (if all JSON metadata endpoints changed/failed)
    if (!resolved) {
        if (!entry.direct_client_url.empty() && !entry.direct_client_sha1.empty()) {
            client_url = entry.direct_client_url;
            client_sha1 = entry.direct_client_sha1;
            resolved = true;
            notify("Using frozen direct Mojang CDN metadata for " + entry.id + "...");
        } else if (auto frozen = find_frozen_mojang_entry(entry.id);
                   frozen.has_value() && !frozen->direct_client_url.empty() && !frozen->direct_client_sha1.empty()) {
            client_url = frozen->direct_client_url;
            client_sha1 = frozen->direct_client_sha1;
            resolved = true;
            notify("Using built-in frozen Mojang CDN metadata for " + entry.id + "...");
        }
    }

    if (!resolved || client_url.empty()) {
        return io::make_error(
            "Cannot resolve client.jar download metadata for " + entry.id +
            (last_meta_err.empty() ? "" : (": " + last_meta_err)));
    }
    if (!is_allowed_mojang_url(client_url)) {
        return io::make_error("Rejected untrusted client.jar download URL: " + client_url);
    }
    if (!is_valid_sha1_hex(client_sha1)) {
        return io::make_error("Missing or invalid SHA-1 hash for client.jar (" + entry.id + ")");
    }

    InstalledVersionResult res;
    res.version_id = entry.id;
    const std::filesystem::path versions_root = mc_data_dir / "versions";
    res.version_dir = versions_root / io::path_from_utf8(entry.id);
    std::error_code ec;
    const auto root_canon = std::filesystem::weakly_canonical(versions_root, ec);
    const auto ver_canon = std::filesystem::weakly_canonical(res.version_dir, ec);
    const auto rel_check = std::filesystem::relative(ver_canon, root_canon, ec);
    if (ec || rel_check.empty() || rel_check.is_absolute() || rel_check == "." ||
        io::path_to_utf8(*rel_check.begin()) == "..") {
        return io::make_error("Version directory escapes versions root: " + entry.id);
    }

    res.client_jar = res.version_dir / "client.jar";
    res.ru_lang_json = res.version_dir / "ru_ru.json";
    res.programmer_art_zip = res.version_dir / "programmer_art.zip";

    std::filesystem::create_directories(res.version_dir, ec);
    if (ec) {
        return io::make_error("Cannot create version directory: " + ec.message());
    }

    if (verify_file_sha1(res.client_jar, client_sha1)) {
        res.client_was_cached = true;
        notify("Cached client.jar SHA-1 verified.");
    } else {
        notify("Downloading client.jar for " + entry.id + "...");
        HttpOptions jar_opts = mojang_opts;
        jar_opts.verify_before_commit = [&client_sha1](const std::filesystem::path& tmp_path) {
            return verify_file_sha1(tmp_path, client_sha1);
        };
        auto dl = http_download_file(client_url, res.client_jar, on_progress, jar_opts);
        if (!dl) {
            return dl.error();
        }
    }

    // Best-effort download of Russian localization (minecraft/lang/ru_ru.json) + Programmer Art via assetIndex
    if (!asset_index_url.empty() && is_allowed_mojang_url(asset_index_url)) {
        notify("Checking assetIndex for ru_ru.json...");
        if (auto idx_body = http_get_string(asset_index_url, mojang_opts)) {
            try {
                const auto idx_json = nlohmann::json::parse(idx_body.value());
                if (idx_json.contains("objects") && idx_json["objects"].is_object()) {
                    const auto& objs = idx_json["objects"];
                    const std::string key = objs.contains("minecraft/lang/ru_ru.json")
                        ? "minecraft/lang/ru_ru.json"
                        : (objs.contains("minecraft/lang/ru_ru.lang") ? "minecraft/lang/ru_ru.lang" : "");
                    if (!key.empty() && objs[key].is_object() &&
                        objs[key].contains("hash") && objs[key]["hash"].is_string()) {
                        const std::string hash = objs[key]["hash"].get<std::string>();
                        if (is_valid_sha1_hex(hash)) {
                            if (verify_file_sha1(res.ru_lang_json, hash)) {
                                res.ru_lang_installed = true;
                            } else {
                                const std::string lang_url =
                                    "https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash;
                                HttpOptions lang_opts = mojang_opts;
                                lang_opts.verify_before_commit = [&hash](const std::filesystem::path& tmp_path) {
                                    return verify_file_sha1(tmp_path, hash);
                                };
                                if (http_download_file(lang_url, res.ru_lang_json, {}, lang_opts).ok()) {
                                    res.ru_lang_installed = true;
                                }
                            }
                        }
                    }

                    // Official Mojang built-in Programmer Art resource pack (classic Minecraft textures)
                    constexpr const char* kProgArtKey = "minecraft/resourcepacks/programmer_art.zip";
                    if (objs.contains(kProgArtKey) && objs[kProgArtKey].is_object() &&
                        objs[kProgArtKey].contains("hash") && objs[kProgArtKey]["hash"].is_string()) {
                        const std::string hash = objs[kProgArtKey]["hash"].get<std::string>();
                        if (is_valid_sha1_hex(hash)) {
                            if (verify_file_sha1(res.programmer_art_zip, hash)) {
                                res.programmer_art_installed = true;
                            } else {
                                notify("Downloading official Programmer Art pack...");
                                const std::string pa_url =
                                    "https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash;
                                HttpOptions pa_opts = mojang_opts;
                                pa_opts.verify_before_commit = [&hash](const std::filesystem::path& tmp_path) {
                                    return verify_file_sha1(tmp_path, hash);
                                };
                                if (http_download_file(pa_url, res.programmer_art_zip, {}, pa_opts).ok()) {
                                    res.programmer_art_installed = true;
                                }
                            }
                        }
                    }
                }
            } catch (...) {
                // Non-fatal: client.jar is already verified and ready
            }
        }
    }

    // Save compact version metadata JSON atomically
    nlohmann::json meta = {
        {"id", entry.id},
        {"type", entry.type},
        {"release_time", entry.release_time},
        {"client_sha1", client_sha1},
        {"ru_lang_installed", res.ru_lang_installed},
        {"programmer_art_installed", res.programmer_art_installed}
    };
    const std::string meta_str = meta.dump(2) + "\n";
    (void)io::write_file_atomic_durable(
        res.version_dir / "meta.json",
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(meta_str.data()),
            meta_str.size()));

    return res;
}

} // namespace mmep::net
