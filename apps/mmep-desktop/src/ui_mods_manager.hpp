// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

namespace mmep::desktop {

// Полноценный менеджер модов, ресурспаков, client.jar, Modrinth и инстансов (модальное окно Ctrl+M)
void draw_mods_manager_modal(SDL_Window* window, AppState& state, const UiColors& colors);

// Встроенное рабочее пространство «Ресурсы» (в стиле Blender Workspaces)
void draw_mods_manager_workspace(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    const ImVec2& size);

// Переиспользуемые вкладки «Адаптеры API v2» и «Плагины MMEP» (отображаются и в Ресурсах, и в Настройках)
void draw_mod_adapters_tab_content(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h);

void draw_lua_plugins_tab_content(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h);

} // namespace mmep::desktop
