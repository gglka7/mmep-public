// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <string>
#include <string_view>

#include <imgui.h>

namespace mmep::desktop {

enum class ThemePreset {
    BlenderDark    = 0, // Графит (нейтральная тёмная)
    DarkSlate      = 1, // Тёмный сланец
    WarmCharcoal   = 2, // Тёплый антрацит
    Obsidian       = 3, // Обсидиан (глубокая OLED-тёмная)
    NordFrost      = 4, // Арктический сланец (Nord)
    DeepForest     = 5, // Хвойная ночь (Deep Forest)
    LightStudio    = 6, // Светлая студия (Дневная)
    MinecraftPixel = 7, // Пиксельная (0px углы, чёткие 1px рамки)
};

enum class AccentPreset {
    BlenderBlue = 0, // #4772B3 — кобальт
    AmberCopper = 1, // #D48535 — янтарь
    EmeraldTeal = 2, // #2FA68E — изумруд
    Amethyst    = 3, // #8E6CD8 — аметист
    CrimsonRed  = 4, // #C94A54 — рубин
    GoldBlock   = 5, // #D8A932 — золото
};

[[nodiscard]] std::string_view theme_preset_name(ThemePreset theme) noexcept;
[[nodiscard]] std::string_view accent_preset_name(AccentPreset preset) noexcept;

struct UiColors {
    ImVec4 bg_chrome;        // Верхняя полоса, меню, неактивные вкладки
    ImVec4 bg_canvas;        // Фон 3D/2D полотна и нижней строки состояния
    ImVec4 bg_panel;         // Основной фон редакторов / доков
    ImVec4 bg_panel_alt;     // Утопленные списки и подразделы
    ImVec4 bg_subpanel;      // Выделенные блоки свойств (Blender sub-panel)
    ImVec4 bg_control;       // Кнопки, поля ввода, слайдеры
    ImVec4 bg_control_hover; // Наведение
    ImVec4 bg_header;        // Заголовки секций и активная шапка
    ImVec4 border;           // Мягкий разделитель панелей
    ImVec4 border_strong;    // Контрастный разделитель
    ImVec4 text_primary;
    ImVec4 text_muted;
    ImVec4 accent;
    ImVec4 accent_hover;
    ImVec4 accent_active;
    ImVec4 accent_subtle;
    ImVec4 status_ok;
    ImVec4 status_warn;
    ImVec4 status_err;
};

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* mono = nullptr;
    ImFont* heading = nullptr;
};

[[nodiscard]] UiColors make_ui_colors(ThemePreset theme, AccentPreset preset) noexcept;

void init_desktop_style(
    float ui_scale,
    ThemePreset theme,
    AccentPreset preset,
    float rounding = 4.0f);

void apply_desktop_theme(
    ThemePreset theme,
    AccentPreset preset,
    float rounding = 4.0f);

[[nodiscard]] UiFonts load_desktop_fonts(ImGuiIO& io, float base_size_px);

} // namespace mmep::desktop
