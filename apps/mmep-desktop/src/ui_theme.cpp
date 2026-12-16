// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace mmep::desktop {

namespace {

constexpr ImVec4 rgba_hex(unsigned int rgb, float a = 1.0f) noexcept {
    const float r = static_cast<float>((rgb >> 16) & 0xFFU) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFFU) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFFU) / 255.0f;
    return ImVec4(r, g, b, a);
}

ImFont* try_load_first_font(
    ImGuiIO& io,
    const std::vector<std::filesystem::path>& candidates,
    float size_px,
    const char* label) {
    std::error_code ec;
    for (const auto& font_path : candidates) {
        if (std::filesystem::is_regular_file(font_path, ec) && !ec) {
            const std::string utf8 = mmep::io::path_to_utf8(font_path);
            ImFont* font = io.Fonts->AddFontFromFileTTF(utf8.c_str(), size_px);
            if (font != nullptr) {
                spdlog::info("Loaded {} font: {}", label, utf8);
                return font;
            }
        }
    }
    return nullptr;
}

} // namespace

std::string_view theme_preset_name(ThemePreset theme) noexcept {
    switch (theme) {
        case ThemePreset::BlenderDark:  return "Графит (нейтральная)";
        case ThemePreset::DarkSlate:    return "Тёмный сланец";
        case ThemePreset::WarmCharcoal: return "Тёплый антрацит";
    }
    return "Графит (нейтральная)";
}

std::string_view accent_preset_name(AccentPreset preset) noexcept {
    switch (preset) {
        case AccentPreset::BlenderBlue: return "Кобальт (#4772B3)";
        case AccentPreset::AmberCopper: return "Янтарь (#D48535)";
        case AccentPreset::EmeraldTeal: return "Изумруд (#2FA68E)";
        case AccentPreset::Amethyst:    return "Аметист (#8E6CD8)";
    }
    return "Кобальт (#4772B3)";
}

UiColors make_ui_colors(ThemePreset theme, AccentPreset preset) noexcept {
    UiColors c{};

    switch (theme) {
        case ThemePreset::BlenderDark:
            // Спокойная нейтральная студийная палитра в духе Blender 4.x (без кислотных обводок)
            c.bg_chrome        = rgba_hex(0x1D1D1D);
            c.bg_canvas        = rgba_hex(0x232323);
            c.bg_panel         = rgba_hex(0x303030);
            c.bg_panel_alt     = rgba_hex(0x282828);
            c.bg_subpanel      = rgba_hex(0x383838);
            c.bg_control       = rgba_hex(0x474747);
            c.bg_control_hover = rgba_hex(0x555555);
            c.bg_header        = rgba_hex(0x2B2B2B);
            c.border           = rgba_hex(0x1F1F1F);
            c.border_strong    = rgba_hex(0x4A4A4A);
            c.text_primary     = rgba_hex(0xE6E6E6);
            c.text_muted       = rgba_hex(0x9E9E9E);
            break;

        case ThemePreset::DarkSlate:
            c.bg_chrome        = rgba_hex(0x181B20);
            c.bg_canvas        = rgba_hex(0x1C2026);
            c.bg_panel         = rgba_hex(0x262B33);
            c.bg_panel_alt     = rgba_hex(0x20242B);
            c.bg_subpanel      = rgba_hex(0x2E343E);
            c.bg_control       = rgba_hex(0x3B424F);
            c.bg_control_hover = rgba_hex(0x485160);
            c.bg_header        = rgba_hex(0x22272F);
            c.border           = rgba_hex(0x171A1F);
            c.border_strong    = rgba_hex(0x434B59);
            c.text_primary     = rgba_hex(0xE5E8EE);
            c.text_muted       = rgba_hex(0x98A0AE);
            break;

        case ThemePreset::WarmCharcoal:
            c.bg_chrome        = rgba_hex(0x1E1C1B);
            c.bg_canvas        = rgba_hex(0x242220);
            c.bg_panel         = rgba_hex(0x322F2C);
            c.bg_panel_alt     = rgba_hex(0x2A2825);
            c.bg_subpanel      = rgba_hex(0x3B3734);
            c.bg_control       = rgba_hex(0x4A4541);
            c.bg_control_hover = rgba_hex(0x59534E);
            c.bg_header        = rgba_hex(0x2D2A27);
            c.border           = rgba_hex(0x1E1C1A);
            c.border_strong    = rgba_hex(0x524C47);
            c.text_primary     = rgba_hex(0xEAE6E1);
            c.text_muted       = rgba_hex(0xA49E96);
            break;
    }

    c.status_ok   = rgba_hex(0x55B274);
    c.status_warn = rgba_hex(0xDFA23A);
    c.status_err  = rgba_hex(0xD95C5C);

    switch (preset) {
        case AccentPreset::BlenderBlue:
            c.accent        = rgba_hex(0x4772B3);
            c.accent_hover  = rgba_hex(0x5886CC);
            c.accent_active = rgba_hex(0x3B619A);
            c.accent_subtle = rgba_hex(0x4772B3, 0.28f);
            break;
        case AccentPreset::AmberCopper:
            c.accent        = rgba_hex(0xD48535);
            c.accent_hover  = rgba_hex(0xE29648);
            c.accent_active = rgba_hex(0xB86F26);
            c.accent_subtle = rgba_hex(0xD48535, 0.26f);
            break;
        case AccentPreset::EmeraldTeal:
            c.accent        = rgba_hex(0x2FA68E);
            c.accent_hover  = rgba_hex(0x3DB9A0);
            c.accent_active = rgba_hex(0x248B76);
            c.accent_subtle = rgba_hex(0x2FA68E, 0.26f);
            break;
        case AccentPreset::Amethyst:
            c.accent        = rgba_hex(0x8E6CD8);
            c.accent_hover  = rgba_hex(0xA283E5);
            c.accent_active = rgba_hex(0x7555BD);
            c.accent_subtle = rgba_hex(0x8E6CD8, 0.28f);
            break;
    }

    return c;
}

