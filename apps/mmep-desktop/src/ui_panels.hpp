// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"

#include <SDL3/SDL.h>

namespace mmep::desktop {

// Запускает нативный диалог SDL3 для указанного действия (потокобезопасно кладёт путь в state.dialog_queue).
void open_native_dialog(SDL_Window* window, AppState& state, DialogAction action);

// Левая док-панель: инстансы лаунчеров, открытый мир + измерения, стек Asset VFS.
void draw_left_world_and_assets_panel(SDL_Window* window, AppState& state);

// Правая док-панель: контекстный инспектор и инструменты для активного режима.
void draw_right_inspector_panel(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer);

} // namespace mmep::desktop
