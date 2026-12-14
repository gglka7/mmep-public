// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include <SDL3/SDL.h>

namespace mmep::desktop {

// Полноценный менеджер модов, ресурспаков, client.jar, Modrinth и инстансов в стиле Prism Launcher
void draw_mods_manager_modal(SDL_Window* window, AppState& state, const UiColors& colors);

} // namespace mmep::desktop
