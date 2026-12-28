// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/jar_classifier.hpp"

#include <nlohmann/json.hpp>

#include <sstream>

namespace mmep::io {
namespace {

std::string trim(std::string_view sv) {
    const auto first = sv.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = sv.find_last_not_of(" \t\r\n");
    return std::string(sv.substr(first, last - first + 1));
}

std::string strip_toml_comment(std::string_view line) {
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

// Lightweight TOML key extractor for META-INF/(neoforge.)mods.toml [[mods]] section
void parse_mods_toml_metadata(const std::string& content, JarInspection& out) {
    std::istringstream iss(content);
    std::string line;
    bool in_mods_section = false;

    while (std::getline(iss, line)) {
        const std::string trimmed = trim(strip_toml_comment(line));
        if (trimmed.empty()) {
            continue;
        }
        if (trimmed.front() == '[') {
            in_mods_section = (trimmed == "[[mods]]");
            continue;
        }
        if (!in_mods_section) {
            continue;
        }
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim(std::string_view(trimmed).substr(0, eq));
        std::string val = trim(std::string_view(trimmed).substr(eq + 1));
        if (val.size() >= 2 &&
            ((val.front() == '"' && val.back() == '"') ||
             (val.front() == '\'' && val.back() == '\''))) {
            val = val.substr(1, val.size() - 2);
        }
        if (key == "modId" && !out.mod_id) {
            out.mod_id = val;
        } else if (key == "displayName" && !out.display_name) {
            out.display_name = val;
        } else if (key == "version" && !out.mod_version) {
            out.mod_version = val;
        }
    }
}

constexpr std::size_t kMaxJarMetaBytes = 4ULL * 1024ULL * 1024ULL;

void parse_version_json(const ZipArchive& archive, JarInspection& out) {
    if (!archive.contains("version.json")) {
        return;
    }
    auto text = archive.read_entry_string("version.json", kMaxJarMetaBytes);
    if (!text) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(text.value());
        if (j.contains("id") && j["id"].is_string()) {
            out.minecraft_version = j["id"].get<std::string>();
        }
        if (j.contains("world_version") && j["world_version"].is_number_integer()) {
            out.world_version = j["world_version"].get<std::int32_t>();
        }
        if (j.contains("series_id") && j["series_id"].is_string()) {
            out.series_id = j["series_id"].get<std::string>();
        }
    } catch (...) {
        // Ignore malformed version.json; classification still proceeds
    }
}

} // namespace

std::string_view jar_kind_to_string(JarKind kind) noexcept {
    switch (kind) {
        case JarKind::VanillaClient:        return "vanilla_client";
        case JarKind::VanillaServer:        return "vanilla_server";
        case JarKind::VanillaServerBundler: return "vanilla_server_bundler";
        case JarKind::ModFabric:            return "mod_fabric";
        case JarKind::ModQuilt:             return "mod_quilt";
        case JarKind::ModNeoForge:          return "mod_neoforge";
        case JarKind::ModForge:             return "mod_forge";
        case JarKind::ServerPaper:          return "server_paper";
        case JarKind::ServerSpigotBukkit:   return "server_spigot_bukkit";
        case JarKind::ResourcePack:         return "resource_pack";
        case JarKind::ModrinthModpack:      return "modrinth_modpack";
        case JarKind::Unknown:              return "unknown";
    }
    return "unknown";
}

JarInspection classify_archive(const ZipArchive& archive) {
    JarInspection info;
    info.entry_count = archive.entry_count();
    info.has_client_assets = archive.has_prefix("assets/minecraft/");
    info.has_legacy_terrain_atlas = archive.contains("terrain.png");
    info.has_mojang_license_file = archive.contains("LICENSE") || archive.contains("META-INF/LICENSE");
    info.has_pack_mcmeta = archive.contains("pack.mcmeta");

    parse_version_json(archive, info);

    // 1. Modrinth modpack (.mrpack)
    if (archive.contains("modrinth.index.json")) {
        info.kind = JarKind::ModrinthModpack;
        if (auto text = archive.read_entry_string("modrinth.index.json", kMaxJarMetaBytes)) {
            try {
                const auto j = nlohmann::json::parse(text.value());
                if (j.contains("name") && j["name"].is_string()) {
                    info.display_name = j["name"].get<std::string>();
                }
                if (j.contains("versionId") && j["versionId"].is_string()) {
                    info.mod_version = j["versionId"].get<std::string>();
                }
                if (j.contains("dependencies") && j["dependencies"].is_object() &&
                    j["dependencies"].contains("minecraft") && j["dependencies"]["minecraft"].is_string()) {
                    info.minecraft_version = j["dependencies"]["minecraft"].get<std::string>();
                }
            } catch (...) {}
        }
        return info;
    }

    // 2. Fabric mod
    if (archive.contains("fabric.mod.json")) {
        info.kind = JarKind::ModFabric;
        if (auto text = archive.read_entry_string("fabric.mod.json", kMaxJarMetaBytes)) {
            try {
                const auto j = nlohmann::json::parse(text.value());
                if (j.contains("id") && j["id"].is_string()) {
                    info.mod_id = j["id"].get<std::string>();
                }
                if (j.contains("name") && j["name"].is_string()) {
                    info.display_name = j["name"].get<std::string>();
                }
                if (j.contains("version") && j["version"].is_string()) {
                    info.mod_version = j["version"].get<std::string>();
                }
            } catch (...) {}
        }
        return info;
    }

    // 3. Quilt mod
    if (archive.contains("quilt.mod.json")) {
        info.kind = JarKind::ModQuilt;
        if (auto text = archive.read_entry_string("quilt.mod.json", kMaxJarMetaBytes)) {
            try {
                const auto j = nlohmann::json::parse(text.value());
                if (j.contains("quilt_loader") && j["quilt_loader"].is_object()) {
                    const auto& ql = j["quilt_loader"];
                    if (ql.contains("id") && ql["id"].is_string()) {
                        info.mod_id = ql["id"].get<std::string>();
                    }
                    if (ql.contains("version") && ql["version"].is_string()) {
                        info.mod_version = ql["version"].get<std::string>();
                    }
                    if (ql.contains("metadata") && ql["metadata"].is_object() &&
                        ql["metadata"].contains("name") && ql["metadata"]["name"].is_string()) {
                        info.display_name = ql["metadata"]["name"].get<std::string>();
                    }
                }
            } catch (...) {}
        }
        return info;
    }

    // 4. NeoForge mod
    if (archive.contains("META-INF/neoforge.mods.toml")) {
        info.kind = JarKind::ModNeoForge;
        if (auto text = archive.read_entry_string("META-INF/neoforge.mods.toml", kMaxJarMetaBytes)) {
            parse_mods_toml_metadata(text.value(), info);
        }
        return info;
    }

    // 5. Forge mod (modern or legacy mcmod.info)
    if (archive.contains("META-INF/mods.toml")) {
        info.kind = JarKind::ModForge;
        if (auto text = archive.read_entry_string("META-INF/mods.toml", kMaxJarMetaBytes)) {
            parse_mods_toml_metadata(text.value(), info);
        }
        return info;
    }
    if (archive.contains("mcmod.info")) {
        info.kind = JarKind::ModForge;
        if (auto text = archive.read_entry_string("mcmod.info")) {
            try {
                const auto j = nlohmann::json::parse(text.value());
                const nlohmann::json* mod_obj = nullptr;
                if (j.is_array() && !j.empty() && j[0].is_object()) {
                    mod_obj = &j[0];
                } else if (j.is_object() && j.contains("modList") && j["modList"].is_array() && !j["modList"].empty()) {
                    mod_obj = &j["modList"][0];
                }
                if (mod_obj != nullptr) {
                    if (mod_obj->contains("modid") && (*mod_obj)["modid"].is_string()) {
                        info.mod_id = (*mod_obj)["modid"].get<std::string>();
                    }
                    if (mod_obj->contains("name") && (*mod_obj)["name"].is_string()) {
                        info.display_name = (*mod_obj)["name"].get<std::string>();
                    }
                    if (mod_obj->contains("version") && (*mod_obj)["version"].is_string()) {
                        info.mod_version = (*mod_obj)["version"].get<std::string>();
                    }
                }
            } catch (...) {}
        }
        return info;
    }

    // 6. Paper / Paperclip forks
    if (archive.contains("io/papermc/paperclip/Main.class") ||
        archive.contains("META-INF/patches.list") ||
        archive.contains("patch.properties")) {
        info.kind = JarKind::ServerPaper;
        return info;
    }

    // 7. Spigot / CraftBukkit / Bukkit plugin
    if (archive.contains("plugin.yml") || archive.has_prefix("org/bukkit/")) {
        info.kind = JarKind::ServerSpigotBukkit;
        return info;
    }

    // 8. Vanilla 1.18+ server bundler
    if (archive.contains("META-INF/versions.list") && archive.contains("META-INF/main-class")) {
        info.kind = JarKind::VanillaServerBundler;
        return info;
    }

    // 9. Vanilla client JAR
    if (info.has_client_assets || info.has_legacy_terrain_atlas) {
        // Distinguish pure ResourcePack (assets + pack.mcmeta, no Java classes) from VanillaClient
        if (info.has_pack_mcmeta && !archive.contains("version.json") && !archive.has_prefix("net/minecraft/") &&
            !info.has_legacy_terrain_atlas && !archive.contains("META-INF/MANIFEST.MF")) {
            info.kind = JarKind::ResourcePack;
        } else {
            info.kind = JarKind::VanillaClient;
        }
        return info;
    }

    // 10. Vanilla server JAR (pre-1.18 or extracted inner server)
    if (archive.contains("version.json") || archive.has_prefix("net/minecraft/server/")) {
        info.kind = JarKind::VanillaServer;
        return info;
    }

    // 11. Standalone resource pack
    if (info.has_pack_mcmeta) {
        info.kind = JarKind::ResourcePack;
        return info;
    }

    info.kind = JarKind::Unknown;
    return info;
}

Result<JarInspection> inspect_jar_file(const std::filesystem::path& path) {
    auto zip = ZipArchive::open_file(path);
    if (!zip) {
        return zip.error();
    }
    return classify_archive(zip.value());
}

} // namespace mmep::io
