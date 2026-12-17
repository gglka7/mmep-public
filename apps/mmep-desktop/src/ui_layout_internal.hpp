// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"
#include "ui_theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <cstdint>
#include <string>

namespace mmep::desktop {

// Форматирует UNIX timestamp (секунды) в локальную дату/время YYYY-MM-DD HH:MM:SS.
[[nodiscard]] std::string format_unix_datetime_local(std::int64_t unix_sec);

// Обёртка ImGui::InputText с динамическим изменением размера std::string.
bool input_text_std(const char* label, std::string& str, ImGuiInputTextFlags flags = 0);

// Полноэкранный приветственный экран MMEP Studio (вкладка «Старт»).
void draw_start_home_workspace(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    const ImVec2& size);

// Модальное окно настроек MMEP (Правка -> Настройки... / Ctrl+,).
void draw_preferences_modal(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors);

} // namespace mmep::desktop
