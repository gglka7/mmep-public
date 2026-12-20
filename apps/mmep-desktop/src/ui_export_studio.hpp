// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include "mmep/render/voxel_renderer.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

namespace mmep::desktop {

// Выделенная студия экспорта (полноразмерное рабочее пространство в стиле Blender Dark):
// калькулятор размера и треугольников, разбиение больших карт на тайлы, выбор осей/поворота,
// стек ресурспаков с pack.png и живой 2D-предпросмотр выделенной области с сеткой тайлов.
void draw_export_studio_workspace(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ImVec2& pos,
    const ImVec2& size);

} // namespace mmep::desktop
