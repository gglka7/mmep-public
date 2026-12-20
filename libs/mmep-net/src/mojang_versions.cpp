// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/mojang_versions.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>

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

bool verify_file_sha1(const std::filesystem::path& path, std::string_view expected_sha1) {
    if (expected_sha1.empty()) {
        return true;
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

} // namespace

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
            if (!e.id.empty() && !e.url.empty()) {
                out.push_back(std::move(e));
            }
        }
        return out;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing Mojang manifest JSON: ") + e.what());
    }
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

io::Result<std::vector<MojangVersionEntry>> fetch_mojang_manifest(const HttpOptions& http_options) {
    auto body = http_get_string(kMojangManifestUrl, http_options);
    if (!body) {
        return body.error();
    }
    return parse_mojang_manifest(body.value());
}

io::Result<InstalledVersionResult> install_mojang_version(
    const MojangVersionEntry& entry,
    const std::filesystem::path& mc_data_dir,
    const StatusCallback& on_status,
    const ProgressCallback& on_progress,
    const HttpOptions& http_options) {
    auto notify = [&](std::string_view msg) {
        if (on_status) {
            on_status(msg);
        }
    };

    notify("Fetching version metadata for " + entry.id + "...");
    auto detail_body = http_get_string(entry.url, http_options);
    if (!detail_body) {
        return detail_body.error();
    }

    nlohmann::json detail;
    try {
        detail = nlohmann::json::parse(detail_body.value());
    } catch (const std::exception& e) {
        return io::make_error(std::string("Invalid version metadata JSON: ") + e.what());
    }

    if (!detail.contains("downloads") || !detail["downloads"].contains("client") ||
        !detail["downloads"]["client"].contains("url")) {
        return io::make_error("Version " + entry.id + " has no client.jar download in Mojang manifest");
    }

    const std::string client_url = detail["downloads"]["client"]["url"].get<std::string>();
    const std::string client_sha1 = detail["downloads"]["client"].value("sha1", "");

    InstalledVersionResult res;
    res.version_id = entry.id;
    res.version_dir = mc_data_dir / "versions" / io::path_from_utf8(entry.id);
    res.client_jar = res.version_dir / "client.jar";
    res.ru_lang_json = res.version_dir / "ru_ru.json";
    res.programmer_art_zip = res.version_dir / "programmer_art.zip";

    std::error_code ec;
    std::filesystem::create_directories(res.version_dir, ec);
    if (ec) {
        return io::make_error("Cannot create version directory: " + ec.message());
    }

    if (verify_file_sha1(res.client_jar, client_sha1)) {
        res.client_was_cached = true;
        notify("Cached client.jar SHA-1 verified.");
    } else {
        notify("Downloading client.jar for " + entry.id + "...");
        auto dl = http_download_file(client_url, res.client_jar, on_progress, http_options);
        if (!dl) {
            return dl.error();
        }
        if (!verify_file_sha1(res.client_jar, client_sha1)) {
            std::filesystem::remove(res.client_jar, ec);
            return io::make_error("SHA-1 verification failed for downloaded client.jar (" + entry.id + ")");
        }
    }

    // Best-effort download of Russian localization (minecraft/lang/ru_ru.json) via assetIndex
    if (detail.contains("assetIndex") && detail["assetIndex"].is_object() &&
        detail["assetIndex"].contains("url") && detail["assetIndex"]["url"].is_string()) {
        const std::string idx_url = detail["assetIndex"]["url"].get<std::string>();
        notify("Checking assetIndex for ru_ru.json...");
        if (auto idx_body = http_get_string(idx_url, http_options)) {
            try {
                const auto idx_json = nlohmann::json::parse(idx_body.value());
                if (idx_json.contains("objects") && idx_json["objects"].is_object()) {
                    const auto& objs = idx_json["objects"];
                    const std::string key = objs.contains("minecraft/lang/ru_ru.json")
                        ? "minecraft/lang/ru_ru.json"
                        : (objs.contains("minecraft/lang/ru_ru.lang") ? "minecraft/lang/ru_ru.lang" : "");
                    if (!key.empty() && objs[key].contains("hash") && objs[key]["hash"].is_string()) {
                        const std::string hash = objs[key]["hash"].get<std::string>();
                        if (hash.size() >= 2) {
                            if (verify_file_sha1(res.ru_lang_json, hash)) {
                                res.ru_lang_installed = true;
                            } else {
                                const std::string lang_url =
                                    "https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash;
                                if (http_download_file(lang_url, res.ru_lang_json, {}, http_options).ok() &&
                                    verify_file_sha1(res.ru_lang_json, hash)) {
                                    res.ru_lang_installed = true;
                                }
                            }
                        }
                    }

                    // Official Mojang built-in Programmer Art resource pack (classic Minecraft textures)
                    constexpr const char* kProgArtKey = "minecraft/resourcepacks/programmer_art.zip";
                    if (objs.contains(kProgArtKey) && objs[kProgArtKey].contains("hash") &&
                        objs[kProgArtKey]["hash"].is_string()) {
                        const std::string hash = objs[kProgArtKey]["hash"].get<std::string>();
                        if (hash.size() >= 2) {
                            if (verify_file_sha1(res.programmer_art_zip, hash)) {
                                res.programmer_art_installed = true;
                            } else {
                                notify("Downloading official Programmer Art pack...");
                                const std::string pa_url =
                                    "https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash;
                                if (http_download_file(pa_url, res.programmer_art_zip, {}, http_options).ok() &&
                                    verify_file_sha1(res.programmer_art_zip, hash)) {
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

    // Save compact version metadata JSON
    nlohmann::json meta = {
        {"id", entry.id},
        {"type", entry.type},
        {"release_time", entry.release_time},
        {"client_sha1", client_sha1},
        {"ru_lang_installed", res.ru_lang_installed},
        {"programmer_art_installed", res.programmer_art_installed}
    };
    std::ofstream meta_out(res.version_dir / "meta.json", std::ios::binary | std::ios::trunc);
    if (meta_out) {
        meta_out << meta.dump(2) << '\n';
    }

    return res;
}

} // namespace mmep::net
