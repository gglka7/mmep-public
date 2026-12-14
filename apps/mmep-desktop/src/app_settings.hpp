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

struct UserSettings {
    // 1. Интерфейс
    ThemePreset theme = ThemePreset::BlenderDark;
    AccentPreset accent = AccentPreset::BlenderBlue;
    float ui_rounding = 4.0f;

    // 2. Навигация и Камера
    float default_camera_speed = 24.0f;
    float mouse_sensitivity = 0.22f;
    bool invert_mouse_y = false;
    bool swap_qe_vertical = false; // false = как в Blender (E вверх, Q вниз); true = Q вверх, E вниз
    float walk_speed = 5.6f;

    // 3. 3D и Производительность (поддержка больших областей и многопоточности)
    int default_stream_radius = 16;           // 4..128 чанков
    int max_gpu_vram_mb = 1024;               // 256..6144 МиБ
    int world_cache_mb = 1024;                // 256..8192 МиБ
    int worker_threads = 0;                   // 0 = авто (по ядрам CPU), 1..16
    int ram_budget_percent = 55;              // 30..75 % от ОЗУ системы
    int auto_surface_threshold_chunks = 300;  // Авто-режим «Только поверхность» при > N чанков (0 = выкл)
    bool auto_cull_caves = true;
    bool colorize_without_client_jar = true;

    // 4. Файлы и Автосохранение (в стиле Blender)
    bool autosave_enabled = true;
    int autosave_interval_min = 2; // 1..60 мин
    int autosave_max_versions = 5; // Кольцевой буфер снимков на мир
    bool autosave_write_directly = false;
    std::string autosave_custom_dir;
    std::string default_vanilla_client_jar;
    bool remember_mods_on_startup = true;

    // Недавние миры для стартового экрана
    std::vector<RecentWorldEntry> recent_worlds;

    // Сохранённый стек локальных модов и ресурспаков (восстанавливается при запуске)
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
