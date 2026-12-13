// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <imgui.h>

#include <string_view>

namespace mmep::desktop {

enum class AccentPreset {
    AmberCopper = 0, // #D9822B - теплый инженерный акцент
    EmeraldTeal = 1, // #2AB59A - холодный технический акцент
    SteelBlue   = 2, // #4E8CC7 - сдержанный CAD-акцент
};

[[nodiscard]] std::string_view accent_preset_name(AccentPreset preset) noexcept;

struct UiColors {
    ImVec4 bg_canvas;
    ImVec4 bg_panel;
    ImVec4 bg_panel_alt;
    ImVec4 bg_control;
    ImVec4 bg_control_hover;
    ImVec4 bg_header;
    ImVec4 border;
    ImVec4 border_strong;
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
};

// Возвращает активную палитру цветов для выбранного акцента.
[[nodiscard]] UiColors make_ui_colors(AccentPreset preset) noexcept;

// Инициализирует нативную десктопную геометрию (плотные отступы, 1px границы, 2px скругления)
// и масштабирует размеры под HiDPI (вызывать один раз при создании ImGui-контекста).
void init_desktop_style(float ui_scale, AccentPreset preset);

// Применяет только цветовую палитру (безопасно вызывать в рантайме при смене акцента).
void apply_desktop_colors(AccentPreset preset);

// Загружает системные шрифты с поддержкой кириллицы (основной UI и моноширинный для цифр/координат).
[[nodiscard]] UiFonts load_desktop_fonts(ImGuiIO& io, float base_size_px);

} // namespace mmep::desktop
