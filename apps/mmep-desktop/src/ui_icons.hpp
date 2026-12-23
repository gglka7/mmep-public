// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "ui_theme.hpp"

#include <imgui.h>

namespace mmep::desktop {

enum class UiIcon {
    Home = 0,
    Folder,
    World,
    Map2D,
    Cube3D,
    OrthoTop,
    Isometric,
    SelectBox,
    Eyedropper,
    BrushCube,
    BrushSphere,
    BrushSmooth,
    BrushBiome,
    Eraser,
    FillBucket,
    ReplaceSwap,
    ModPuzzle,
    ResourcePack,
    ProgrammerArt,
    JavaJar,
    DownloadCloud,
    InstanceBox,
    Plus,
    Trash,
    ArrowUp,
    ArrowDown,
    Check,
    Warning,
    Undo,
    Redo,
    Save,
    SettingsGear,
    FilterFunnel,
    ExportOut,
    Camera,
    PhysicsWalk,
    Layers,
    Search,
    Refresh,
    Stop,
    Help,
    LogTerminal,
    DrainWater,
    LeafOff,
    PasteStamp,
    Copy,
    Cut,
    RotateCw,
    EyeOpen,
    EyeClosed,
    Lock,
    Unlock,
    ShieldCopy,
    History,
    FrameCrop,
    LauncherPrism,
    LauncherModrinth,
    LauncherOfficial,
    LauncherMultiMC,
};

// Возвращает подходящую иконку и акцентный цвет для имени лаунчера (Prism / Modrinth / Official / MultiMC)
[[nodiscard]] UiIcon launcher_icon_for_name(std::string_view launcher) noexcept;
[[nodiscard]] ImU32 launcher_tint_for_name(std::string_view launcher) noexcept;

// Отрисовка чёткой векторной иконки в квадрате [pos .. pos + (size, size)]
void draw_ui_icon(ImDrawList* dl, ImVec2 pos, float size, UiIcon icon, ImU32 color);

// Кнопка с векторной иконкой слева и текстом справа (в стиле Prism Launcher / Blender)
bool draw_icon_button(
    UiIcon icon,
    const char* label,
    const UiColors& colors,
    bool active = false,
    ImVec2 size = ImVec2(0.0f, 0.0f),
    ImU32 icon_tint = 0);

// Компактная кнопка с иконкой (для тулбаров и панелей действий)
bool draw_icon_small_button(
    UiIcon icon,
    const char* label,
    const UiColors& colors,
    bool active = false,
    ImU32 icon_tint = 0);

// Квадратная кнопка-иконка для вертикальной T-панели инструментов во вьюпорте (как в Blender)
bool draw_icon_tool_button(
    UiIcon icon,
    const char* id,
    const char* tooltip,
    float box_size,
    bool active,
    const UiColors& colors,
    ImU32 icon_tint = 0);

// Пункт вертикальной навигации с иконкой (как в Prism Launcher / Blender Preferences)
bool draw_icon_nav_item(
    UiIcon icon,
    const char* label,
    bool selected,
    float height,
    const UiColors& colors,
    ImU32 icon_tint = 0);

} // namespace mmep::desktop
