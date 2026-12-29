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

// Классификация типа аккаунта игрока по UUID (без путаницы между v4 лицензией, v3 offline/пираткой и Floodgate Bedrock).
enum class PlayerAccountKind : std::uint8_t {
    Unknown = 0,
    Singleplayer,
    Online,   // UUID v4 (лицензионный аккаунт Mojang/Microsoft)
    Offline,  // UUID v3 (MD5 "OfflinePlayer:<name>" — оффлайн-сервер / пиратка)
    Bedrock,  // Floodgate / Geyser (00000000-0000-0000-xxxx-xxxxxxxxxxxx)
};

// Позиция и данные игрока мира (одиночная игра level.dat/Data/Player и серверные playerdata/*.dat / 26.1+ players/data/*.dat).
// Оригинальное имя игрока (original_name / name) никогда не изменяется в сохранениях мира;
// custom_alias хранит опциональную локальную метку только для отображения в интерфейсе MMEP.
struct WorldPlayerInfo {
    std::string uuid;
    std::string name;          // Read-only оригинальное имя (из usercache/UUID или «Игрок ...»)
    std::string original_name; // Дубликат оригинального имени для гарантированной сохранности
    std::string custom_alias;  // Опциональная UI-метка (не влияет на сохран мира)
    bool is_singleplayer = false;
    bool name_resolved = false; // true если ник найден в кэше/bukkit/scoreboard/Essentials/Mojang/PlayerDB
    int uuid_version = 0;       // 3 = offline/пиратский (MD5 "OfflinePlayer:<name>"), 4 = лицензионный
    PlayerAccountKind account_kind = PlayerAccountKind::Unknown;
    double x = 0.0;
    double y = 64.0;
    double z = 0.0;
    float yaw_deg = 0.0f;
    float pitch_deg = 0.0f;
    std::string dimension = "minecraft:overworld";
    int game_type = -1; // 0=Survival, 1=Creative, 2=Adventure, 3=Spectator
    std::int64_t last_modified_unix = 0;

    [[nodiscard]] const std::string& display_name() const noexcept {
        if (!custom_alias.empty()) {
            return custom_alias;
        }
        return !original_name.empty() ? original_name : name;
    }
    [[nodiscard]] bool is_online_license() const noexcept {
        return account_kind == PlayerAccountKind::Online || (account_kind == PlayerAccountKind::Unknown && uuid_version == 4);
    }
    [[nodiscard]] bool is_offline_pirate() const noexcept {
        return account_kind == PlayerAccountKind::Offline || (account_kind == PlayerAccountKind::Unknown && uuid_version == 3);
    }
    [[nodiscard]] bool is_bedrock_floodgate() const noexcept {
        return account_kind == PlayerAccountKind::Bedrock;
    }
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
    std::vector<std::string> declared_mod_ids;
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

// Состояние камеры и 2D/3D вида в сессии .mmep v2.
struct MmepSessionCamera {
    int viewport_mode = 0; // 0=Map2D, 1=Perspective3D, 2=TopDownOrtho3D, 3=IsometricIndev
    double pos[3] = {0.0, 80.0, 0.0};
    double yaw_deg = -135.0;
    double pitch_deg = -35.264389682754654;
    double top_down_yaw_deg = 0.0;
    float fov_y_deg = 65.0f;
    double iso_target[3] = {0.0, 64.0, 0.0};
    double ortho_height = 48.0;
    float camera_speed = 24.0f;
    bool walk_physics = false;
    double map_center_x = 0.0;
    double map_center_z = 0.0;
    double map_pixels_per_block = 3.0;
};

// Состояние выделения, стриминга и фильтров 3D в сессии .mmep v2.
struct MmepSessionViewport {
    BlockPos selection_min{-16, 60, -16};
    BlockPos selection_max{16, 96, 16};
    BlockPos cursor_block{0, 64, 0};
    int stream_radius_chunks = 16;
    int surface_render_mode = 0;
    bool stream_auto_follow_camera = false;
    bool active_scene_whole_world = false;
    bool has_loaded_3d_scene = false;
    bool was_map_2d_loaded = false;
    bool show_grid = true;
    bool show_selection_box = true;
    bool enable_fog = false;
    bool enable_distant_lod = true;
    int lod_distance_chunks = 20;
    bool include_fluids = true;
    bool show_barrier_blocks = true;
    bool hide_plants = false;
    bool hide_stone_and_deepslate = false;
    int surface_margin_below = 8;
    std::string only_block_substring;
    std::vector<std::string> excluded_block_ids;
};

// Состояние базовых/глобальных ассетов в сессии .mmep v2.
struct MmepSessionAssets {
    std::string vanilla_client_jar;
    bool use_programmer_art = false;
    std::string programmer_art_path;
    std::vector<MmepLocalAssetEntry> global_mods;
    std::vector<MmepLocalAssetEntry> global_resource_packs;
};

// Состояние настроек экспорта и HD-скриншота в сессии .mmep v2.
struct MmepSessionExport {
    int export_format = 0;
    int export_preset = 0;
    float glb_scale = 1.0f;
    int glb_gutter_px = 4;
    bool glb_embed_textures = true;
    bool glb_double_sided = true;
    int glb_split_mode = 0;
    int glb_texture_mode = 0;
    int glb_rotate_y_turns = 0;
    bool glb_up_axis_z = false;
    float obj_scale = 1.0f;
    bool obj_export_textures = true;
    bool obj_flip_v = true;
    bool obj_split_groups = true;
    int obj_split_mode = 0;
    int obj_texture_mode = 1;
    int obj_atlas_gutter_px = 4;
    int obj_rotate_y_turns = 0;
    bool obj_up_axis_z = false;
    bool schem_vanilla_only = false;
    bool schem_include_be = true;
    std::string schem_name = "mmep_export";
    std::uint32_t hd_width = 3840;
    std::uint32_t hd_height = 2160;
    int hd_camera_mode = 0;
    int hd_target_bounds = 0;
    int hd_quarter_turn = 0;
    bool hd_transparent_bg = true;
};

struct MmepSavedLayerDelta {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    std::uint32_t base_idx = 0;
    std::uint32_t layer_idx = 0;
};

struct MmepSavedEditLayer {
    std::uint64_t id = 0;
    std::string name;
    bool visible = true;
    bool locked = false;
    bool has_clip_box = false;
    BlockPos clip_min{0, 0, 0};
    BlockPos clip_max{0, 0, 0};
    std::vector<std::string> state_palette;
    std::vector<MmepSavedLayerDelta> deltas;
};

// Файл метаданных и полной сессии проекта MMEP (.mmep JSON v1/v2).
struct MmepProjectMetadata {
    int format_version = 2;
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

