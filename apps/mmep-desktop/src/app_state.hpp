// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_settings.hpp"
#include "block_catalog.hpp"
#include "mod_metadata.hpp"
#include "ui_theme.hpp"
#include "ui_thumbnails.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/lua_plugin_codec.hpp"
#include "mmep/net/modrinth_client.hpp"
#include "mmep/net/mojang_versions.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/render/voxel_raycast.hpp"
#include "mmep/render/voxel_renderer.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/brush_ops.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/edit_layers.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mmep::desktop {

enum class ViewportMode {
    Map2D          = 0, // 2D Карта (вид сверху, выделение области ЛКМ)
    Perspective3D  = 1, // 3D (свободная перспектива Reverse-Z)
    TopDownOrtho3D = 2, // Орто Сверху (3D-ортография строго сверху)
    IsometricIndev = 3, // 2.5D Indev (классическая орто-изометрия)
};

// Режимы рабочего пространства в стиле Blender (верхние вкладки)
enum class StudioWorkspace {
    Overview  = 0, // Обзор: чистый 2D/3D вьюпорт + сводка мира
    Editing   = 1, // Редактирование: полная 3-колоночная студия (Проект/Слои + Вьюпорт + Редактор/Фильтр)
    Resources = 2, // Ресурсы: полноразмерный менеджер модов, ресурспаков, client.jar и Modrinth
    Export    = 3, // Экспорт: выделенная студия экспорта с калькулятором размера, тайлами и 2D-превью
};

struct ExportEstimate {
    std::int64_t width = 0;
    std::int64_t height = 0;
    std::int64_t length = 0;
    std::int64_t volume_blocks = 0;
    std::int64_t chunks_count = 0;
    int tiles_x = 1;
    int tiles_z = 1;
    int total_tiles = 1;
    std::uint64_t estimated_triangles = 0;
    std::uint64_t estimated_bytes = 0;
    bool is_huge_warning = false;
};

[[nodiscard]] std::string_view viewport_mode_label(ViewportMode mode) noexcept;

enum class GpuBackendPreference {
    Auto       = 0,
    Vulkan     = 1,
    Direct3D12 = 2,
};

[[nodiscard]] std::string_view gpu_backend_pref_label(GpuBackendPreference pref) noexcept;
[[nodiscard]] std::string_view gpu_backend_cli_arg(GpuBackendPreference pref) noexcept;

enum class EditorTool {
    SelectBox   = 0,
    BrushCube   = 1,
    BrushSphere = 2,
    BrushSmooth = 3,
    BrushBiome  = 4,
    Eyedropper  = 5,
    PasteStamp  = 6,
};

[[nodiscard]] std::string_view editor_tool_label(EditorTool tool) noexcept;

enum class ExportFormat {
    Glb     = 0,
    Obj     = 1,
    SchemV2 = 2,
};

enum class ExportPreset {
    BlenderGlb      = 0,
    BlenderObj      = 1,
    MineImatorSchem = 2,
    ModpackFullGlb  = 3,
};

[[nodiscard]] std::string_view export_preset_label(ExportPreset preset) noexcept;

enum class StatusSeverity {
    Info,
    Success,
    Warning,
    Error,
};

struct StatusEntry {
    StatusSeverity severity = StatusSeverity::Info;
    std::string text;
};

enum class DialogAction {
    None = 0,
    OpenWorldFolder,
    ScanInstanceFolder,
    SelectVanillaJar,
    AddModFile,
    AddModsFolder,
    AddResourcePackFile,
    AddResourcePackFolder,
    SaveProfileJson,
    LoadProfileJson,
    ExportOutputFile,
    ExportIndevPng,
    ImportMrpackFile,
    ImportSchemFile,
    OpenStructureAsWorld,
    SaveWorldCopyFolder,
    SaveMmepProjectFile,
    LoadMmepProjectFile,
    AddLocalModFile,
    AddLocalModsFolder,
    AddLocalResourcePackFile,
    AddLocalResourcePackFolder,
    SelectSessionVanillaJar,
    ExportSettingsJson,
    ImportSettingsJson,
    SaveAdapterTemplateJson,
    AddLuaPluginFile,
    SaveLuaPluginTemplate,
    SaveEmbeddedLuaSkillDoc,
    SaveEmbeddedModdingApiDoc,
};

enum class HdScreenshotCameraMode {
    IndevAutoFit = 0, // Классическая 2.5D изометрия Indev с точным авто-вписыванием бокса
    TopDownOrtho = 1, // Строго сверху (Орто Сверху) с авто-вписыванием
    CurrentView  = 2, // Текущий ракурс 3D-камеры вьюпорта
};

enum class HdScreenshotTargetBounds {
    LoadedScene  = 0, // Вся загруженная 3D-сцена (по точным границам геометрии)
    SelectionBox = 1, // Только выделенная область (Selection Box)
};

struct HdScreenshotConfig {
    std::uint32_t width = 3840;
    std::uint32_t height = 2160;
    HdScreenshotCameraMode camera_mode = HdScreenshotCameraMode::IndevAutoFit;
    HdScreenshotTargetBounds target_bounds = HdScreenshotTargetBounds::LoadedScene;
    int ind_quarter_turn = 0; // 0..3 (поворот Indev на 90°)
    bool transparent_bg = true;
    bool include_grid = false;
    bool clip_to_selection = true; // Обрезать 3D-рендер строго по рамке SelectionBox
    bool auto_fit_y = true;        // Автоматически поджимать Y по невоздушным блокам выделения
    bool show_frame_overlay = false; // Паспарту-рамка точного соотношения сторон HD PNG во вьюпорте
    std::filesystem::path pending_output_path;
    bool exit_after_export = false;
};

struct DialogEvent {
    DialogAction action = DialogAction::None;
    std::filesystem::path path;
    std::vector<std::filesystem::path> paths;
    bool cancelled = false;
};

struct DialogQueue {
    std::mutex mutex;
    std::deque<DialogEvent> pending;

    void push(DialogAction action, std::filesystem::path path);
    void push_many(DialogAction action, std::vector<std::filesystem::path> paths);
    void push_cancelled(DialogAction action);
    [[nodiscard]] std::vector<DialogEvent> drain();
};

struct BlockPropertyDraft {
    std::string key;
    std::string value;
};

enum class SurfaceRenderMode {
    Auto           = 0, // Авто (переходит в «Поверхность» при > N чанков)
    ForceSurface   = 1, // Всегда только поверхность и обрывы
    ForceFullCaves = 2, // Всегда полная геометрия с пещерами и подземельями
};

