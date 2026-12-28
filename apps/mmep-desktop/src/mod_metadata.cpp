// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mod_metadata.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string_view>

namespace mmep::desktop {
namespace {

std::string trim_ws(std::string_view sv) {
    std::size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) {
        ++a;
    }
    std::size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) {
        --b;
    }
    return std::string(sv.substr(a, b - a));
}

constexpr std::size_t kMaxModMetadataEntryBytes = 2ULL * 1024ULL * 1024ULL; // 2 MiB UI-safe cap

std::string strip_toml_comment_quoted(std::string_view line) {
    bool in_double = false;
    bool in_single = false;
    bool escaped = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_double) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (c == '\\') {
                escaped = true;
                continue;
            }
            if (c == '"') {
                in_double = false;
            }
        } else if (in_single) {
            if (c == '\'') {
                in_single = false;
            }
        } else {
            if (c == '"') {
                in_double = true;
            } else if (c == '\'') {
                in_single = true;
            } else if (c == '#') {
                return std::string(line.substr(0, i));
            }
        }
    }
    return std::string(line);
}

std::string extract_toml_string_field(std::string_view text, std::string_view key, bool require_mods_section = true) {
    std::istringstream iss{std::string(text)};
    std::string line;
    bool in_mods_section = !require_mods_section;
    bool saw_mods_section = false;
    // Multiline TOML string state ('''...''' or """...""") so [headers], #comments, and key=val inside
    // multiline descriptions never corrupt section parsing or truncate subsequent fields!
    std::string multiline_delim;
    bool collecting_target = false;
    std::string collected_value;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!multiline_delim.empty()) {
            const std::size_t close_pos = line.find(multiline_delim);
            if (close_pos != std::string::npos) {
                if (collecting_target) {
                    if (!collected_value.empty()) collected_value.push_back('\n');
                    collected_value.append(line.substr(0, close_pos));
                    const std::string trimmed = trim_ws(collected_value);
                    multiline_delim.clear();
                    collecting_target = false;
                    if (!trimmed.empty() && trimmed.find("${") == std::string::npos) {
                        return trimmed;
                    }
                    collected_value.clear();
                } else {
                    multiline_delim.clear();
                }
            } else if (collecting_target) {
                if (!collected_value.empty()) collected_value.push_back('\n');
                collected_value.append(line);
            }
            continue;
        }

        const std::string clean = trim_ws(strip_toml_comment_quoted(line));
        if (clean.empty()) {
            continue;
        }
        if (clean.front() == '[') {
            if (require_mods_section) {
                if (clean == "[[mods]]") {
                    if (saw_mods_section) {
                        break;
                    }
                    in_mods_section = true;
                    saw_mods_section = true;
                } else {
                    in_mods_section = false;
                }
            }
            continue;
        }

        const std::size_t eq = clean.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string k = trim_ws(std::string_view(clean).substr(0, eq));
        std::string v = trim_ws(std::string_view(clean).substr(eq + 1));

        // Detect opening of a multiline literal (''') or basic (""") string even on non-matching keys
        // so we skip all lines inside it before resuming header/key parsing!
        const bool starts_ml_basic = v.starts_with("\"\"\"");
        const bool starts_ml_lit = v.starts_with("'''");
        if (starts_ml_basic || starts_ml_lit) {
            const std::string delim = starts_ml_basic ? "\"\"\"" : "'''";
            const std::size_t close_pos = v.find(delim, 3);
            if (close_pos == std::string::npos) {
                multiline_delim = delim;
                collecting_target = (in_mods_section && k == key);
                collected_value = collecting_target ? v.substr(3) : std::string{};
                continue;
            }
            if (in_mods_section && k == key) {
                const std::string inner = trim_ws(std::string_view(v).substr(3, close_pos - 3));
                if (!inner.empty() && inner.find("${") == std::string::npos) {
                    return inner;
                }
            }
            continue;
        }

        if (!in_mods_section || k != key) {
            continue;
        }
        if (v.size() >= 2 &&
            ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
            v = v.substr(1, v.size() - 2);
        }
        if (!v.empty() && v.find("${") == std::string::npos) {
            return v;
        }
    }
    return {};
}

std::string strip_jar_suffixes(std::string filename) {
    auto ends_ci = [](std::string_view s, std::string_view suf) {
        if (s.size() < suf.size()) return false;
        const std::size_t off = s.size() - suf.size();
        for (std::size_t i = 0; i < suf.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(s[off + i])) !=
                std::tolower(static_cast<unsigned char>(suf[i]))) {
                return false;
            }
        }
        return true;
    };
    if (ends_ci(filename, ".disabled")) {
        filename.resize(filename.size() - 9);
    }
    if (ends_ci(filename, ".jar") || ends_ci(filename, ".zip")) {
        filename.resize(filename.size() - 4);
    }
    return filename;
}

} // namespace

