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

struct KeyBindings {
    int fly_up = static_cast<int>(ImGuiKey_E);
    int fly_down = static_cast<int>(ImGuiKey_Q);
    int toggle_walk_physics = static_cast<int>(ImGuiKey_G);
    int focus_selection = static_cast<int>(ImGuiKey_F);
    int cycle_viewport_mode = static_cast<int>(ImGuiKey_V);
    int tool_select = static_cast<int>(ImGuiKey_B);
    int tool_eyedropper = static_cast<int>(ImGuiKey_I);
    int brush_smaller = static_cast<int>(ImGuiKey_LeftBracket);
    int brush_larger = static_cast<int>(ImGuiKey_RightBracket);
    int open_command_bar = static_cast<int>(ImGuiKey_Slash);
    int toggle_hd_frame = static_cast<int>(ImGuiKey_H);
    int delete_selection = static_cast<int>(ImGuiKey_Delete);
};

[[nodiscard]] const char* key_display_name(int imgui_key_code) noexcept;
[[nodiscard]] std::uint64_t query_total_system_ram_bytes() noexcept;

struct UserSettings {
    // 1. Интерфейс
    ThemePreset theme = ThemePreset::BlenderDark;
    AccentPreset accent = AccentPreset::BlenderBlue;
    float ui_rounding = 4.0f;

    // 2. Навигация и Камера (настраиваемые лимиты скорости и ускорения)
    float default_camera_speed = 24.0f;
    float camera_speed_min = 1.0f;            // 0.5..50 бл/с
    float camera_speed_max = 1000.0f;         // 50..5000 бл/с
    float camera_sprint_multiplier = 3.0f;    // Shift ускорение (1.5..10.0x)
    float camera_slow_multiplier = 0.25f;     // Alt замедление (0.05..0.8x)
    float mouse_sensitivity = 0.22f;
    bool invert_mouse_y = false;
    bool swap_qe_vertical = false;
    float walk_speed = 5.6f;

    // 3. 3D и Производительность (свободные лимиты для современных систем)
    int default_stream_radius = 16;           // 4..128 чанков
    int max_gpu_vram_mb = 2048;               // 256..16384 МиБ (до 16 ГиБ VRAM)
    int world_cache_mb = 1024;                // 256..16384 МиБ
    int worker_threads = 0;                   // 0 = авто (по ядрам CPU), 1..32
    int ram_budget_percent = 60;              // 30..85 % от ОЗУ системы
    int auto_surface_threshold_chunks = 600;  // Авто-режим «Только поверхность» при > N чанков (0 = выкл)
    bool auto_cull_caves = true;
    bool colorize_without_client_jar = true;

    // 4. Файлы, Безопасность и Автосохранение
    bool safe_world_copy_mode = true;         // Защищает оригинальный мир (сохранение в копию по умолчанию)
    bool verbose_debug_logs = false;          // Подробные диагностические логи (в релизе выкл по умолчанию)
    bool autosave_enabled = true;
    int autosave_interval_min = 2;            // 1..60 мин
    int autosave_max_versions = 5;            // Кольцевой буфер снимков на мир
    bool autosave_write_directly = false;
    std::string autosave_custom_dir;
    std::string default_vanilla_client_jar;
    bool remember_mods_on_startup = true;

    // 5. Назначаемые горячие клавиши
    KeyBindings keys{};

    // Недавние миры для стартового экрана
    std::vector<RecentWorldEntry> recent_worlds;

    // Общий стек модов и ресурспаков (восстанавливается при запуске)
    std::vector<SavedSourceEntry> saved_mods;
    std::vector<SavedSourceEntry> saved_resource_packs;
};

[[nodiscard]] std::filesystem::path resolve_settings_file_path();
[[nodiscard]] UserSettings load_user_settings();
bool save_user_settings(const UserSettings& settings);

void record_recent_world(UserSettings& settings, const std::filesystem::path& world_dir);

// Авто-поиск локально установленных client.jar (.minecraft, PrismLauncher, MultiMC и т.д.)
[[nodiscard]] std::vector<std::filesystem::path> discover_local_client_jars();

} // namespace mmep::desktop