    // Полное состояние рабочей сессии (.mmep v2; обратно совместимо с v1)
    bool has_session_state = false;
    MmepSessionCamera session_camera{};
    MmepSessionViewport session_viewport{};
    MmepSessionAssets session_assets{};
    MmepSessionExport session_export{};
    std::uint64_t active_edit_layer_id = 0;
    std::vector<MmepSavedEditLayer> edit_layers;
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
    const WorldBorderInfo& border,
    bool acquire_session_lock = true);

// Определяет, является ли папка миром мультиплеерного сервера (два контура: внутри world и в родителе).
[[nodiscard]] bool is_server_world(const std::filesystem::path& world_dir);

// Вычисляет Minecraft offline UUID v3 (RFC 4122 MD5 от UTF-8 "OfflinePlayer:<name>", без дефисов, нижний регистр).
[[nodiscard]] std::string compute_offline_player_uuid_v3_nodash(std::string_view player_name);

// Сканирует игроков одиночного и серверного мира (level.dat/Data/Player, playerdata/*.dat, usercache.json). Read-only!
[[nodiscard]] std::vector<WorldPlayerInfo> scan_world_players(const std::filesystem::path& world_dir);

// Схлопывает дубли одного игрока между оффлайн (UUID v3) и лицензионным (UUID v4) / одиночным профилями
// при точном совпадении распознанного ника (предпочитая одиночный -> более свежий .dat -> лицензию).
void deduplicate_world_players(std::vector<WorldPlayerInfo>& players);

// Сериализует и читает файл метаданных .mmep (атомарная запись).
[[nodiscard]] io::Result<std::string> serialize_mmep_metadata(const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> parse_mmep_metadata(std::string_view json_text);
[[nodiscard]] io::Result<bool> save_mmep_project_file(
    const std::filesystem::path& mmep_path,
    const MmepProjectMetadata& meta);
[[nodiscard]] io::Result<MmepProjectMetadata> load_mmep_project_file(
    const std::filesystem::path& mmep_path);

} // namespace mmep::world
