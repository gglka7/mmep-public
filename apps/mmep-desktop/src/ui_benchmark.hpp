// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include "mmep/render/voxel_renderer.hpp"

#include <SDL3/SDL.h>

namespace mmep::desktop {

void draw_benchmark_modal(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors);

} // namespace mmep::desktop
