// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include "mmep/render/voxel_renderer.hpp"

#include <SDL3/SDL.h>

namespace mmep::desktop {

// Отрисовывает полотно 2D-карты, сетки чанков/регионов, выделение и HUD 2D-карты.
void draw_map_2d_canvas(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ImVec2& canvas_pos,
    const ImVec2& canvas_size,
    bool canvas_hovered,
    bool viewport_focused,
    float dt_seconds);

// Отрисовывает центральную док-панель «Вьюпорт» с 4 режимами:
// 2D Карта | 3D | Орто Сверху | 2.5D Indev, оверлеями, компасом/триэдром и HUD.
void draw_center_viewport(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    float dt_seconds);

} // namespace mmep::desktop