struct Stream3DBatch {
    bool reset_scene = false;
    bool has_y_bounds = false;
    bool batched_4x4 = false;
    int atlas_w = 0;
    int atlas_h = 0;
    mmep::world::BlockPos origin{0, 0, 0};
    mmep::world::BlockPos bounds_min{0, 0, 0};
    mmep::world::BlockPos bounds_max{0, 0, 0};
    int dirty_y_start = 0;
    int dirty_y_height = 0;
    std::vector<std::uint8_t> atlas_rgba_slice;
    std::size_t atlas_texture_count = 0;
    std::vector<mmep::render::PackedChunkMesh> chunks;
    std::vector<mmep::world::ChunkPos> detailed_covered_chunks;
    std::vector<mmep::world::ChunkPos> evict_chunks;
    std::vector<mmep::world::ChunkPos> evict_detailed_chunks;
    std::vector<mmep::render::PackedChunkMesh> lod_chunks;
    std::vector<mmep::world::ChunkPos> evict_lod_chunks;
    std::vector<mmep::world::ChunkPos> lod_covered_chunks;
    std::vector<mmep::world::ChunkPos> lod_removed_covered_chunks;
};

struct BackgroundJobState {
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    bool is_streaming_3d = false;
    bool is_bulk_edit = false;
    bool is_map_2d_on_worker = false;
    std::atomic<bool> cancel_requested{false};
    std::string stage;
    std::size_t progress_done = 0;
    std::size_t progress_total = 0;

    bool has_mesh_stats = false;
    mmep::mesher::MeshStats last_mesh_stats;
    std::size_t last_texture_count = 0;
    std::string last_export_summary;

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;

    bool post_edit_remesh_needed = false;
    bool post_edit_refresh_map = false;
    mmep::world::BlockPos post_edit_lo{0, 0, 0};
    mmep::world::BlockPos post_edit_hi{0, 0, 0};

    std::deque<Stream3DBatch> stream_batches;
};

struct Map2DJobState {
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    std::string stage;
    std::atomic<bool> cancel_requested{false};

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;

    std::optional<mmep::render::Map2DImage> ready_map;
};

struct MissingModReport {
    std::string mod_namespace;
    std::size_t missing_blocks = 0; // Кол-во блоков без модели в последней 3D-сцене
    std::size_t unique_ids = 0;     // Уникальных ID блоков этого namespace в загруженных чанках
    std::vector<std::string> sample_blocks;
    bool declared_in_level_dat = false;
    bool mounted_in_vfs = false;

    [[nodiscard]] bool is_datapack_or_server_only() const noexcept {
        return missing_blocks == 0 && unique_ids == 0 && declared_in_level_dat;
    }
};

struct ModrinthBrowserState {
    // Поля фильтров (UI-поток)
    std::string query;
    mmep::net::ModrinthProjectType project_type = mmep::net::ModrinthProjectType::Mod;
    std::string game_version;
    int loader_idx = 0;    // 0=Любой, 1=fabric, 2=forge, 3=neoforge, 4=quilt
    int category_idx = 0;  // 0=Любая категория (список зависит от типа: моды vs ресурспаки)
    mmep::net::ModrinthSortIndex sort = mmep::net::ModrinthSortIndex::Relevance;
    std::uint32_t offset = 0;
    bool append_next_results = false;
    bool mount_into_session = false; // Подключать скачанное напрямую в текущую карту (сессию)
    bool target_mount_into_session = false; // Зафиксированный режим монтирования на момент старта загрузки
    std::uint64_t target_doc_id = 0;        // Зафиксированный ID вкладки-получателя (защита от переключения вкладки)
    bool download_required_deps = true; // Автоматически докачивать обязательные зависимости (как в Prism Launcher)
    bool focus_tab_requested = false;

    // Результаты поиска и версий (UI-поток)
    std::vector<mmep::net::ModrinthProjectHit> hits;
    std::uint32_t total_hits = 0;
    int selected_hit_idx = -1;
    std::string versions_project_id;
    std::vector<mmep::net::ModrinthVersion> versions;
    int selected_version_idx = 0;

    // Синхронизация фонового сетевого потока
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    std::string stage;
    std::uint64_t progress_now = 0;
    std::uint64_t progress_total = 0;

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;

    std::optional<mmep::net::ModrinthSearchResult> ready_search;
    std::optional<std::pair<std::string, std::vector<mmep::net::ModrinthVersion>>> ready_versions;
    std::vector<std::filesystem::path> ready_mount_mods;
    std::vector<std::filesystem::path> ready_mount_resource_packs;
    std::set<std::string> selected_missing_mods;

    // Неблокирующая фоновая загрузка иконок проектов Modrinth (32x32/64x64)
    mutable std::mutex icon_mutex;
    bool icon_worker_running = false;
    bool icon_worker_finished = false;
    std::atomic<bool> icon_cancel_requested{false};
    std::deque<std::string> icon_queue;
    std::set<std::string> icon_requested;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> ready_icons;
};

struct PlayerLookupJobState {
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    std::atomic<bool> cancel_requested{false};
    std::uint64_t world_gen = 0;
    std::string stage;
    std::uint64_t progress_now = 0;
    std::uint64_t progress_total = 0;

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;

    std::optional<std::vector<mmep::world::WorldPlayerInfo>> ready_scanned_players;
    bool trigger_online_lookup_after_scan = false;
    std::unordered_map<std::string, std::string> ready_resolved_names;
};

struct MojangDownloaderState {
    // UI-поток
    std::string search_query;
    bool show_snapshots = false;
    bool auto_fetch_attempted = false;
    mmep::net::ManifestSource manifest_source = mmep::net::ManifestSource::FrozenBuildSnapshot;
    std::string manifest_source_note;
    std::vector<mmep::net::MojangVersionEntry> all_versions;
    std::string selected_version_id;

    // Фоновый поток загрузки с piston-meta.mojang.com + резервные зеркала и кэш
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    std::uint64_t target_doc_id = 0; // Исходная вкладка (0 = глобальный профиль)
    std::string stage;
    std::uint64_t progress_now = 0;
    std::uint64_t progress_total = 0;

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;

    std::optional<mmep::net::ManifestFetchResult> ready_manifest;
    std::optional<std::filesystem::path> ready_client_jar;
    std::optional<std::filesystem::path> ready_programmer_art_zip;
};

struct Map2DViewState {
    double center_x = 0.0;
    double center_z = 0.0;
    double pixels_per_block = 3.0;

    bool show_chunk_grid = true;
    bool show_region_grid = true;
    bool show_camera_marker = true;
    bool show_world_border = true;
    bool show_players = true;

    bool dragging_pan = false;
    bool dragging_select = false;
    int drag_edge_mask = 0; // 0=новая рамка, биты: 1=minX, 2=maxX, 4=minZ, 8=maxZ
    std::int32_t select_anchor_x = 0;
    std::int32_t select_anchor_z = 0;
};

struct AutosaveVersionEntry {
    std::filesystem::path dir;
    std::string kind_label;
    mmep::world::AutosaveSnapshotInfo info;
    bool has_session_snapshot = false;
};

struct GlobalAutosaveEntry {
    std::string world_name;
    std::filesystem::path world_dir;
    std::string dimension_id;
    std::filesystem::path root_dir;
    std::filesystem::path latest_snapshot_dir;
    std::string kind_label;
    std::size_t chunk_count = 0;
    std::size_t version_count = 0;
    std::int64_t saved_at_unix = 0;
    bool has_session_snapshot = false;
};

