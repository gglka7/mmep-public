// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {

// Краткая сводка по миру Minecraft (для панели информации и метаданных .mmep).
struct WorldSummary {
    std::string folder_name;
    std::string level_name;
    std::int32_t data_version = 0;
    std::string mc_version_label;
    std::string game_type_label;
    bool hardcore = false;
    bool allow_commands = false;
    bool has_level_dat = false;
    std::size_t dimension_count = 0;
    std::size_t region_file_count = 0;
    std::size_t chunk_count = 0;
    std::uint64_t disk_size_bytes = 0;
    std::int64_t last_played_ms = 0;
};

// Одна запись в журнале изменений мира (хранится в метаданных проекта .mmep).
struct WorldHistoryEntry {
    std::int64_t timestamp_unix = 0;
    std::string action;
    std::string detail;
    std::string layer_name;
    std::size_t blocks_changed = 0;
    std::size_t chunks_touched = 0;
};

// Снимок описания локального источника ресурсов в проекте .mmep.
struct MmepLocalAssetEntry {
    std::string path;
    bool enabled = true;
};

// Файл метаданных и истории изменений проекта MMEP (.mmep JSON).
struct MmepProjectMetadata {
    int format_version = 1;
    std::string mmep_version = "0.0.1";
    std::string world_name;
    std::string world_path;
    std::string dimension_id = "minecraft:overworld";
    std::int32_t data_version = 0;
    std::int64_t created_unix = 0;
    std::int64_t updated_unix = 0;
    std::uint64_t total_edits = 0;
    bool safe_copy_mode = true;
    std::vector<MmepLocalAssetEntry> local_mods;
    std::vector<MmepLocalAssetEntry> local_resource_packs;
    std::vector<WorldHistoryEntry> history;
};

// Определяет ориентировочную версию Minecraft по DataVersion.
[[nodiscard]] std::string data_version_to_mc_label(std::int32_t data_version);

// Быстро собирает сводку по папке мира (level.dat, число .mca, размер на диске). Read-only!
[[nodiscard]] WorldSummary inspect_world_summary(
    const std::filesystem::path& world_dir,
    std::string_view active_dimension_id = "minecraft:overworld",
    std::size_t known_chunk_count = 0);

// Сериализует и читает файл метаданных .mmep (атомарная запись).
[[nodiscard]] io::Result<std::string> serialize_mmep_metadata(const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> parse_mmep_metadata(std::string_view json_text);
[[nodiscard]] io::Result<bool> save_mmep_project_file(
    const std::filesystem::path& mmep_path,
    const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> load_mmep_project_file(
    const std::filesystem::path& mmep_path);

} // namespace mmep::world