void init_desktop_style(
    float ui_scale,
    ThemePreset theme,
    AccentPreset preset,
    float rounding) {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();

    // Мягкая нативная десктопная геометрия в стиле Blender 4.x (без острых углов и без лишних рамок на каждой кнопке)
    style.WindowPadding     = ImVec2(8.0f, 7.0f);
    style.FramePadding      = ImVec2(8.0f, 4.0f);
    style.CellPadding       = ImVec2(6.0f, 4.0f);
    style.ItemSpacing       = ImVec2(6.0f, 5.0f);
    style.ItemInnerSpacing  = ImVec2(5.0f, 4.0f);
    style.IndentSpacing     = 14.0f;
    style.ScrollbarSize     = 11.0f;
    style.GrabMinSize       = 10.0f;

    style.WindowBorderSize     = 1.0f;
    style.ChildBorderSize      = 1.0f;
    style.PopupBorderSize      = 1.0f;
    style.FrameBorderSize      = 1.0f; // Чёткая читаемая обводка кнопок, чекбоксов, слайдеров и полей ввода
    style.TabBorderSize        = 1.0f;
    style.TabBarBorderSize     = 1.0f;
    style.DockingSeparatorSize = 2.0f;

    style.WindowTitleAlign         = ImVec2(0.0f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.SeparatorTextBorderSize  = 1.0f;
    style.SeparatorTextAlign       = ImVec2(0.0f, 0.5f);
    style.SeparatorTextPadding     = ImVec2(6.0f, 3.0f);

    apply_desktop_theme(theme, preset, rounding);

    style.ScaleAllSizes(ui_scale);
    style.FontScaleDpi = ui_scale;
}

void apply_desktop_theme(
    ThemePreset theme,
    AccentPreset preset,
    float rounding) {
    const float r = std::clamp(rounding, 0.0f, 8.0f);
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding    = 0.0f;
    style.ChildRounding     = r;
    style.FrameRounding     = r;
    style.PopupRounding     = std::min(8.0f, r + 1.0f);
    style.ScrollbarRounding = std::max(4.0f, r + 2.0f);
    style.GrabRounding      = r;
    style.TabRounding       = r;

    const UiColors c = make_ui_colors(theme, preset);
    ImVec4* col = style.Colors;

    col[ImGuiCol_Text]                  = c.text_primary;
    col[ImGuiCol_TextDisabled]          = c.text_muted;
    col[ImGuiCol_WindowBg]              = c.bg_panel;
    col[ImGuiCol_ChildBg]               = c.bg_panel_alt;
    col[ImGuiCol_PopupBg]               = ImVec4(c.bg_header.x, c.bg_header.y, c.bg_header.z, 0.98f);
    col[ImGuiCol_Border]                = c.border_strong;
    col[ImGuiCol_BorderShadow]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    // Более тёмный углублённый фон контролов, чтобы чекбоксы, инпуты и слайдеры были видны сразу без наведения
    col[ImGuiCol_FrameBg]               = ImVec4(
        std::max(0.0f, c.bg_canvas.x * 0.85f),
        std::max(0.0f, c.bg_canvas.y * 0.85f),
        std::max(0.0f, c.bg_canvas.z * 0.85f),
        1.0f);
    col[ImGuiCol_FrameBgHovered]        = c.bg_subpanel;
    col[ImGuiCol_FrameBgActive]         = c.bg_control;

    col[ImGuiCol_TitleBg]               = c.bg_chrome;
    col[ImGuiCol_TitleBgActive]         = c.bg_header;
    col[ImGuiCol_TitleBgCollapsed]      = c.bg_chrome;
    col[ImGuiCol_MenuBarBg]             = c.bg_chrome;

    col[ImGuiCol_ScrollbarBg]           = ImVec4(c.bg_panel_alt.x, c.bg_panel_alt.y, c.bg_panel_alt.z, 0.65f);
    col[ImGuiCol_ScrollbarGrab]         = c.bg_control;
    col[ImGuiCol_ScrollbarGrabHovered]  = c.bg_control_hover;
    col[ImGuiCol_ScrollbarGrabActive]   = c.accent;

    col[ImGuiCol_CheckMark]             = c.accent_hover;
    col[ImGuiCol_SliderGrab]            = c.accent;
    col[ImGuiCol_SliderGrabActive]      = c.accent_hover;

    col[ImGuiCol_Button]                = c.bg_control;
    col[ImGuiCol_ButtonHovered]         = c.bg_control_hover;
    col[ImGuiCol_ButtonActive]          = c.accent_active;

    col[ImGuiCol_Header]                = c.bg_subpanel;
    col[ImGuiCol_HeaderHovered]         = c.bg_control_hover;
    col[ImGuiCol_HeaderActive]          = c.accent;

    col[ImGuiCol_Separator]             = c.border;
    col[ImGuiCol_SeparatorHovered]      = c.accent;
    col[ImGuiCol_SeparatorActive]       = c.accent_hover;

    col[ImGuiCol_ResizeGrip]            = ImVec4(c.border_strong.x, c.border_strong.y, c.border_strong.z, 0.45f);
    col[ImGuiCol_ResizeGripHovered]     = c.accent;
    col[ImGuiCol_ResizeGripActive]      = c.accent_hover;

    col[ImGuiCol_Tab]                   = c.bg_chrome;
    col[ImGuiCol_TabHovered]            = c.bg_subpanel;
    col[ImGuiCol_TabSelected]           = c.bg_panel;
    col[ImGuiCol_TabSelectedOverline]   = c.accent;
    col[ImGuiCol_TabDimmed]             = c.bg_chrome;
    col[ImGuiCol_TabDimmedSelected]     = c.bg_panel;
    col[ImGuiCol_TabDimmedSelectedOverline] = c.border_strong;

    col[ImGuiCol_DockingPreview]        = c.accent_subtle;
    col[ImGuiCol_DockingEmptyBg]        = c.bg_canvas;

    col[ImGuiCol_PlotLines]             = c.accent;
    col[ImGuiCol_PlotLinesHovered]      = c.accent_hover;
    col[ImGuiCol_PlotHistogram]         = c.accent;
    col[ImGuiCol_PlotHistogramHovered]  = c.accent_hover;

    col[ImGuiCol_TableHeaderBg]         = c.bg_header;
    col[ImGuiCol_TableBorderStrong]     = c.border_strong;
    col[ImGuiCol_TableBorderLight]      = c.border;
    col[ImGuiCol_TableRowBg]            = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    col[ImGuiCol_TableRowBgAlt]         = rgba_hex(0xFFFFFF, 0.025f);

    col[ImGuiCol_TextSelectedBg]        = c.accent_subtle;
    col[ImGuiCol_DragDropTarget]        = c.accent;
    col[ImGuiCol_NavCursor]             = c.accent;
    col[ImGuiCol_NavWindowingHighlight] = c.accent;
    col[ImGuiCol_NavWindowingDimBg]     = rgba_hex(0x000000, 0.45f);
    col[ImGuiCol_ModalWindowDimBg]      = rgba_hex(0x0A0A0A, 0.58f);
}

UiFonts load_desktop_fonts(ImGuiIO& io, float base_size_px) {
    UiFonts fonts{};

    const std::vector<std::filesystem::path> sans_candidates = {
#ifdef _WIN32
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf",
#else
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/inter/Inter-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
#endif
    };

    const std::vector<std::filesystem::path> mono_candidates = {
#ifdef _WIN32
        "C:/Windows/Fonts/consola.ttf",
        "C:/Windows/Fonts/lucon.ttf",
#else
        "/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
#endif
    };

    const std::vector<std::filesystem::path> fallback_symbol_candidates = {
#ifdef _WIN32
        "C:/Windows/Fonts/seguisym.ttf",
        "C:/Windows/Fonts/arial.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
#endif
    };

    auto merge_symbol_fallback = [&](float size_px) {
        static const ImWchar kSymbolRanges[] = {
            0x2010, 0x205E, // Тире, буллиты, кавычки
            0x2190, 0x21FF, // Стрелки (→ ← ↑ ↓ ↔)
            0x2200, 0x22FF, // Математические символы (± × ≠ ≤ ≥)
            0x25A0, 0x25FF, // Геометрические фигуры
            0x2700, 0x27BF, // Значки (✓ ✕)
            0,
        };
        std::error_code ec;
        for (const auto& fp : fallback_symbol_candidates) {
            if (std::filesystem::is_regular_file(fp, ec) && !ec) {
                ImFontConfig cfg{};
                cfg.MergeMode = true;
                cfg.PixelSnapH = true;
                const std::string utf8 = mmep::io::path_to_utf8(fp);
                if (io.Fonts->AddFontFromFileTTF(utf8.c_str(), size_px, &cfg, kSymbolRanges) != nullptr) {
                    spdlog::info("Merged symbol fallback font: {}", utf8);
                    return;
                }
            }
        }
    };

    fonts.regular = try_load_first_font(io, sans_candidates, base_size_px, "UI sans");
    if (fonts.regular == nullptr) {
        fonts.regular = io.Fonts->AddFontDefault();
    } else {
        merge_symbol_fallback(base_size_px);
    }

    fonts.heading = try_load_first_font(io, sans_candidates, base_size_px * 1.45f, "UI heading");
    if (fonts.heading == nullptr) {
        fonts.heading = fonts.regular;
    } else {
        merge_symbol_fallback(base_size_px * 1.45f);
    }

    fonts.mono = try_load_first_font(io, mono_candidates, base_size_px - 1.0f, "UI mono");
    if (fonts.mono == nullptr) {
        fonts.mono = fonts.regular;
    } else {
        merge_symbol_fallback(base_size_px - 1.0f);
    }

    return fonts;
}

} // namespace mmep::desktop