struct WorldDocument {
    std::uint64_t id = 0;
    std::string display_name;
    std::filesystem::path world_dir;
    std::filesystem::path temp_workspace_dir; // Непустой только для временных миров открытых структур (.litematic/.schem/.nbt)
    bool read_only = false;
    int open_mode_override = 0; // 0=global setting, 1=read-only, 2=safe-copy, 3=direct write
    std::unique_ptr<mmep::world::WorldSession> session;
    std::vector<mmep::world::DimensionInfo> dimensions;
    int selected_dimension_idx = 0;
    std::optional<mmep::world::BlockPos> world_spawn;
    std::vector<mmep::world::RegionFileEntry> world_region_files;
    std::set<mmep::world::RegionPos> indexed_regions;
    bool world_is_partial_region_index = false;
    std::vector<mmep::world::ChunkPos> world_existing_chunks;
    std::int32_t world_bounds_min_y = -64;
    std::int32_t world_bounds_max_y = 319;

    // Сводка мира, границы мира, игроки, метаданные проекта .mmep, локальные ресурсы и слои правок
    mmep::world::WorldSummary world_summary;
    mmep::world::WorldBorderInfo world_border;
    bool world_border_modified = false;
    std::vector<mmep::world::WorldPlayerInfo> world_players;
    mmep::world::MmepProjectMetadata mmep_metadata;
    mmep::world::EditLayerStack edit_layers;
    std::vector<mmep::assets::SourceDescriptor> local_mods;
    std::vector<mmep::assets::SourceDescriptor> local_resource_packs;
    bool session_isolate_global_assets = false;
    std::filesystem::path session_client_jar;
    std::optional<bool> session_use_programmer_art;

    ViewportMode viewport_mode = ViewportMode::Map2D;
    mmep::render::Camera camera;
    Map2DViewState map_2d_view;
    mmep::world::BlockPos cursor_block{0, 64, 0};
    mmep::world::BlockPos selection_min{-16, 60, -16};
    mmep::world::BlockPos selection_max{16, 96, 16};

    std::uint64_t last_autosaved_revision = 0;
    std::uint64_t session_state_revision = 0;
    std::uint64_t last_autosaved_session_revision = 0;
    std::uint64_t last_autosave_view_hash_ = 0;
    bool autosave_view_dirty_ = false;
    std::chrono::steady_clock::time_point last_autosave_time = std::chrono::steady_clock::now();
    bool autosave_had_dirty_chunks = false;
    std::string last_autosave_label;
    std::optional<AutosaveVersionEntry> pending_autosave_recovery;

    bool session_modified = false;
    bool has_loaded_3d_scene = false;
    bool active_scene_whole_world = false;
    bool map_2d_radius_mode = false;
    int map_2d_radius_chunks = 32;
    bool huge_world_banner_dismissed = false;
    int ui_goto_xz[2] = {0, 0};
    std::string ui_bookmark_name_draft;

    // Per-tab viewport, streaming & editor tool state (prevents cross-tab state leaks!)
    bool has_saved_tab_options = false;
    mmep::mesher::MeshOptions mesh_options{};
    SurfaceRenderMode surface_render_mode = SurfaceRenderMode::Auto;
    int stream_radius_chunks = 16;
    bool stream_auto_follow_camera = true;
    float camera_speed = 24.0f;
    bool camera_walk_physics = false;
    EditorTool editor_tool = EditorTool::SelectBox;
    int brush_radius = 4;
    bool brush_eraser_mode = false;
};

struct ActiveMap2DMetadata {
    bool valid = false;
    std::int32_t min_chunk_x = 0;
    std::int32_t min_chunk_z = 0;
    std::int32_t max_chunk_x = -1;
    std::int32_t max_chunk_z = -1;
    int width = 0;
    int height = 0;
    int blocks_per_pixel = 1;
    std::size_t chunks_rendered = 0;
    std::size_t chunks_total = 0;
    std::int32_t min_surface_y = 0;
    std::int32_t max_surface_y = 0;
    std::vector<std::int16_t> heights;

    [[nodiscard]] std::int32_t origin_block_x() const noexcept { return min_chunk_x * 16; }
    [[nodiscard]] std::int32_t origin_block_z() const noexcept { return min_chunk_z * 16; }
    [[nodiscard]] std::optional<std::int32_t> surface_y_at(
        std::int32_t world_x,
        std::int32_t world_z) const noexcept;
    [[nodiscard]] std::optional<std::pair<std::int32_t, std::int32_t>> surface_y_range_in_box(
        std::int32_t min_x,
        std::int32_t min_z,
        std::int32_t max_x,
        std::int32_t max_z) const noexcept;
};

class AppState {
public:
    AppState();
    ~AppState();

    AppState(const AppState&) = delete;
    AppState& operator=(const AppState&) = delete;

    // Пользовательские настройки (сохраняются в settings.json) и визуальная тема
    UserSettings settings{};
    ThemePreset theme = ThemePreset::BlenderDark;
    AccentPreset accent = AccentPreset::BlenderBlue;
    float ui_rounding = 4.0f;
    UiFonts fonts{};
    bool request_layout_reset = true;

    // GPU-драйвер (SDL_GPU) и синхронизация Swapchain (VSync)
    std::string active_gpu_driver = "unknown";
    std::string active_gpu_driver_info;
    std::string active_video_driver;
    float active_display_scale = 1.0f;
    bool safe_mode_active = false;
    bool previous_crash_detected = false;
    std::string active_present_mode_label = "VSync";
    GpuBackendPreference gpu_pref = GpuBackendPreference::Auto;
    bool gpu_restart_hint = false;
    bool request_swapchain_sync = false;

