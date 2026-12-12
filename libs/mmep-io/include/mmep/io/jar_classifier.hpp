// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/io/zip_archive.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace mmep::io {

enum class JarKind {
    Unknown,
    VanillaClient,
    VanillaServer,
    VanillaServerBundler,
    ModFabric,
    ModQuilt,
    ModNeoForge,
    ModForge,
    ServerPaper,
    ServerSpigotBukkit,
    ResourcePack,
    ModrinthModpack,
};

[[nodiscard]] std::string_view jar_kind_to_string(JarKind kind) noexcept;

struct JarInspection {
    JarKind kind = JarKind::Unknown;

    // Populated for Vanilla JARs (>= 18w47b) or Modrinth modpacks
    std::optional<std::string> minecraft_version;
    std::optional<std::int32_t> world_version; // DataVersion
    std::optional<std::string> series_id;

    // Populated for Mods / Modpacks
    std::optional<std::string> mod_id;
    std::optional<std::string> display_name;
    std::optional<std::string> mod_version;

    // Structural markers
    bool has_client_assets = false;
    bool has_legacy_terrain_atlas = false;
    bool has_mojang_license_file = false; // Present in 26.1+ unobfuscated JARs
    bool has_pack_mcmeta = false;
    std::size_t entry_count = 0;
};

[[nodiscard]] JarInspection classify_archive(const ZipArchive& archive);
[[nodiscard]] Result<JarInspection> inspect_jar_file(const std::filesystem::path& path);

} // namespace mmep::io
