// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/coords.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {

// Граница мира (World Border) из level.dat (поддержка классического Border* и 1.21.9+/26.x world_border).
struct WorldBorderInfo {
    bool present_in_level_dat = false;
    double center_x = 0.0;
    double center_z = 0.0;
    double size = kMinecraftWorldBorderDefaultSize; // По умолчанию 59,999,968 (±29,999,984)
    double damage_per_block = 0.2;
    double safe_zone = 5.0;
    double warning_blocks = 5.0;
    double warning_time = 15.0;

    [[nodiscard]] double min_x() const noexcept { return center_x - size * 0.5; }
    [[nodiscard]] double max_x() const noexcept { return center_x + size * 0.5; }
    [[nodiscard]] double min_z() const noexcept { return center_z - size * 0.5; }
    [[nodiscard]] double max_z() const noexcept { return center_z + size * 0.5; }
    [[nodiscard]] bool contains_xz(double x, double z) const noexcept {
        return x >= min_x() && x <= max_x() && z >= min_z() && z <= max_z();
    }
};

// Позиция и данные игрока мира (одиночная игра level.dat/Data/Player и серверные playerdata/*.dat).
struct WorldPlayerInfo {
    std::string uuid;
    std::string name;
    bool is_singleplayer = false;
    double x = 0.0;
    double y = 64.0;
    double z = 0.0;
    float yaw_deg = 0.0f;
    float pitch_deg = 0.0f;
    std::string dimension = "minecraft:overworld";
    int game_type = -1; // 0=Survival, 1=Creative, 2=Adventure, 3=Spectator
    std::int64_t last_modified_unix = 0;
};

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

// Чтение и атомарная запись World Border в level.dat.
[[nodiscard]] WorldBorderInfo read_world_border(const std::filesystem::path& world_dir);
[[nodiscard]] io::Result<bool> write_world_border(
    const std::filesystem::path& world_dir,
    const WorldBorderInfo& border);

// Сканирует игроков одиночного и серверного мира (level.dat/Data/Player, playerdata/*.dat, usercache.json). Read-only!
[[nodiscard]] std::vector<WorldPlayerInfo> scan_world_players(const std::filesystem::path& world_dir);

// Сериализует и читает файл метаданных .mmep (атомарная запись).
[[nodiscard]] io::Result<std::string> serialize_mmep_metadata(const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> parse_mmep_metadata(std::string_view json_text);
[[nodiscard]] io::Result<bool> save_mmep_project_file(
    const std::filesystem::path& mmep_path,
    const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> load_mmep_project_file(
    const std::filesystem::path& mmep_path);

} // namespace mmep::world