    // Модальные окна, рабочие пространства, миниатюры и лог-файл
    StudioWorkspace active_workspace = StudioWorkspace::Editing;
    UiThumbnailCache thumbnails;
    bool show_about_modal = false;
    bool show_save_confirm_modal = false;
    bool show_obj_tex_conflict_modal = false;
    std::filesystem::path pending_obj_export_path;
    std::filesystem::path pending_obj_tex_dir;
    std::size_t pending_obj_tex_existing_files = 0;
    std::string pending_obj_unique_subdir;
    bool show_recovery_browser_modal = false;
    bool show_unsaved_close_tab_modal = false;
    bool show_unsaved_exit_modal = false;
    bool force_exit_confirmed = false;
    bool close_tab_after_mmep_save = false;
    bool exit_after_mmep_save = false;
    bool close_tab_after_copy_save = false;
    bool exit_after_copy_save = false;
    bool confirm_overwrite_safe_copy_on_close = false;
    bool confirm_overwrite_safe_copy_on_exit = false;
    int pending_close_doc_idx = -1;
    std::uint64_t pending_close_doc_id = 0;
    int active_open_mode_override = 0; // Per-doc safe-copy / open mode override (never downgraded by global settings)
    std::string mounted_vfs_session_sig_;
    bool deferred_vfs_rebuild_needed = false;
    bool session_modified = false;
    bool map_2d_radius_mode = false;
    int map_2d_radius_chunks = 32;
    bool huge_world_banner_dismissed = false;
    bool show_preferences_modal = false;
    int preferences_tab = 0;
    int rebinding_key_action = -1; // -1 = не ждём клавишу; 0..11 = индекс привязки в KeyBindings
    std::string pref_new_launcher_dir_draft;
    std::filesystem::path world_opts_target_dir;
    bool world_opts_open_req = false;
    bool start_recent_expanded = true;
    std::unordered_map<std::string, bool> start_instances_expanded;
    int ui_goto_xz[2] = {0, 0};
    std::string ui_bookmark_name_draft;
    double hover_reload_last_time = 0.0;
    float hover_reload_last_mouse_x = -1e6f;
    float hover_reload_last_mouse_y = -1e6f;
    bool show_mods_manager_modal = false;
    int mods_manager_tab = 0; // 0=Общие моды, 1=Локальные для мира, 2=Ресурспаки, 3=Клиент JAR, 4=Modrinth, 5=Сборки, 6=Адаптеры (API v2), 7=Плагины MMEP (Lua)
    int selected_mod_idx = -1;
    int selected_local_mod_idx = -1;
    int selected_rp_idx = -1;
    int selected_lua_plugin_idx = -1;
    std::string mod_list_filter;
    std::string rp_list_filter;
    std::string adapter_rule_filter;
    int adapter_rule_category = 0; // 0=Все, 1=Геометрия v2, 2=Алиасы, 3=Текстуры, 4=Оттенки, 5=Альфа, 6=Скрытые
    std::string lua_plugin_filter;
    int lua_plugin_status_filter = 0; // 0=Все, 1=Вкл, 2=Выкл, 3=Ошибки
    std::string lua_plugin_delete_confirm_id;
    int mod_loader_filter = 0;   // 0=Все, 1=Fabric, 2=Forge, 3=NeoForge, 4=Quilt
    int mod_status_filter = 0;   // 0=Все, 1=Вкл, 2=Выкл, 3=С моделями/текстурами
    int left_res_subtab = 0;     // 0=Моды, 1=Паки, 2=Не хватает
    std::string left_res_search;
    int left_res_status_filter = 0; // 0=Все, 1=Вкл, 2=Выкл, 3=Только карта, 4=С ассетами
    int left_res_loader_filter = 0; // 0=Все, 1=Fabric, 2=Forge, 3=NeoForge, 4=Quilt
    bool show_log_panel = false;
    bool show_left_panel = true;
    bool show_right_panel = true;
    bool show_controls_help = false;
    bool dismiss_missing_jar_banner = false;
    int left_panel_tab_request = -1;  // 0=Мир, 1=Слои, 2=Ресурсы
    int right_panel_tab_request = -1; // 0=Редактор, 1=Фильтр 3D, 2=Экспорт

    // Встроенная командная строка во вьюпорте (/tp, /gm, /help)
    bool show_command_bar = false;
    bool focus_command_bar_input = false;
    std::string command_bar_input;
    std::deque<std::string> command_bar_output;
    std::filesystem::path active_log_path;
    std::uint64_t cached_rss_bytes = 0;
    std::uint64_t safe_rss_budget_bytes = 0;
    std::string last_status_dedup_msg_;
    StatusSeverity last_status_dedup_sev_ = StatusSeverity::Info;
    std::chrono::steady_clock::time_point last_status_dedup_time_{};
    std::size_t last_status_dedup_count_ = 0;

    // Вкладки открытых карт (как в AutoCAD) + стартовый экран (-1 = Старт)
    std::vector<std::unique_ptr<WorldDocument>> open_docs;
    int active_doc_idx = -1;
    std::uint64_t next_doc_id = 1;
    std::vector<std::filesystem::path> discovered_client_jars;
    std::vector<std::filesystem::path> discovered_programmer_art_packs;
    bool use_programmer_art = false;
    std::filesystem::path programmer_art_path;

    // Автосохранение и восстановление (в стиле Blender: по edit_revision + кольцевые версии)
    bool autosave_enabled = true;
    int autosave_interval_sec = 120;
    int autosave_max_versions = 5;
    bool autosave_write_directly_to_world = false;
    std::uint64_t last_autosaved_revision = 0;
    std::uint64_t session_state_revision = 0;
    std::uint64_t last_autosaved_session_revision = 0;
    std::uint64_t last_autosave_view_hash_ = 0;
    bool autosave_view_dirty_ = false;
    std::chrono::steady_clock::time_point last_autosave_time = std::chrono::steady_clock::now();
    bool autosave_had_dirty_chunks = false;
    std::string last_autosave_label;
    std::optional<AutosaveVersionEntry> pending_autosave_recovery;
    std::vector<AutosaveVersionEntry> recovery_versions;
    std::vector<GlobalAutosaveEntry> global_autosaves;

    // Сводка активного мира, World Border, игроки, .mmep метаданные, слои правок и локальные ресурсы мира
    mmep::world::WorldSummary world_summary;
    mmep::world::WorldBorderInfo world_border;
    bool world_border_modified = false;
    bool show_world_border_overlay = true;
    std::vector<mmep::world::WorldPlayerInfo> world_players;
    bool show_world_players = true;
    std::string player_search_query;
    int player_account_filter = 0; // 0=Все, 1=Лицензия, 2=Пиратка/Оффлайн, 3=Bedrock
    mmep::world::MmepProjectMetadata mmep_metadata;
    mmep::world::EditLayerStack edit_layers;
    std::vector<mmep::assets::SourceDescriptor> local_mods;
    std::vector<mmep::assets::SourceDescriptor> local_resource_packs;
    bool session_isolate_global_assets = false;
    std::filesystem::path session_client_jar;
    std::optional<bool> session_use_programmer_art;
    std::string new_layer_name_draft = "Слой правок";
    std::uint64_t renaming_layer_id = 0;
    std::string renaming_layer_draft;

    // Миры и лаунчеры
    std::vector<mmep::assets::DiscoveredInstance> local_instances;
    int selected_instance_idx = -1;
    std::filesystem::path current_world_dir;
    std::vector<mmep::world::DimensionInfo> dimensions;
    int selected_dimension_idx = 0;
    bool open_read_only = false;
    std::unique_ptr<mmep::world::WorldSession> session;
    std::optional<mmep::world::BlockPos> world_spawn;
    std::vector<mmep::world::RegionFileEntry> world_region_files;
    std::set<mmep::world::RegionPos> indexed_regions;
    bool world_is_partial_region_index = false;
    std::vector<mmep::world::ChunkPos> world_existing_chunks;
    std::int32_t world_bounds_min_y = -64;
    std::int32_t world_bounds_max_y = 319;

    // Стек Asset VFS (shared_ptr для безопасного фонового чтения 2D-картой)
    mmep::assets::AssetProfile asset_profile;
    bool dismiss_crash_banner = false;
    bool show_3d_minimap = true;
    std::string toast_message;
    std::filesystem::path toast_open_dir;
    std::chrono::steady_clock::time_point toast_expires_at{};
    void show_toast(std::string msg, std::filesystem::path open_dir = {}) {
        toast_message = std::move(msg);
        toast_open_dir = std::move(open_dir);
        toast_expires_at = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    }