ModFileMetadata inspect_local_mod_metadata(const std::filesystem::path& path) {
    ModFileMetadata meta{};
    meta.probed = true;
    meta.display_name = strip_jar_suffixes(mmep::io::path_to_utf8(path.filename()));
    meta.loader = "JAR/ZIP";

    std::error_code ec;
    if (std::filesystem::is_directory(path, ec) && !ec) {
        meta.is_directory = true;
        meta.loader = "Папка";
        const auto mcmeta = path / "pack.mcmeta";
        if (std::filesystem::is_regular_file(mcmeta, ec) && !ec) {
            meta.loader = "ResourcePack";
            const auto sz = std::filesystem::file_size(mcmeta, ec);
            if (!ec && sz > 0 && sz <= kMaxModMetadataEntryBytes) {
                std::ifstream ifs(mcmeta, std::ios::binary);
                std::string text(static_cast<std::size_t>(sz), '\0');
                if (ifs && ifs.read(text.data(), static_cast<std::streamsize>(text.size()))) {
                    try {
                        const auto j = nlohmann::json::parse(text, nullptr, false);
                        if (j.is_object() && j.contains("pack") && j["pack"].is_object()) {
                            const auto& pk = j["pack"];
                            if (pk.contains("description") && pk["description"].is_string()) {
                                meta.description = pk["description"].get<std::string>();
                            } else if (pk.contains("description") && pk["description"].is_object() &&
                                       pk["description"].contains("text") && pk["description"]["text"].is_string()) {
                                meta.description = pk["description"]["text"].get<std::string>();
                            }
                            if (pk.contains("pack_format") && pk["pack_format"].is_number_integer()) {
                                meta.version = "format " + std::to_string(pk["pack_format"].get<int>());
                            }
                        }
                    } catch (...) {}
                }
            }
        }
        const auto assets_dir = path / "assets";
        if (std::filesystem::is_directory(assets_dir, ec) && !ec) {
            std::size_t visited = 0;
            std::error_code it_ec;
            for (auto it = std::filesystem::recursive_directory_iterator(
                     assets_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
                 !it_ec && it != std::filesystem::recursive_directory_iterator() && visited < 4096;
                 it.increment(it_ec)) {
                std::error_code fec;
                if (!it->is_regular_file(fec) || fec) continue;
                ++visited;
                std::string rel = mmep::io::path_to_utf8(it->path().lexically_relative(path));
                std::replace(rel.begin(), rel.end(), '\\', '/');
                if (rel.find("/textures/block/") != std::string::npos && rel.ends_with(".png")) {
                    ++meta.texture_count;
                } else if (rel.find("/models/block/") != std::string::npos && rel.ends_with(".json")) {
                    ++meta.model_count;
                }
            }
        }
        return meta;
    }

    if (std::filesystem::is_regular_file(path, ec) && !ec) {
        meta.file_size_bytes = std::filesystem::file_size(path, ec);
        if (ec) {
            meta.file_size_bytes = 0;
        }
    }

    auto zip_res = mmep::io::ZipArchive::open_file(path);
    if (!zip_res) {
        return meta;
    }
    const auto& zip = zip_res.value();

    // Подсчёт ассетов (текстуры и модели блоков) внутри архива
    for (const auto& name : zip.list_entries()) {
        if (name.starts_with("assets/")) {
            if (name.find("/textures/block/") != std::string::npos && name.ends_with(".png")) {
                ++meta.texture_count;
            } else if (name.find("/models/block/") != std::string::npos && name.ends_with(".json")) {
                ++meta.model_count;
            }
        }
    }

    // 1. Fabric (fabric.mod.json)
    if (auto fm = zip.read_entry_string("fabric.mod.json", kMaxModMetadataEntryBytes); fm.ok()) {
        meta.loader = "Fabric";
        try {
            const auto j = nlohmann::json::parse(fm.value(), nullptr, false);
            if (j.is_object()) {
                if (j.contains("name") && j["name"].is_string() && !j["name"].get<std::string>().empty()) {
                    meta.display_name = j["name"].get<std::string>();
                }
                if (j.contains("id") && j["id"].is_string()) {
                    meta.mod_id = j["id"].get<std::string>();
                }
                if (j.contains("version") && j["version"].is_string()) {
                    meta.version = j["version"].get<std::string>();
                }
                if (j.contains("description") && j["description"].is_string()) {
                    meta.description = j["description"].get<std::string>();
                }
                if (j.contains("authors") && j["authors"].is_array()) {
                    for (const auto& a : j["authors"]) {
                        std::string aname;
                        if (a.is_string()) {
                            aname = a.get<std::string>();
                        } else if (a.is_object() && a.contains("name") && a["name"].is_string()) {
                            aname = a["name"].get<std::string>();
                        }
                        if (!aname.empty()) {
                            if (!meta.authors.empty()) meta.authors += ", ";
                            meta.authors += aname;
                        }
                    }
                }
            }
        } catch (...) {}
        return meta;
    }

    // 2. Quilt (quilt.mod.json)
    if (auto qm = zip.read_entry_string("quilt.mod.json", kMaxModMetadataEntryBytes); qm.ok()) {
        meta.loader = "Quilt";
        try {
            const auto j = nlohmann::json::parse(qm.value(), nullptr, false);
            if (j.is_object() && j.contains("quilt_loader") && j["quilt_loader"].is_object()) {
                const auto& ql = j["quilt_loader"];
                if (ql.contains("id") && ql["id"].is_string()) {
                    meta.mod_id = ql["id"].get<std::string>();
                }
                if (ql.contains("version") && ql["version"].is_string()) {
                    meta.version = ql["version"].get<std::string>();
                }
                if (ql.contains("metadata") && ql["metadata"].is_object()) {
                    const auto& md = ql["metadata"];
                    if (md.contains("name") && md["name"].is_string() && !md["name"].get<std::string>().empty()) {
                        meta.display_name = md["name"].get<std::string>();
                    }
                    if (md.contains("description") && md["description"].is_string()) {
                        meta.description = md["description"].get<std::string>();
                    }
                }
            }
        } catch (...) {}
        return meta;
    }

    // 3. NeoForge / Forge (META-INF/neoforge.mods.toml or META-INF/mods.toml)
    std::string toml_text;
    if (auto nf = zip.read_entry_string("META-INF/neoforge.mods.toml", kMaxModMetadataEntryBytes); nf.ok()) {
        meta.loader = "NeoForge";
        toml_text = std::move(nf.value());
    } else if (auto fg = zip.read_entry_string("META-INF/mods.toml", kMaxModMetadataEntryBytes); fg.ok()) {
        meta.loader = "Forge";
        toml_text = std::move(fg.value());
    }
    if (!toml_text.empty()) {
        if (std::string dn = extract_toml_string_field(toml_text, "displayName"); !dn.empty()) {
            meta.display_name = std::move(dn);
        }
        meta.mod_id = extract_toml_string_field(toml_text, "modId");
        meta.version = extract_toml_string_field(toml_text, "version");
        meta.authors = extract_toml_string_field(toml_text, "authors");
        meta.description = extract_toml_string_field(toml_text, "description");
        if (meta.version.empty()) {
            if (auto mf = zip.read_entry_string("META-INF/MANIFEST.MF", kMaxModMetadataEntryBytes); mf.ok()) {
                std::istringstream iss(mf.value());
                std::string line;
                while (std::getline(iss, line)) {
                    if (line.starts_with("Implementation-Version:")) {
                        meta.version = trim_ws(std::string_view(line).substr(23));
                        break;
                    }
                }
            }
        }
        return meta;
    }

    // 4. Legacy Forge (mcmod.info)
    if (auto mcmod = zip.read_entry_string("mcmod.info", kMaxModMetadataEntryBytes); mcmod.ok()) {
        meta.loader = "Forge";
        try {
            const auto j = nlohmann::json::parse(mcmod.value(), nullptr, false);
            const nlohmann::json* arr = nullptr;
            if (j.is_array()) {
                arr = &j;
            } else if (j.is_object() && j.contains("modList") && j["modList"].is_array()) {
                arr = &j["modList"];
            }
            if (arr != nullptr && !arr->empty() && (*arr)[0].is_object()) {
                const auto& m0 = (*arr)[0];
                if (m0.contains("name") && m0["name"].is_string() && !m0["name"].get<std::string>().empty()) {
                    meta.display_name = m0["name"].get<std::string>();
                }
                if (m0.contains("modid") && m0["modid"].is_string()) {
                    meta.mod_id = m0["modid"].get<std::string>();
                }
                if (m0.contains("version") && m0["version"].is_string()) {
                    meta.version = m0["version"].get<std::string>();
                }
                if (m0.contains("description") && m0["description"].is_string()) {
                    meta.description = m0["description"].get<std::string>();
                }
            }
        } catch (...) {}
        return meta;
    }

    // 5. Resource pack (pack.mcmeta)
    if (auto pm = zip.read_entry_string("pack.mcmeta", kMaxModMetadataEntryBytes); pm.ok()) {
        meta.loader = "ResourcePack";
        try {
            const auto j = nlohmann::json::parse(pm.value(), nullptr, false);
            if (j.is_object() && j.contains("pack") && j["pack"].is_object()) {
                const auto& pk = j["pack"];
                if (pk.contains("description") && pk["description"].is_string()) {
                    meta.description = pk["description"].get<std::string>();
                }
                if (pk.contains("pack_format") && pk["pack_format"].is_number_integer()) {
                    meta.version = "fmt " + std::to_string(pk["pack_format"].get<int>());
                }
            }
        } catch (...) {}
        return meta;
    }

    return meta;
}

const ModFileMetadata& ModMetadataCache::get(const std::filesystem::path& path) {
    const std::string key = mmep::io::path_to_utf8(path);
    if (auto it = cache_.find(key); it != cache_.end()) {
        return it->second;
    }
    auto [ins_it, ok] = cache_.emplace(key, inspect_local_mod_metadata(path));
    (void)ok;
    return ins_it->second;
}

void ModMetadataCache::invalidate(const std::filesystem::path& path) {
    cache_.erase(mmep::io::path_to_utf8(path));
}

void ModMetadataCache::clear() {
    cache_.clear();
}

} // namespace mmep::desktop
