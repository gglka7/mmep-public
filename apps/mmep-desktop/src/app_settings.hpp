// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "ui_theme.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mmep::desktop {

struct RecentWorldEntry {
    std::string name;
    std::string path;
    std::int64_t last_opened_unix = 0;
};

struct SavedSourceEntry {
    std::string path;
    bool enabled = true;
};

struct WorldCameraBookmark {
    std::string name;
    std::string dimension_id = "minecraft:overworld";
    double x = 0.0;
    double y = 64.0;
    double z = 0.0;
    double yaw_deg = -135.0;
    double pitch_deg = -35.264;
    int viewport_mode = 1;
};

struct WorldAssetBinding {
    std::string world_path;
    std::string client_jar;
    bool has_programmer_art_override = false;
    bool use_programmer_art = false;
    bool isolate_global_assets = false;
    int open_mode_override = 0; // 0 = По умолчанию, 1 = Read-Only, 2 = Safe Copy, 3 = Прямая запись
    std::vector<SavedSourceEntry> mods;
    std::vector<SavedSourceEntry> resource_packs;
    std::vector<WorldCameraBookmark> camera_bookmarks;
};

struct KeyBindings {
    int fly_up = static_cast<int>(ImGuiKey_E);
    int fly_down = static_cast<int>(ImGuiKey_Q);
    int toggle_walk_physics = static_cast<int>(ImGuiKey_G);
    int focus_selection = static_cast<int>(ImGuiKey_Z);
    int cycle_viewport_mode = static_cast<int>(ImGuiKey_V);
    int tool_select = static_cast<int>(ImGuiKey_B);
    int tool_eyedropper = static_cast<int>(ImGuiKey_I);
    int brush_smaller = static_cast<int>(ImGuiKey_LeftBracket);
    int brush_larger = static_cast<int>(ImGuiKey_RightBracket);
    int open_command_bar = static_cast<int>(ImGuiKey_Slash);
    int toggle_hd_frame = static_cast<int>(ImGuiKey_H);
    int delete_selection = static_cast<int>(ImGuiKey_Delete);
};

struct GpuHardwareInfo {
    std::string device_name;
    std::uint64_t dedicated_vram_bytes = 0;
    bool detected = false;
};

[[nodiscard]] const char* key_display_name(int imgui_key_code) noexcept;
[[nodiscard]] std::uint64_t query_total_system_ram_bytes() noexcept;
[[nodiscard]] const GpuHardwareInfo& query_gpu_hardware_info() noexcept;
[[nodiscard]] int compute_recommended_vram_budget_mb() noexcept;
[[nodiscard]] int compute_recommended_ram_budget_mb() noexcept;

struct UserSettings {
    // 1. Интерфейс
    ThemePreset theme = ThemePreset::BlenderDark;
    AccentPreset accent = AccentPreset::BlenderBlue;
    float ui_rounding = 4.0f;
    bool show_viewport_hud = true;            // Показывать HUD телеметрии во вьюпорте (переключается F3)

    // 2. Навигация и Камера (настраиваемые лимиты скорости и ускорения)
    float default_camera_speed = 24.0f;
    float camera_speed_min = 1.0f;            // 0.5..50 бл/с
    float camera_speed_max = 5000.0f;         // 50..50000 бл/с
    float camera_sprint_multiplier = 3.0f;    // Shift ускорение (1.5..20.0x)
    float camera_slow_multiplier = 0.25f;     // Alt замедление (0.05..0.8x)
    float mouse_sensitivity = 0.22f;
    bool invert_mouse_y = false;
    bool swap_qe_vertical = false;
    bool infinite_mouse_drag = true;          // Убирать курсор в бесконечное пространство при вращении/перемещении камеры
    float walk_speed = 5.6f;
    bool walk_through_doors = false;          // Проходить сквозь двери, калитки и люки в режиме ходьбы (G)

    // 3. 3D, Дисплей и Производительность (адаптивно по железу + свободный ручной ввод в МиБ как в Prism)
    int vsync_mode = 1;                       // 0 = выкл (Immediate), 1 = VSync/FIFO (без разрывов), 2 = Mailbox (низкая задержка)
    int max_fps = 0;                          // 0 = авто (по VSync/монитору), иначе ручной лимит 30..360 FPS
    bool auto_load_view_on_open = false;      // Не начинать холостой рендер 2D/3D при открытии мира (по умолчанию по запросу)
    int default_stream_radius = 16;           // 4..128 чанков
    bool auto_gpu_vram = true;                // Авто-адаптация (~70% от реальной VRAM GPU)
    int max_gpu_vram_mb = 2048;               // Ручной предел VRAM в МиБ (свободный ввод, предупреждение > физ. VRAM)
    bool enable_ram_mesh_cache = false;       // Опциональное кэширование 3D-мешей в ОЗУ (RAM); по умолчанию выкл (только VRAM)
    int ram_mesh_cache_mb = 2048;             // Бюджет ОЗУ под кэш готовых 3D-мешей чанков (256..32768 МиБ)
    bool auto_ram_budget = true;              // Авто-адаптация (~65% от системного ОЗУ)
    int ram_budget_mb = 0;                    // Ручной мягкий предел ОЗУ в МиБ (0 = авто; без искусственного потолка)
    int world_cache_mb = 1024;                // Ручной лимит кэша чанков в МиБ
    int undo_budget_mb = 0;                   // Ручной лимит буфера Undo в МиБ (0 = авто)
    int worker_threads = 0;                   // 0 = авто (по ядрам CPU), ручной ввод 1..128
    int ram_budget_percent = 65;              // Для обратной совместимости настроек
    int auto_surface_threshold_chunks = 600;  // Авто-режим «Только поверхность» при > N чанков (0 = выкл)
    bool auto_cull_caves = true;
    bool colorize_without_client_jar = true;
    bool enable_fog = false;                  // Атмосферный туман в 3D (по умолчанию выключен — это редактор)
    bool use_atlas_mipmaps = true;            // Мипмапы + анизотропная фильтрация для дальних текстур
    bool enable_msaa_4x = true;               // Сглаживание MSAA 4x + Alpha-to-Coverage для листвы и травы (если поддерживает GPU)
    bool enable_distant_lod = true;           // Оптимизация дальних чанков (4x4 супер-чанки LOD для всей карты)
    int lod_distance_chunks = 20;             // Граница детальной прорисовки (дальше включается LOD, 8..64 ч.)
    bool raycast_select_fluids = false;       // Выделять воду/лаву лучом (выкл = луч проходит сквозь воду ко дну)
    bool show_barrier_blocks = true;          // Отображать блоки барьеров (красный знак запрета)