    std::shared_ptr<mmep::assets::AssetVfs> vfs;
    std::shared_ptr<const mmep::assets::ModAdapterRegistry> mod_adapters;
    std::shared_ptr<const mmep::mod_codecs::LuaPluginRegistry> lua_plugins;
    std::shared_ptr<const mmep::mod_codecs::ModCodecRegistry> mod_codecs_registry;
    std::size_t vfs_indexed_files = 0;
    std::uint64_t vfs_generation = 0;
    std::vector<std::string> vfs_block_ids;
    std::set<std::string> vfs_mounted_namespaces;
    ModMetadataCache mod_meta_cache;

    // Режим вьюпорта, 3D-камера и 2D-карта
    ViewportMode viewport_mode = ViewportMode::Map2D;
    mmep::render::Camera camera;
    Map2DViewState map_2d_view;
    ActiveMap2DMetadata map_2d_meta;
    bool viewport_show_grid = true;
    bool viewport_show_selection_box = true;
    bool viewport_show_cursor_box = true;
    bool viewport_enable_fog = false;

    // Желаемый размер оффскрин-буфера 3D-вьюпорта в физических пикселях
    std::uint32_t viewport_px_w = 1280;
    std::uint32_t viewport_px_h = 720;

    // Синхронизация состояния вьюпорта с главным циклом SDL_GPU
    bool request_clear_gpu_scene = false;
    bool request_clear_map_2d = false;
    bool map_2d_dirty_needs_refresh = false;
    bool camera_interaction_active = false;
    bool viewport_dragging_rmb = false;
    bool viewport_dragging_mmb = false;
    bool viewport_brush_dragging = false;
    // Бесконечное перемещение курсора (SDL Relative Mouse Mode) при вращении/панорамировании во всех режимах
    bool relative_mouse_active = false;
    float viewport_center_x = 0.0f;
    float viewport_center_y = 0.0f;
    double relative_mouse_dx = 0.0;
    double relative_mouse_dy = 0.0;
    std::optional<mmep::world::BlockPos> last_brush_stamp_pos;

    // Загруженные границы 3D-сцены, спиральный стриминг и инкрементальные обновления чанков
    bool has_loaded_3d_scene = false;
    bool has_loaded_3d_bounds = false;
    mmep::world::BlockPos loaded_3d_min{0, 0, 0};
    mmep::world::BlockPos loaded_3d_max{0, 0, 0};
    bool active_scene_surface_only = false;
    bool active_scene_clip_xz = false;
    bool active_scene_whole_world = false;
    bool active_scene_batched_4x4 = false;
    mmep::world::BlockPos active_scene_clip_lo{0, 0, 0};
    mmep::world::BlockPos active_scene_clip_hi{0, 0, 0};
    std::unordered_map<std::string, mmep::render::AtlasUvRect> active_atlas_uvs;
    std::vector<mmep::render::PackedChunkMesh> pending_chunk_updates;
    std::set<mmep::world::ChunkPos> loaded_3d_chunks;
    std::set<mmep::world::ChunkPos> loaded_3d_detailed_chunks;
    std::set<mmep::world::ChunkPos> loaded_3d_lod_chunks;
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>> detailed_super_members_;
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>> lod_super_members_;
    int stream_radius_chunks = 16;
    bool stream_auto_follow_camera = false;
    std::atomic<std::size_t> in_flight_stream_gpu_bytes{0};
    bool stream_cull_caves_auto = true;
    SurfaceRenderMode surface_render_mode = SurfaceRenderMode::Auto;
    std::size_t stream_max_gpu_mb = 1024;
    std::atomic<std::size_t> current_gpu_geometry_bytes{0};
    mmep::world::ChunkPos last_stream_center_chunk{0, 0};
    bool has_stream_center = false;
    mmep::world::ChunkPos last_lod_upgrade_check_chunk{0, 0};
    bool has_lod_upgrade_check = false;
    bool streaming_scene_initialized = false;

    // 3D-рейкаст под курсором и Ghost-превью
    std::optional<mmep::render::VoxelHit> hover_hit_3d;
    std::string hover_block_label;
    std::string hover_biome_label;
    mmep::render::GhostPreviewParams ghost_preview{};

    // 3D-Редактор и выделение
    EditorTool editor_tool = EditorTool::SelectBox;
    mmep::world::BlockPos cursor_block{0, 64, 0};
    mmep::world::BlockPos selection_min{-16, 60, -16};
    mmep::world::BlockPos selection_max{16, 96, 16};
    float camera_speed = 24.0f;
    bool camera_walk_physics = false;
    bool walk_physics_frozen_loading = false;
    bool walk_physics_over_void = false;
    bool viewport_show_hud = true;
    glm::dvec3 camera_velocity{0.0, 0.0, 0.0};
    bool camera_on_ground = false;
    double camera_smooth_step_y = 0.0;

    // Интерактивное перетягивание граней выделения в 3D (как в Mine-imator)
    int hovered_selection_face = -1;  // 0=-X, 1=+X, 2=-Y, 3=+Y, 4=-Z, 5=+Z
    int dragging_selection_face = -1;
    glm::dvec3 drag_face_axis_origin{0.0, 0.0, 0.0};
    glm::dvec3 drag_face_axis_dir{1.0, 0.0, 0.0};
    double drag_face_start_t = 0.0;
    std::int32_t drag_face_start_coord = 0;

    int brush_radius = 4;
    int smooth_iterations = 1;
    bool brush_eraser_mode = false;
    bool replace_match_any_state = true;
    bool mask_only_air = false;
    bool mask_only_non_air = false;
    bool mask_clip_to_selection = false;
    bool mask_use_target_block = false;
    bool biome_full_column = true;

    std::string active_block_id = "minecraft:stone";
    std::string replace_target_block_id = "minecraft:grass_block";
    std::string active_biome_id = "minecraft:plains";
    std::vector<BlockPropertyDraft> active_block_props;
    std::string block_filter_query;
    BlockCategory palette_category = BlockCategory::All;
    BlockCategory filter_picker_category = BlockCategory::All;
    std::string filter_picker_query;
    int filter_picker_scope = 0; // 0 = Все VFS, 1 = В карте, 2 = Модовые/Кастом, 3 = Без мода
    std::string local_jars_filter;
    bool local_jars_show_snapshots = false;
    bool local_jars_dedup = true;
    std::string scene_filter_exclude_input;

    // Буфер обмена (Copy/Cut/Paste) и импортированная схематика (.schem v1/v2/v3)
    std::optional<mmep::world::VoxelClipboard> clipboard;
    bool paste_skip_air = true;
    bool paste_include_block_entities = true;
    bool paste_biomes = false;
    bool paste_center_xz = true;
    int clipboard_rotation_turns = 0; // 0..3 CW по +Y (для стрелки превью)

