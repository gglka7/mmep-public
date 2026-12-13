// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <spdlog/spdlog.h>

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

std::string_view accent_preset_name(AccentPreset preset) noexcept {
    switch (preset) {
        case AccentPreset::AmberCopper: return "Янтарь (#D9822B)";
        case AccentPreset::EmeraldTeal: return "Изумруд (#2AB59A)";
        case AccentPreset::SteelBlue:   return "Сталь (#4E8CC7)";
    }
    return "Янтарь (#D9822B)";
}

UiColors make_ui_colors(AccentPreset preset) noexcept {
    UiColors c{};
    c.bg_canvas        = rgba_hex(0x16181C);
    c.bg_panel         = rgba_hex(0x1F2228);
    c.bg_panel_alt     = rgba_hex(0x1A1D22);
    c.bg_control       = rgba_hex(0x262A32);
    c.bg_control_hover = rgba_hex(0x313641);
    c.bg_header        = rgba_hex(0x23272F);
    c.border           = rgba_hex(0x2A2E37);
    c.border_strong    = rgba_hex(0x3D4350);
    c.text_primary     = rgba_hex(0xE4E7EC);
    c.text_muted       = rgba_hex(0x9299A6);
    c.status_ok        = rgba_hex(0x4EA86E);
    c.status_warn      = rgba_hex(0xD99B2B);
    c.status_err       = rgba_hex(0xD15353);

    switch (preset) {
        case AccentPreset::AmberCopper:
            c.accent        = rgba_hex(0xD9822B);
            c.accent_hover  = rgba_hex(0xE6933E);
            c.accent_active = rgba_hex(0xBC6B1C);
            c.accent_subtle = rgba_hex(0xD9822B, 0.24f);
            break;
        case AccentPreset::EmeraldTeal:
            c.accent        = rgba_hex(0x2AB59A);
            c.accent_hover  = rgba_hex(0x38C8AC);
            c.accent_active = rgba_hex(0x20957E);
            c.accent_subtle = rgba_hex(0x2AB59A, 0.24f);
            break;
        case AccentPreset::SteelBlue:
            c.accent        = rgba_hex(0x4E8CC7);
            c.accent_hover  = rgba_hex(0x619DD6);
            c.accent_active = rgba_hex(0x3D75AB);
            c.accent_subtle = rgba_hex(0x4E8CC7, 0.24f);
            break;
    }

    return c;
}

