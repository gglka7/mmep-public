// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"

#include "mmep/render/voxel_renderer.hpp"

#include <SDL3/SDL.h>

namespace mmep::desktop {

// Обрабатывает события завершённых нативных диалогов SDL3.
void process_pending_dialogs(AppState& state);

// Отрисовывает весь десктопный каркас MMEP:
// меню, верхнюю полосу режимов, DockSpace (Left/Center/Right), 3D Вьюпорт, status bar и модалки.
// Возвращает false, если пользователь выбрал "Выход".
[[nodiscard]] bool draw_desktop_ui(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    float dt_seconds);

} // namespace mmep::desktop