    // Настройки экспорта (вкл. разбиение гигантских карт на тайлы)
    ExportFormat export_format = ExportFormat::Glb;
    ExportPreset export_preset = ExportPreset::BlenderGlb;
    bool export_split_tiles = false;
    int export_tile_chunks = 16; // 4, 8, 16 или 32 чанка на тайл
    int export_preview_mode = 0; // 0 = 2D Карта, 1 = 3D Вид, 2 = 2.5D Изометрия
    bool export_deduplicate_double_sided = true; // Убирает Z-fighting 2-сторонних граней в Blender (не затрагивает 3D-вьюпорт!)
    mmep::mesher::MeshOptions mesh_options{};
    std::map<mmep::mesher::AnimatableCategory, std::size_t> export_animatable_counts;
    bool export_animatable_counts_valid = false;
    mmep::exporter::GlbExportOptions glb_options{};
    mmep::exporter::ObjExportOptions obj_options{};
    mmep::exporter::SchemExportOptions schem_options{};
    std::filesystem::path last_export_path;
    HdScreenshotConfig hd_screenshot{};

    // Асинхронные диалоги (shared_ptr предотвращает UAF, если OS-диалог вернётся после закрытия окна) и журнал
    std::shared_ptr<DialogQueue> dialog_queue = std::make_shared<DialogQueue>();
    std::optional<std::map<std::string, std::size_t>> pending_adapter_template_missing;
    std::deque<StatusEntry> status_log;
    static constexpr std::size_t kMaxLogEntries = 128;

    // Фоновый экспорт / мешинг, 2D-карта, Modrinth API v2 и Mojang client.jar
    BackgroundJobState job;
    Map2DJobState map_job;
    ModrinthBrowserState modrinth;
    MojangDownloaderState mojang;
    PlayerLookupJobState player_lookup;

    // Управление логом и баг-репортом
    void log_status(StatusSeverity severity, std::string message);
    [[nodiscard]] const StatusEntry* latest_status() const noexcept;
    void generate_bug_report_zip();

    // Инстансы и миры
    void refresh_local_instances();
    void scan_and_add_instance(const std::filesystem::path& dir);
    void apply_instance_assets(const mmep::assets::DiscoveredInstance& inst);

    bool open_world(
        const std::filesystem::path& world_dir,
        std::string_view preferred_dimension_id = {},
        bool reuse_active_tab = false,
        bool record_recent = true);
    [[nodiscard]] bool is_active_doc_temp_structure() const noexcept;
    bool switch_dimension(int dimension_index);
    void activate_doc_tab(int doc_index);
    void request_close_doc_tab(int doc_index);
    void save_doc_tab_and_close(int doc_index, bool allow_overwrite_in_safe_mode = false);
    void close_doc_tab(int doc_index, bool discard_unsaved = false);
    void close_world();
    [[nodiscard]] std::size_t doc_dirty_chunk_count(int doc_index) const noexcept;
    [[nodiscard]] bool doc_is_safe_copy_mode(int doc_index) const noexcept;
    [[nodiscard]] bool any_dirty_doc_is_safe_copy_mode() const noexcept;
    [[nodiscard]] bool doc_has_unsaved_session(int doc_index) const noexcept;
    [[nodiscard]] std::size_t total_dirty_chunk_count() const noexcept;
    [[nodiscard]] bool has_any_unsaved_docs() const noexcept;
    void mark_session_modified() noexcept {
        session_modified = true;
        ++session_state_revision;
    }
    [[nodiscard]] mmep::world::MmepProjectMetadata build_mmep_metadata_snapshot(
        bool include_edit_layers = true) const;
    void apply_mmep_session_state(
        const mmep::world::MmepProjectMetadata& loaded,
        bool restore_assets,
        bool restore_edit_layers);
    void set_studio_workspace(StudioWorkspace ws, int preferred_resources_tab = -1) noexcept;
    [[nodiscard]] bool is_huge_world() const noexcept {
        return world_existing_chunks.size() > 2048 || world_region_files.size() > 32;
    }
    [[nodiscard]] ExportEstimate estimate_current_export() const noexcept;
    bool save_all_unsaved_docs(bool allow_overwrite_in_safe_mode = false);
    [[nodiscard]] bool has_vanilla_client_loaded() const noexcept;
    void apply_settings_to_runtime();
    void save_settings();

    // Управление Asset VFS
    void set_vanilla_jar(const std::filesystem::path& jar_path, bool make_global_default = false);
    void toggle_programmer_art(bool enabled);
    [[nodiscard]] ImTextureID get_block_icon_ui(std::string_view block_id);
    [[nodiscard]] const WorldAssetBinding* find_world_asset_binding(
        const std::filesystem::path& world_dir) const;
    void upsert_world_asset_binding(
        const std::filesystem::path& world_dir,
        const WorldAssetBinding& binding);
    void remove_world_asset_binding(const std::filesystem::path& world_dir);
    void apply_world_asset_binding_on_open(const std::filesystem::path& world_dir);
    void add_mod_source(const std::filesystem::path& path);
    void add_mod_sources_batch(const std::vector<std::filesystem::path>& paths);
    void add_mods_from_directory(const std::filesystem::path& dir_path);
    void add_resource_pack_source(const std::filesystem::path& path);
    void set_mod_enabled(std::size_t idx, bool enabled);
    void set_all_mods_enabled(bool enabled);
    void clear_all_mods();
    void move_mod(std::size_t idx, int delta);
    void set_resource_pack_enabled(std::size_t idx, bool enabled);
    void move_resource_pack(std::size_t idx, int delta);
    void remove_mod(std::size_t idx);
    void remove_resource_pack(std::size_t idx);
    // Локальные ресурсы текущей сессии мира (не влияют на другие открытые миры и settings.json)
    [[nodiscard]] const std::filesystem::path& effective_vanilla_jar() const noexcept;
    [[nodiscard]] bool effective_use_programmer_art() const noexcept;
    void set_session_isolate_global_assets(bool isolate);
    void set_session_vanilla_jar(const std::filesystem::path& jar_path);
    void set_session_programmer_art(std::optional<bool> enabled);
    void apply_instance_assets_to_session(
        const mmep::assets::DiscoveredInstance& inst,
        bool isolate_global = true);
    void clear_session_assets();
    void add_local_mod_source(const std::filesystem::path& path);
    void add_local_mod_sources_batch(const std::vector<std::filesystem::path>& paths);
    void add_local_mods_from_directory(const std::filesystem::path& dir_path);
    void add_local_resource_pack_source(const std::filesystem::path& path);
    void add_local_resource_pack_sources_batch(const std::vector<std::filesystem::path>& paths);
    void set_local_mod_enabled(std::size_t idx, bool enabled);
    void move_local_mod(std::size_t idx, int delta);
    void remove_local_mod(std::size_t idx);
    void clear_local_mods();
    void set_local_resource_pack_enabled(std::size_t idx, bool enabled);
    void move_local_resource_pack(std::size_t idx, int delta);
    void remove_local_resource_pack(std::size_t idx);
    void rebuild_vfs();
    [[nodiscard]] std::string infer_world_mc_version_id() const;
    [[nodiscard]] std::vector<MissingModReport> compute_missing_mods_report() const;
    [[nodiscard]] const std::vector<MissingModReport>& cached_missing_mods_report() const;
    void open_modrinth_for_resource_packs(bool target_session = false);
    void open_modrinth_for_missing_mod(std::string_view mod_namespace, bool target_session = true);