void init_desktop_style(float ui_scale, AccentPreset preset) {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();

    // Компактная десктопная геометрия без "веб-карточек" и больших скруглений
    style.WindowPadding     = ImVec2(8.0f, 6.0f);
    style.FramePadding      = ImVec2(6.0f, 3.0f);
    style.CellPadding       = ImVec2(5.0f, 3.0f);
    style.ItemSpacing       = ImVec2(6.0f, 4.0f);
    style.ItemInnerSpacing  = ImVec2(4.0f, 4.0f);
    style.IndentSpacing     = 14.0f;
    style.ScrollbarSize     = 12.0f;
    style.GrabMinSize       = 9.0f;

    style.WindowBorderSize     = 1.0f;
    style.ChildBorderSize      = 1.0f;
    style.PopupBorderSize      = 1.0f;
    style.FrameBorderSize      = 1.0f;
    style.TabBorderSize        = 0.0f;
    style.TabBarBorderSize     = 1.0f;
    style.DockingSeparatorSize = 2.0f;

    style.WindowRounding    = 0.0f;
    style.ChildRounding     = 2.0f;
    style.FrameRounding     = 2.0f;
    style.PopupRounding     = 3.0f;
    style.ScrollbarRounding = 2.0f;
    style.GrabRounding      = 2.0f;
    style.TabRounding       = 2.0f;

    style.WindowTitleAlign         = ImVec2(0.0f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.SeparatorTextBorderSize  = 1.0f;
    style.SeparatorTextAlign       = ImVec2(0.0f, 0.5f);
    style.SeparatorTextPadding     = ImVec2(6.0f, 2.0f);

    apply_desktop_colors(preset);

    style.ScaleAllSizes(ui_scale);
    style.FontScaleDpi = ui_scale;
}

void apply_desktop_colors(AccentPreset preset) {
    const UiColors c = make_ui_colors(preset);
    ImVec4* col = ImGui::GetStyle().Colors;

    col[ImGuiCol_Text]                 = c.text_primary;
    col[ImGuiCol_TextDisabled]         = c.text_muted;
    col[ImGuiCol_WindowBg]             = c.bg_panel;
    col[ImGuiCol_ChildBg]              = c.bg_panel_alt;
    col[ImGuiCol_PopupBg]              = rgba_hex(0x1B1E24, 0.98f);
    col[ImGuiCol_Border]               = c.border;
    col[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    col[ImGuiCol_FrameBg]              = c.bg_control;
    col[ImGuiCol_FrameBgHovered]       = c.bg_control_hover;
    col[ImGuiCol_FrameBgActive]        = rgba_hex(0x363C49);

    col[ImGuiCol_TitleBg]              = c.bg_canvas;
    col[ImGuiCol_TitleBgActive]        = c.bg_header;
    col[ImGuiCol_TitleBgCollapsed]     = c.bg_canvas;
    col[ImGuiCol_MenuBarBg]            = c.bg_canvas;

    col[ImGuiCol_ScrollbarBg]          = c.bg_panel_alt;
    col[ImGuiCol_ScrollbarGrab]        = rgba_hex(0x383E4A);
    col[ImGuiCol_ScrollbarGrabHovered] = rgba_hex(0x495162);
    col[ImGuiCol_ScrollbarGrabActive]  = c.accent;

    col[ImGuiCol_CheckMark]            = c.accent;
    col[ImGuiCol_SliderGrab]           = c.accent;
    col[ImGuiCol_SliderGrabActive]     = c.accent_hover;

    col[ImGuiCol_Button]               = c.bg_control;
    col[ImGuiCol_ButtonHovered]        = c.bg_control_hover;
    col[ImGuiCol_ButtonActive]         = c.accent_active;

    col[ImGuiCol_Header]               = rgba_hex(0x282D36);
    col[ImGuiCol_HeaderHovered]        = c.accent_subtle;
    col[ImGuiCol_HeaderActive]         = rgba_hex(0x323846);

    col[ImGuiCol_Separator]            = c.border;
    col[ImGuiCol_SeparatorHovered]     = c.accent;
    col[ImGuiCol_SeparatorActive]      = c.accent_hover;

    col[ImGuiCol_ResizeGrip]           = rgba_hex(0x383E4A, 0.50f);
    col[ImGuiCol_ResizeGripHovered]    = c.accent;
    col[ImGuiCol_ResizeGripActive]     = c.accent_hover;

    col[ImGuiCol_Tab]                  = c.bg_canvas;
    col[ImGuiCol_TabHovered]           = c.bg_control_hover;
    col[ImGuiCol_TabSelected]          = c.bg_panel;
    col[ImGuiCol_TabSelectedOverline]  = c.accent;
    col[ImGuiCol_TabDimmed]            = c.bg_canvas;
    col[ImGuiCol_TabDimmedSelected]    = c.bg_panel;
    col[ImGuiCol_TabDimmedSelectedOverline] = c.border_strong;

    col[ImGuiCol_DockingPreview]       = c.accent_subtle;
    col[ImGuiCol_DockingEmptyBg]       = c.bg_canvas;

    col[ImGuiCol_PlotLines]            = c.accent;
    col[ImGuiCol_PlotLinesHovered]     = c.accent_hover;
    col[ImGuiCol_PlotHistogram]        = c.accent;
    col[ImGuiCol_PlotHistogramHovered] = c.accent_hover;

    col[ImGuiCol_TableHeaderBg]        = c.bg_header;
    col[ImGuiCol_TableBorderStrong]    = c.border_strong;
    col[ImGuiCol_TableBorderLight]     = c.border;
    col[ImGuiCol_TableRowBg]           = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    col[ImGuiCol_TableRowBgAlt]        = rgba_hex(0xFFFFFF, 0.025f);

    col[ImGuiCol_TextSelectedBg]       = c.accent_subtle;
    col[ImGuiCol_DragDropTarget]       = c.accent;
    col[ImGuiCol_NavCursor]            = c.accent;
    col[ImGuiCol_NavWindowingHighlight] = c.accent;
    col[ImGuiCol_NavWindowingDimBg]    = rgba_hex(0x000000, 0.45f);
    col[ImGuiCol_ModalWindowDimBg]     = rgba_hex(0x0A0B0E, 0.62f);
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

    fonts.regular = try_load_first_font(io, sans_candidates, base_size_px, "UI sans");
    if (fonts.regular == nullptr) {
        fonts.regular = io.Fonts->AddFontDefault();
    }

    fonts.mono = try_load_first_font(io, mono_candidates, base_size_px - 1.0f, "UI mono");
    if (fonts.mono == nullptr) {
        fonts.mono = fonts.regular;
    }

    return fonts;
}

} // namespace mmep::desktop
