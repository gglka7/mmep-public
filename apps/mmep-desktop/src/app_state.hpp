// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "ui_theme.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <cstddef>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mmep::desktop {

enum class WorkspaceMode {
    WorldAndMods = 0, // 1. Мир и Моды
    Editor3D     = 1, // 2. 3D-Редактор
    Export       = 2, // 3. Экспорт
};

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
};

struct DialogEvent {
    DialogAction action = DialogAction::None;
    std::filesystem::path path;
};

struct DialogQueue {
    std::mutex mutex;
    std::deque<DialogEvent> pending;

    void push(DialogAction action, std::filesystem::path path);
    [[nodiscard]] std::vector<DialogEvent> drain();
};

struct BlockPropertyDraft {
    std::string key;
    std::string value;
};

struct BackgroundJobState {
    mutable std::mutex mutex;
    bool running = false;
    bool worker_finished = false;
    std::string stage;

    bool has_mesh_stats = false;
    mmep::mesher::MeshStats last_mesh_stats;
    std::size_t last_texture_count = 0;
    std::string last_export_summary;

    bool has_completion_notice = false;
    StatusSeverity completion_severity = StatusSeverity::Info;
    std::string completion_message;
};

class AppState {
public:
    AppState();
    ~AppState();

    AppState(const AppState&) = delete;
    AppState& operator=(const AppState&) = delete;

    // Визуальные параметры и режим работы
    AccentPreset accent = AccentPreset::AmberCopper;
    UiFonts fonts{};
    bool request_layout_reset = true;
    WorkspaceMode mode = WorkspaceMode::WorldAndMods;

    // GPU-драйвер (SDL_GPU)
    std::string active_gpu_driver = "unknown";
    GpuBackendPreference gpu_pref = GpuBackendPreference::Auto;
    bool gpu_restart_hint = false;

    // Модальные окна и панели
    bool show_about_modal = false;
    bool show_save_confirm_modal = false;
    bool show_log_panel = false;

    // Миры и лаунчеры
    std::vector<mmep::assets::DiscoveredInstance> local_instances;
    int selected_instance_idx = -1;
    std::filesystem::path current_world_dir;
    std::vector<mmep::world::DimensionInfo> dimensions;
    int selected_dimension_idx = 0;
    bool open_read_only = false;
    std::unique_ptr<mmep::world::WorldSession> session;

    // Стек Asset VFS
    mmep::assets::AssetProfile asset_profile;
    std::unique_ptr<mmep::assets::AssetVfs> vfs;
    std::size_t vfs_indexed_files = 0;
    std::vector<std::string> vfs_block_ids;

    // 3D-Редактор и выделение
    EditorTool editor_tool = EditorTool::SelectBox;
    mmep::world::BlockPos cursor_block{0, 64, 0};
    mmep::world::BlockPos selection_min{-16, 60, -16};
    mmep::world::BlockPos selection_max{16, 96, 16};
    float camera_speed = 16.0f;
    int brush_radius = 4;
    bool mask_only_air = false;

    std::string active_block_id = "minecraft:stone";
    std::string replace_target_block_id = "minecraft:grass_block";
    std::vector<BlockPropertyDraft> active_block_props;
    std::string block_filter_query;

    // Настройки экспорта
    ExportFormat export_format = ExportFormat::Glb;
    ExportPreset export_preset = ExportPreset::BlenderGlb;
    mmep::mesher::MeshOptions mesh_options{};
    mmep::exporter::GlbExportOptions glb_options{};
    mmep::exporter::ObjExportOptions obj_options{};
    mmep::exporter::SchemExportOptions schem_options{};
    std::filesystem::path last_export_path;

    // Асинхронные диалоги и журнал
    DialogQueue dialog_queue;
    std::deque<StatusEntry> status_log;
    static constexpr std::size_t kMaxLogEntries = 128;

    // Фоновый экспорт / мешинг
    BackgroundJobState job;

    // Управление логом
    void log_status(StatusSeverity severity, std::string message);
    [[nodiscard]] const StatusEntry* latest_status() const noexcept;

    // Инстансы и миры
    void refresh_local_instances();
    void scan_and_add_instance(const std::filesystem::path& dir);
    void apply_instance_assets(const mmep::assets::DiscoveredInstance& inst);

    bool open_world(
        const std::filesystem::path& world_dir,
        std::string_view preferred_dimension_id = {});
    bool switch_dimension(int dimension_index);
    void close_world();

    // Управление Asset VFS
    void set_vanilla_jar(const std::filesystem::path& jar_path);
    void add_mod_source(const std::filesystem::path& path);
    void add_mods_from_directory(const std::filesystem::path& dir_path);
    void add_resource_pack_source(const std::filesystem::path& path);
    void set_mod_enabled(std::size_t idx, bool enabled);
    void set_resource_pack_enabled(std::size_t idx, bool enabled);
    void move_resource_pack(std::size_t idx, int delta);
    void remove_mod(std::size_t idx);
    void remove_resource_pack(std::size_t idx);
    void rebuild_vfs();

    void save_asset_profile(const std::filesystem::path& json_path);
    void load_asset_profile(const std::filesystem::path& json_path);

    // Редактирование и выделение
    [[nodiscard]] std::pair<mmep::world::BlockPos, mmep::world::BlockPos> normalized_selection() const noexcept;
    [[nodiscard]] mmep::world::BlockState build_active_block_state() const;
    void execute_fill_selection();
    void execute_replace_selection();
    void perform_undo();
    void perform_redo();
    void save_world_changes();

    // Экспорт и фоновые задачи
    void apply_export_preset(ExportPreset preset);
    [[nodiscard]] bool is_job_running() const;
    void start_mesh_preview_job();
    void start_export_job(const std::filesystem::path& output_path);
    void poll_background_job();

private:
    void rebuild_vfs_block_index();
    void join_worker_if_needed();

    std::thread worker_thread_;
};

} // namespace mmep::desktop