    // Слои правок пользователя (как в Photoshop)
    void create_edit_layer(std::string name);
    void toggle_edit_layer_visible(std::uint64_t layer_id);
    void move_edit_layer(std::uint64_t layer_id, int delta);
    void rename_edit_layer(std::uint64_t layer_id, std::string new_name);
    void clear_edit_layer(std::uint64_t layer_id);
    void merge_down_edit_layer(std::uint64_t layer_id);
    void focus_edit_layer(std::uint64_t layer_id);
    void select_edit_layer_bounds(std::uint64_t layer_id);
    void flatten_edit_layer(std::uint64_t layer_id);
    void delete_edit_layer(std::uint64_t layer_id);

    // Сводка карты, границы мира, игроки, метаданные .mmep и история изменений
    void refresh_world_summary();
    void refresh_world_players();
    void apply_world_border_to_disk();
    void teleport_to_player(std::size_t player_index);
    void record_world_history(
        std::string action,
        std::string detail,
        std::size_t blocks_changed = 0,
        std::size_t chunks_touched = 0);
    void save_mmep_project(const std::filesystem::path& mmep_path);
    void load_mmep_project(const std::filesystem::path& mmep_path);

    // Командная строка (/tp, /gm, /help)
    void execute_console_command(std::string_view raw_cmd);

    void save_asset_profile(const std::filesystem::path& json_path);
    void load_asset_profile(const std::filesystem::path& json_path);
    [[nodiscard]] std::filesystem::path user_adapters_dir() const;
    void save_missing_blocks_adapter_template(const std::filesystem::path& json_path);
    void reload_mod_adapters();
    [[nodiscard]] std::filesystem::path user_plugins_dir() const;
    void reload_lua_plugins_from_disk();
    void reload_lua_plugins();
    void set_lua_plugin_enabled(std::string_view plugin_id, bool enabled);
    void set_all_lua_plugins_enabled(bool enabled);
    void import_lua_plugin_files(const std::vector<std::filesystem::path>& paths);
    void save_starter_lua_plugin_template(const std::filesystem::path& lua_path);
    void delete_lua_plugin_file(std::string_view plugin_id);
    [[nodiscard]] std::filesystem::path find_lua_skill_doc() const;
    [[nodiscard]] std::string_view embedded_lua_skill_markdown() const noexcept;
    [[nodiscard]] std::string_view embedded_modding_api_markdown() const noexcept;
    [[nodiscard]] std::filesystem::path materialize_embedded_doc(bool is_lua_skill) const;
    void save_embedded_doc(bool is_lua_skill, const std::filesystem::path& target_path);

    // Редактирование, вьюпорт и выделение
    [[nodiscard]] std::pair<mmep::world::BlockPos, mmep::world::BlockPos> normalized_selection() const noexcept;
    [[nodiscard]] mmep::world::BlockState build_active_block_state() const;
    [[nodiscard]] mmep::world::BrushMask build_active_brush_mask() const;
    void set_viewport_mode(ViewportMode new_mode) noexcept;
    void cycle_viewport_mode() noexcept;
    void focus_camera_on_selection();
    void focus_camera_on_block(mmep::world::BlockPos target);
    void focus_map_2d_on_selection(float canvas_w = 800.0f, float canvas_h = 600.0f) noexcept;
    void ensure_regions_indexed_around(mmep::world::ChunkPos center_chunk, int radius_regions = 8);
    void index_all_regions_up_to(std::size_t max_regions = 2048);
    void fit_map_2d_to_world(float canvas_w = 800.0f, float canvas_h = 600.0f) noexcept;
    void pick_eyedropper_at(mmep::world::BlockPos pos);
    void place_single_block_at(mmep::world::BlockPos pos);
    void break_single_block_at(mmep::world::BlockPos pos);
    void begin_brush_stroke();
    void apply_active_brush_at(mmep::world::BlockPos center, bool erase_mode);
    void end_brush_stroke();
    void remesh_dirty_bounds(
        mmep::world::BlockPos dirty_lo,
        mmep::world::BlockPos dirty_hi,
        bool quiet_log = false);
    void remesh_chunks_incremental(
        const std::vector<mmep::world::ChunkPos>& dirty_chunks,
        bool quiet_log = false);
    [[nodiscard]] std::pair<mmep::world::BlockPos, mmep::world::BlockPos> resolve_hd_screenshot_bounds(
        const mmep::render::VoxelRenderer& renderer) const noexcept;
    void preview_hd_screenshot_camera(const mmep::render::VoxelRenderer& renderer);
    void execute_fill_selection();
    void execute_clear_selection();
    void execute_replace_selection();
    void execute_set_biome_selection();
    void execute_quick_clean_selection(int preset); // 0=осушить, 1=убрать растения/листву, 2=убрать снег
    void perform_undo();
    void perform_redo();
    void copy_selection_to_clipboard();
    void cut_selection_to_clipboard();
    void import_schem_to_clipboard(const std::filesystem::path& path);
    void open_structure_as_workspace(const std::filesystem::path& path);
    void rotate_clipboard_90(int quarter_turns_cw);
    void flip_clipboard(bool flip_x, bool flip_z);
    [[nodiscard]] mmep::world::BlockPos resolve_clipboard_paste_anchor(
        mmep::world::BlockPos target_block) const noexcept;
    void paste_clipboard_at(mmep::world::BlockPos target_block);
    void clear_clipboard();
    void save_world_changes(bool confirm_direct_overwrite = false);
    void save_world_as_copy(const std::filesystem::path& dest_world_dir);
    void autofit_selection_y_to_blocks();
    [[nodiscard]] std::optional<std::int32_t> probe_surface_y_at(std::int32_t world_x, std::int32_t world_z);

    // Автосохранение и восстановление (в стиле Blender)
    [[nodiscard]] std::filesystem::path current_autosave_world_root() const;
    [[nodiscard]] std::filesystem::path autosave_world_root_for(
        const std::filesystem::path& world_dir,
        std::string_view dim_id) const;
    [[nodiscard]] std::vector<AutosaveVersionEntry> scan_autosave_versions_for_active() const;
    void refresh_recovery_versions();
    void refresh_global_autosaves();
    void open_and_restore_global_autosave(std::size_t index);
    void discard_global_autosave(std::size_t index);
    void tick_autosave();
    void run_manual_autosave_now(bool quiet = false);
    void flush_emergency_autosave_on_exit();
    void restore_autosave_from_dir(const std::filesystem::path& snap_dir);
    void recover_last_session();
    void restore_pending_autosave();
    void discard_pending_autosave();