    // 4. Файлы, Безопасность, SSD и Автосохранение
    bool safe_world_copy_mode = true;         // Защищает оригинальный мир (сохранение в копию по умолчанию)
    bool world_copy_zero_write = true;        // CoW Reflink для нетронутых файлов при копировании (Btrfs/XFS; на ext4/NTFS независимая копия)
    bool incremental_autosave = true;         // Писать в автосейв только изменившиеся чанки (экономия SSD)
    bool reuse_existing_region_backup = true; // Создавать .mmep.bak один раз, не перезаписывать повторно
    bool show_ssd_write_indicator = true;     // Показывать индикатор записи на SSD в нижней строке статуса
    bool verbose_debug_logs = false;          // Подробные диагностические логи (в релизе выкл по умолчанию)
    bool autosave_enabled = true;
    int autosave_interval_min = 2;            // 1..60 мин
    int autosave_max_versions = 5;            // Кольцевой буфер снимков на мир
    bool autosave_write_directly = false;
    std::string autosave_custom_dir;
    std::string default_vanilla_client_jar;
    bool use_programmer_art = false;
    std::string programmer_art_path;
    bool remember_mods_on_startup = true;
    bool auto_mount_instance_mods = true;       // Авто-подхватывать JAR и моды из инстанса лаунчера строго для этой вкладки
    bool auto_lookup_online_player_names = true; // Автоматически определять ники лицензионных UUID v4 через PlayerDB (кэш 14 дн.)
    bool prefer_legacy_jar_for_old_worlds = false; // Для миров < 1.13 искать старый client.jar вместо нового + Programmer Art
    bool prompt_open_options_on_world_click = false; // Показывать окно выбора режима/JAR/модов при открытии мира

    // 5. Назначаемые горячие клавиши
    KeyBindings keys{};

    // Недавние миры для стартового экрана
    std::vector<RecentWorldEntry> recent_worlds;

    // Пользовательские папки лаунчеров / сборок (например D:\Games\PrismLauncher)
    std::vector<std::string> custom_launcher_dirs;

    // Индивидуальные привязки JAR и модов к конкретным мирам (не ломают остальные вкладки)
    std::vector<WorldAssetBinding> world_asset_bindings;

    // Общий стек модов и ресурспаков (восстанавливается при запуске)
    std::vector<SavedSourceEntry> saved_mods;
    std::vector<SavedSourceEntry> saved_resource_packs;

    // Отключённые пользователем Lua-плагины MMEP (по ID плагина / имени файла без .lua)
    std::vector<std::string> disabled_lua_plugins;
};

[[nodiscard]] std::filesystem::path resolve_settings_file_path();
[[nodiscard]] UserSettings load_user_settings_from_path(const std::filesystem::path& path, bool* loaded_ok = nullptr);
[[nodiscard]] UserSettings load_user_settings();
bool save_user_settings_to_path(const UserSettings& settings, const std::filesystem::path& path);
bool save_user_settings(const UserSettings& settings);

void record_recent_world(UserSettings& settings, const std::filesystem::path& world_dir);

// Авто-поиск локально установленных client.jar (.minecraft, PrismLauncher, MultiMC, CurseForge, ATLauncher и т.д.)
[[nodiscard]] std::vector<std::filesystem::path> discover_local_client_jars(
    const std::vector<std::string>& extra_launcher_dirs = {});

// Форматирует понятное имя client.jar (например, ".../versions/26w14a/client.jar" -> "26w14a (client.jar)")
[[nodiscard]] std::string format_client_jar_label(const std::filesystem::path& jar_path);

// Проверяет, лежит ли client.jar внутри кэша MMEP (vs внешний лаунчер)
[[nodiscard]] bool is_mmep_cached_client_jar(const std::filesystem::path& jar_path);

// Авто-поиск официального Mojang пака Programmer Art (из кэша MMEP или assets/indexes локальных лаунчеров)
[[nodiscard]] std::vector<std::filesystem::path> discover_local_programmer_art_packs();

} // namespace mmep::desktop