    // Экспорт и фоновые задачи
    void apply_export_preset(ExportPreset preset);
    [[nodiscard]] unsigned int resolved_worker_thread_count() const noexcept;
    [[nodiscard]] bool is_job_running() const;
    [[nodiscard]] std::string compute_active_session_vfs_sig() const;
    [[nodiscard]] int find_doc_index_by_id(std::uint64_t doc_id) const noexcept;
    [[nodiscard]] bool is_streaming_3d_running() const;
    [[nodiscard]] bool is_map_2d_on_worker_running() const;
    [[nodiscard]] bool is_bulk_edit_running() const;
    [[nodiscard]] bool is_map_job_running() const;
    void cancel_background_job();
    void start_mesh_preview_job();
    void start_viewport_mesh_job();
    void start_viewport_mesh_around_camera(bool incremental_follow = false);
    void start_viewport_mesh_whole_world_surface();
    void start_viewport_mesh_job_for_bounds(mmep::world::BlockPos lo, mmep::world::BlockPos hi);
    void maybe_trigger_auto_camera_stream();
    void maybe_upgrade_nearby_lod_chunks();
    void start_map_2d_job();
    [[nodiscard]] std::optional<Stream3DBatch> take_next_stream_batch();
    [[nodiscard]] bool has_pending_stream_batches() const;
    [[nodiscard]] std::vector<mmep::render::PackedChunkMesh> take_pending_chunk_updates();
    void apply_stream_batch_metadata(const Stream3DBatch& batch);
    [[nodiscard]] std::optional<mmep::render::Map2DImage> take_ready_map_2d();
    void set_active_map_2d_metadata(const mmep::render::Map2DImage& img);
    void request_export_to_path(const std::filesystem::path& output_path);
    void start_export_job(const std::filesystem::path& output_path);
    [[nodiscard]] bool is_modrinth_job_running() const;
    [[nodiscard]] bool is_player_lookup_running() const;
    [[nodiscard]] std::filesystem::path modrinth_cache_dir() const;
    void start_modrinth_search();
    void start_modrinth_fetch_versions(int hit_index);
    void start_modrinth_download_and_mount(int version_index);
    void start_modrinth_batch_download_missing(std::vector<std::string> mod_namespaces);
    void queue_modrinth_icon_downloads(const std::vector<std::string>& urls);
    void start_resolve_player_names_online();
    void start_mrpack_install_and_mount(const std::filesystem::path& mrpack_path);
    [[nodiscard]] bool is_mojang_job_running() const;
    [[nodiscard]] std::filesystem::path mojang_data_dir() const;
    [[nodiscard]] std::filesystem::path bench_worlds_dir() const;
    void open_mojang_downloader();
    void generate_and_open_bench_world(std::string_view preset, bool force_regenerate = false);
    void start_mojang_fetch_manifest();
    void start_mojang_install_version(const mmep::net::MojangVersionEntry& entry);
    void poll_background_job();

    // Экспорт/импорт настроек (.json) и опциональный LRU RAM-кэш 3D-мешей чанков
    void export_settings_file(const std::filesystem::path& path);
    void import_settings_file(const std::filesystem::path& path);
    void clear_ram_mesh_cache();
    void invalidate_ram_mesh_cache_chunks(const std::vector<mmep::world::ChunkPos>& chunks);
    [[nodiscard]] std::pair<std::size_t, std::size_t> ram_mesh_cache_stats() const;

private:
    void stash_active_doc();
    void restore_doc_to_active(int doc_index);
    void clear_active_world_fields();
    void persist_asset_stack_if_enabled();
    void refresh_views_after_vfs_change();
    void rebuild_vfs_block_index();
    void reset_editor_asset_caches();
    void ensure_editor_asset_caches();
    void ensure_streaming_atlas();
    void start_streaming_3d_chunks(
        std::vector<mmep::world::ChunkPos> sorted_targets,
        std::vector<mmep::world::ChunkPos> evict_chunks,
        mmep::world::BlockPos clip_lo,
        mmep::world::BlockPos clip_hi,
        bool clip_xz_to_box,
        bool reset_scene,
        mmep::world::ChunkPos center_chunk,
        bool force_surface_only = false,
        bool quiet_log = false,
        std::vector<mmep::world::ChunkPos> evict_lod_keys = {},
        std::vector<mmep::world::ChunkPos> rebuild_lod_targets = {},
        std::vector<mmep::world::ChunkPos> evict_detailed_chunks = {},
        std::vector<mmep::world::ChunkPos> lod_removed_covered = {});
    void join_worker_if_needed();
    void cancel_and_join_worker();
    void join_map_worker_if_needed();
    void cancel_and_join_map_worker();
    void join_modrinth_worker_if_needed();
    void join_modrinth_icon_worker_if_needed();
    void spawn_modrinth_icon_worker_if_needed();
    void reload_mod_adapters_from_vfs();
    void join_player_lookup_worker_if_needed();
    void cancel_and_join_player_lookup_worker();
    void join_mojang_worker_if_needed();

    std::unique_ptr<mmep::assets::ModelResolver> editor_models_;
    std::unique_ptr<mmep::assets::TextureRegistry> editor_textures_;
    std::unique_ptr<mmep::assets::BiomeColorRegistry> editor_biomes_;
    std::unique_ptr<mmep::render::DynamicTextureAtlas> streaming_atlas_;
    std::uint64_t streaming_atlas_generation_ = 0;
    std::set<mmep::world::ChunkPos> queued_incremental_remesh_;

    // Опциональный потокобезопасный LRU RAM-кэш упакованных 3D-мешей чанков (по умолчанию выкл — только VRAM)
    struct RamMeshCacheEntry {
        mmep::render::PackedChunkMesh mesh;
        std::size_t bytes = 0;
        std::list<mmep::world::ChunkPos>::iterator lru_it;
    };
    mutable std::mutex ram_mesh_cache_mutex_;
    std::list<mmep::world::ChunkPos> ram_mesh_lru_;
    std::map<mmep::world::ChunkPos, RamMeshCacheEntry> ram_mesh_map_;
    std::size_t ram_mesh_bytes_ = 0;
    std::string ram_mesh_sig_;

    std::thread worker_thread_;
    std::thread map_worker_thread_;
    std::thread modrinth_worker_thread_;
    std::thread modrinth_icon_worker_thread_;
    std::thread player_lookup_worker_thread_;
    std::thread mojang_worker_thread_;
    std::atomic<std::uint64_t> active_world_gen_{0};

    struct MissingModsCacheKey {
        const void* session_ptr = nullptr;
        std::size_t interner_size = 0;
        std::uint64_t vfs_gen = 0;
        std::size_t declared_count = 0;
        std::size_t missing_total = 0;
        std::size_t missing_unique = 0;
        bool operator==(const MissingModsCacheKey&) const noexcept = default;
    };
    mutable MissingModsCacheKey missing_mods_cache_key_{};
    mutable bool missing_mods_cache_valid_ = false;
    mutable std::vector<MissingModReport> missing_mods_cache_;
};

} // namespace mmep::desktop
