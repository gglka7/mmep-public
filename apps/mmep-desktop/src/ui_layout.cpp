// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout.hpp"

#include "ui_panels.hpp"
#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace mmep::desktop {

namespace {

struct DialogCallbackContext {
    DialogQueue* queue = nullptr;
    DialogAction action = DialogAction::None;
};

void SDLCALL on_sdl_dialog_completed(void* userdata, const char* const* filelist, int filter) {
    (void)filter;
    std::unique_ptr<DialogCallbackContext> ctx(static_cast<DialogCallbackContext*>(userdata));
    if (ctx == nullptr || ctx->queue == nullptr) {
        return;
    }
    if (filelist == nullptr || filelist[0] == nullptr) {
        return;
    }
    ctx->queue->push(ctx->action, mmep::io::path_from_utf8(filelist[0]));
}

ImVec4 severity_color(const UiColors& colors, StatusSeverity sev) noexcept {
    switch (sev) {
        case StatusSeverity::Info:    return colors.text_muted;
        case StatusSeverity::Success: return colors.status_ok;
        case StatusSeverity::Warning: return colors.status_warn;
        case StatusSeverity::Error:   return colors.status_err;
    }
    return colors.text_muted;
}

void draw_mode_segment_button(
    const char* label,
    WorkspaceMode target,
    AppState& state,
    const UiColors& colors) {
    const bool active = (state.mode == target);
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
    }
    if (ImGui::Button(label)) {
        state.mode = target;
    }
    if (active) {
        ImGui::PopStyleColor(4);
    }
}

void draw_top_header_strip(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    float width,
    float height) {
    (void)window;
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_header);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));

    if (ImGui::Begin("##MMEP_TopHeaderStrip", nullptr, flags)) {
        // 1. Вкладки рабочих этапов
        draw_mode_segment_button("1. Мир и Моды", WorkspaceMode::WorldAndMods, state, colors);
        ImGui::SameLine(0.0f, 3.0f);
        draw_mode_segment_button("2. 3D-Редактор", WorkspaceMode::Editor3D, state, colors);
        ImGui::SameLine(0.0f, 3.0f);
        draw_mode_segment_button("3. Экспорт", WorkspaceMode::Export, state, colors);

        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 10.0f);

        // 2. Бейдж открытого мира и DataVersion
        if (state.session != nullptr) {
            const std::string world_name = mmep::io::path_to_utf8(state.current_world_dir.filename());
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::Text("%s  DV:%d", world_name.c_str(), state.session->world_data_version());
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }

            if (state.session->is_read_only()) {
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::TextColored(colors.status_warn, "[RO]");
            } else {
                const std::size_t dirty = state.session->dirty_chunk_count();
                if (dirty > 0) {
                    ImGui::SameLine(0.0f, 6.0f);
                    ImGui::TextColored(colors.status_warn, "[изменено: %zu]", dirty);
                }
            }
        } else {
            ImGui::TextDisabled("Мир не открыт");
        }

        // 3. Undo / Redo / Сохранить
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 10.0f);

        const bool busy = state.is_job_running();
        const bool can_undo = (state.session != nullptr && !busy && state.session->can_undo());
        const bool can_redo = (state.session != nullptr && !busy && state.session->can_redo());
        const std::size_t undo_cnt = (state.session != nullptr) ? state.session->undo_count() : 0;
        const std::size_t redo_cnt = (state.session != nullptr) ? state.session->redo_count() : 0;
        const std::size_t dirty_cnt = (state.session != nullptr) ? state.session->dirty_chunk_count() : 0;

        char undo_label[48];
        char redo_label[48];
        std::snprintf(undo_label, sizeof(undo_label), "Отмена (%zu)##TopUndo", undo_cnt);
        std::snprintf(redo_label, sizeof(redo_label), "Повтор (%zu)##TopRedo", redo_cnt);

        ImGui::BeginDisabled(!can_undo);
        if (ImGui::Button(undo_label)) {
            state.perform_undo();
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 4.0f);
        ImGui::BeginDisabled(!can_redo);
        if (ImGui::Button(redo_label)) {
            state.perform_redo();
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 6.0f);
        const bool can_save = (state.session != nullptr && !state.session->is_read_only() && !busy && dirty_cnt > 0);
        ImGui::BeginDisabled(!can_save);
        if (can_save) {
            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
        }
        if (ImGui::Button("Сохранить##TopSave")) {
            state.show_save_confirm_modal = true;
        }
        if (can_save) {
            ImGui::PopStyleColor(3);
        }
        ImGui::EndDisabled();

        // 4. Правая часть: активный SDL_GPU драйвер + выбор GPU API
        const ImGuiStyle& style = ImGui::GetStyle();
        const std::string gpu_badge = "GPU:" + state.active_gpu_driver;
        float gpu_text_w = 0.0f;
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
            gpu_text_w = ImGui::CalcTextSize(gpu_badge.c_str()).x;
            ImGui::PopFont();
        } else {
            gpu_text_w = ImGui::CalcTextSize(gpu_badge.c_str()).x;
        }
        const float combo_w =
            ImGui::CalcTextSize("Авто (Vulkan / D3D12)").x +
            ImGui::GetFrameHeight() +
            style.FramePadding.x * 2.0f + 10.0f;
        const float right_block_w = gpu_text_w + 8.0f + combo_w + style.WindowPadding.x;
        const float cursor_target_x = std::max(ImGui::GetCursorPosX() + 12.0f, width - right_block_w);
        ImGui::SameLine();
        ImGui::SetCursorPosX(cursor_target_x);

        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        ImGui::TextColored(colors.accent, "%s", gpu_badge.c_str());
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }

        ImGui::SameLine(0.0f, 8.0f);
        ImGui::SetNextItemWidth(combo_w);
        const char* preview = gpu_backend_pref_label(state.gpu_pref).data();
        if (ImGui::BeginCombo("##GpuBackendCombo", preview)) {
            constexpr GpuBackendPreference kPrefs[] = {
                GpuBackendPreference::Auto,
                GpuBackendPreference::Vulkan,
                GpuBackendPreference::Direct3D12,
            };
            for (const auto p : kPrefs) {
                const bool selected = (state.gpu_pref == p);
                if (ImGui::Selectable(gpu_backend_pref_label(p).data(), selected)) {
                    state.gpu_pref = p;
                    state.gpu_restart_hint = true;
                    state.log_status(
                        StatusSeverity::Info,
                        std::string("Предпочитаемый GPU API: ") +
                            std::string(gpu_backend_pref_label(p)) +
                            " (применится при следующем запуске с флагом " +
                            std::string(gpu_backend_cli_arg(p)) + ")");
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Активный драйвер SDL_GPU: %s\nПереключение API: запуск с %s",
                state.active_gpu_driver.c_str(),
                gpu_backend_cli_arg(state.gpu_pref).data());
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void draw_center_viewport(AppState& state, const UiColors& colors) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);

    if (ImGui::Begin("3D Вьюпорт###CenterViewport", nullptr, ImGuiWindowFlags_NoCollapse)) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size = ImGui::GetContentRegionAvail();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // Инженерная координатная сетка (placeholder под SDL_GPU 3D рендер из Шага B)
        if (size.x > 8.0f && size.y > 8.0f) {
            const ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(colors.bg_canvas);
            const ImU32 grid_minor = IM_COL32(34, 38, 46, 255);
            const ImU32 grid_major = IM_COL32(48, 54, 66, 255);
            const ImU32 axis_x_col = IM_COL32(186, 74, 74, 190);
            const ImU32 axis_z_col = IM_COL32(74, 128, 196, 190);
            const ImU32 accent_col = ImGui::ColorConvertFloat4ToU32(colors.accent);
            const ImU32 accent_fill = ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.accent.x, colors.accent.y, colors.accent.z, 0.10f));

            const ImVec2 end(origin.x + size.x, origin.y + size.y);
            dl->AddRectFilled(origin, end, bg_col);
            dl->PushClipRect(origin, end, true);

            const float cx = origin.x + size.x * 0.5f;
            const float cy = origin.y + size.y * 0.54f;
            const float step = 32.0f;

            for (float x = std::fmod(cx - origin.x, step); x < size.x; x += step) {
                const float px = origin.x + x;
                const bool major = (std::fabs(std::fmod(std::round(px - cx), step * 4.0f)) < 1.0f);
                dl->AddLine(ImVec2(px, origin.y), ImVec2(px, end.y), major ? grid_major : grid_minor, 1.0f);
            }
            for (float y = std::fmod(cy - origin.y, step); y < size.y; y += step) {
                const float py = origin.y + y;
                const bool major = (std::fabs(std::fmod(std::round(py - cy), step * 4.0f)) < 1.0f);
                dl->AddLine(ImVec2(origin.x, py), ImVec2(end.x, py), major ? grid_major : grid_minor, 1.0f);
            }

            // Пересечение мировых осей X / Z
            dl->AddLine(ImVec2(origin.x, cy), ImVec2(end.x, cy), axis_x_col, 1.2f);
            dl->AddLine(ImVec2(cx, origin.y), ImVec2(cx, end.y), axis_z_col, 1.2f);

            // Схематичный изометрический каркас выделения W x H x L
            const auto [lo, hi] = state.normalized_selection();
            const float bw = static_cast<float>(std::max(1, hi.x - lo.x + 1));
            const float bh = static_cast<float>(std::max(1, hi.y - lo.y + 1));
            const float bl = static_cast<float>(std::max(1, hi.z - lo.z + 1));
            const float max_dim = std::max({bw, bh, bl, 1.0f});
            const float scale_px = std::min(size.x, size.y) * 0.24f / max_dim;

            const float sx = std::max(18.0f, bw * scale_px);
            const float sy = std::max(18.0f, bh * scale_px);
            const float sz = std::max(18.0f, bl * scale_px);

            auto iso = [&](float x, float y, float z) -> ImVec2 {
                const float ix = (x - z) * 0.866f;
                const float iy = (x + z) * 0.42f - y;
                return ImVec2(cx + ix, cy + iy);
            };

            const float hx = sx * 0.5f;
            const float hy = sy * 0.5f;
            const float hz = sz * 0.5f;

            const ImVec2 p000 = iso(-hx, -hy, -hz);
            const ImVec2 p100 = iso(+hx, -hy, -hz);
            const ImVec2 p101 = iso(+hx, -hy, +hz);
            const ImVec2 p001 = iso(-hx, -hy, +hz);
            const ImVec2 p010 = iso(-hx, +hy, -hz);
            const ImVec2 p110 = iso(+hx, +hy, -hz);
            const ImVec2 p111 = iso(+hx, +hy, +hz);
            const ImVec2 p011 = iso(-hx, +hy, +hz);

            dl->AddQuadFilled(p010, p110, p111, p011, accent_fill);
            dl->AddLine(p000, p100, accent_col, 1.5f);
            dl->AddLine(p100, p101, accent_col, 1.5f);
            dl->AddLine(p101, p001, accent_col, 1.5f);
            dl->AddLine(p001, p000, accent_col, 1.5f);

            dl->AddLine(p010, p110, accent_col, 1.5f);
            dl->AddLine(p110, p111, accent_col, 1.5f);
            dl->AddLine(p111, p011, accent_col, 1.5f);
            dl->AddLine(p011, p010, accent_col, 1.5f);

            dl->AddLine(p000, p010, accent_col, 1.5f);
            dl->AddLine(p100, p110, accent_col, 1.5f);
            dl->AddLine(p101, p111, accent_col, 1.5f);
            dl->AddLine(p001, p011, accent_col, 1.5f);

            // Малый триэдр осей в правом нижнем углу
            const ImVec2 gizmo(end.x - 46.0f, end.y - 42.0f);
            dl->AddLine(gizmo, ImVec2(gizmo.x + 24.0f, gizmo.y + 8.0f), IM_COL32(215, 84, 84, 255), 2.0f);
            dl->AddLine(gizmo, ImVec2(gizmo.x, gizmo.y - 24.0f), IM_COL32(94, 188, 108, 255), 2.0f);
            dl->AddLine(gizmo, ImVec2(gizmo.x - 22.0f, gizmo.y + 8.0f), IM_COL32(84, 146, 224, 255), 2.0f);
            dl->AddText(ImVec2(gizmo.x + 26.0f, gizmo.y + 2.0f), IM_COL32(215, 84, 84, 255), "X");
            dl->AddText(ImVec2(gizmo.x - 4.0f, gizmo.y - 38.0f), IM_COL32(94, 188, 108, 255), "Y");
            dl->AddText(ImVec2(gizmo.x - 32.0f, gizmo.y + 2.0f), IM_COL32(84, 146, 224, 255), "Z");

            dl->PopClipRect();

            // Угловой HUD телеметрии (верхний левый угол вьюпорта)
            const auto sel_w = static_cast<std::int64_t>(hi.x) - lo.x + 1;
            const auto sel_h = static_cast<std::int64_t>(hi.y) - lo.y + 1;
            const auto sel_l = static_cast<std::int64_t>(hi.z) - lo.z + 1;
            const std::int64_t sel_vol = sel_w * sel_h * sel_l;

            ImGui::SetCursorScreenPos(ImVec2(origin.x + 10.0f, origin.y + 10.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.12f, 0.86f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
            if (ImGui::BeginChild(
                    "##ViewportTelemetryHud",
                    ImVec2(0.0f, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                if (state.fonts.mono != nullptr) {
                    ImGui::PushFont(state.fonts.mono);
                }
                ImGui::Text("КУРСОР    : %d, %d, %d",
                            state.cursor_block.x,
                            state.cursor_block.y,
                            state.cursor_block.z);
                ImGui::Text("ВЫДЕЛЕНИЕ : %lld x %lld x %lld (%lld бл.)",
                            static_cast<long long>(sel_w),
                            static_cast<long long>(sel_h),
                            static_cast<long long>(sel_l),
                            static_cast<long long>(sel_vol));
                ImGui::Text("КАМЕРА    : %.1f бл/с | %s",
                            static_cast<double>(state.camera_speed),
                            editor_tool_label(state.editor_tool).data());
                if (state.session != nullptr) {
                    ImGui::Text("ИЗМЕРЕНИЕ : %s", state.session->dimension().id.c_str());
                } else {
                    ImGui::TextDisabled("ИЗМЕРЕНИЕ : не выбрано");
                }
                ImGui::Text("ASSET VFS : %zu файлов | JAR: %s",
                            state.vfs_indexed_files,
                            state.asset_profile.vanilla_client_jar.empty() ? "нет" : "OK");
                if (state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            // Индикатор фоновой задачи в верхней части вьюпорта
            std::string active_stage;
            {
                std::lock_guard lock(state.job.mutex);
                if (state.job.running) {
                    active_stage = state.job.stage;
                }
            }
            if (!active_stage.empty()) {
                ImGui::SetCursorScreenPos(ImVec2(origin.x + 10.0f, end.y - 36.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.12f, 0.15f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 4.0f));
                if (ImGui::BeginChild(
                        "##ViewportJobBanner",
                        ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                    ImGui::TextColored(colors.accent, "Выполняется: %s", active_stage.c_str());
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
            } else {
                ImGui::SetCursorScreenPos(ImVec2(origin.x + 10.0f, end.y - 24.0f));
                ImGui::TextDisabled(
                    "SDL_GPU (%s) | 3D-рендер вокселей подключается в модуле mmep-render (Шаг B)",
                    state.active_gpu_driver.c_str());
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void draw_bottom_status_bar(
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    float width,
    float height) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 3.0f));

    if (ImGui::Begin("##MMEP_BottomStatusBar", nullptr, flags)) {
        if (const StatusEntry* latest = state.latest_status(); latest != nullptr) {
            ImGui::TextColored(severity_color(colors, latest->severity), "%s", latest->text.c_str());
        } else {
            ImGui::TextDisabled("Готово");
        }

        char right_buf[96];
        if (state.session != nullptr) {
            const double cache_mb =
                static_cast<double>(state.session->cached_memory_bytes()) / (1024.0 * 1024.0);
            std::snprintf(
                right_buf,
                sizeof(right_buf),
                "Чанков:%zu | Кэш:%.1f МиБ",
                state.session->loaded_chunk_count(),
                cache_mb);
        } else {
            std::snprintf(right_buf, sizeof(right_buf), "Чанков:0 | Кэш:0.0 МиБ");
        }

        const ImGuiStyle& style = ImGui::GetStyle();
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        const float right_text_w = ImGui::CalcTextSize(right_buf).x + style.WindowPadding.x;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 12.0f, width - right_text_w));
        ImGui::TextDisabled("%s", right_buf);
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void draw_log_panel_if_open(AppState& state, const UiColors& colors) {
    if (!state.show_log_panel) {
        return;
    }
    if (ImGui::Begin("Журнал событий###LogPanel", &state.show_log_panel)) {
        if (ImGui::SmallButton("Очистить")) {
            state.status_log.clear();
        }
        ImGui::Separator();
        if (ImGui::BeginChild("##LogScrollRegion")) {
            for (const auto& entry : state.status_log) {
                ImGui::TextColored(severity_color(colors, entry.severity), "%s", entry.text.c_str());
            }
            if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void handle_global_shortcuts(SDL_Window* window, AppState& state) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) {
        return;
    }

    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            if (io.KeyShift) {
                state.perform_redo();
            } else {
                state.perform_undo();
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
            state.perform_redo();
        } else if (ImGui::IsKeyPressed(ImGuiKey_O, false)) {
            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
        } else if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            if (state.session != nullptr &&
                !state.session->is_read_only() &&
                state.session->dirty_chunk_count() > 0) {
                state.show_save_confirm_modal = true;
            }
        }
        return;
    }

    if (!io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_1, false)) {
            state.mode = WorkspaceMode::WorldAndMods;
        } else if (ImGui::IsKeyPressed(ImGuiKey_2, false)) {
            state.mode = WorkspaceMode::Editor3D;
        } else if (ImGui::IsKeyPressed(ImGuiKey_3, false)) {
            state.mode = WorkspaceMode::Export;
        }
    }
}

} // namespace

void open_native_dialog(SDL_Window* window, AppState& state, DialogAction action) {
    auto* ctx = new DialogCallbackContext{&state.dialog_queue, action};

    static const SDL_DialogFileFilter kJarFilters[] = {
        {"Minecraft / Mod JAR & ZIP", "jar;zip"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kJsonFilters[] = {
        {"Профиль MMEP (JSON)", "json"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kGlbFilters[] = {
        {"glTF 2.0 Binary", "glb"},
    };
    static const SDL_DialogFileFilter kObjFilters[] = {
        {"Wavefront OBJ", "obj"},
    };
    static const SDL_DialogFileFilter kSchemFilters[] = {
        {"Sponge Schematic v2", "schem"},
    };

    switch (action) {
        case DialogAction::OpenWorldFolder:
        case DialogAction::ScanInstanceFolder:
        case DialogAction::AddModsFolder:
        case DialogAction::AddResourcePackFolder:
            SDL_ShowOpenFolderDialog(on_sdl_dialog_completed, ctx, window, nullptr, false);
            break;

        case DialogAction::SelectVanillaJar:
        case DialogAction::AddModFile:
        case DialogAction::AddResourcePackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, false);
            break;

        case DialogAction::LoadProfileJson:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, nullptr, false);
            break;

        case DialogAction::SaveProfileJson:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, "mmep_profile.json");
            break;

        case DialogAction::ExportOutputFile:
            if (state.export_format == ExportFormat::Glb) {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kGlbFilters, 1, "mmep_export.glb");
            } else if (state.export_format == ExportFormat::Obj) {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kObjFilters, 1, "mmep_export.obj");
            } else {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kSchemFilters, 1, "mmep_export.schem");
            }
            break;

        case DialogAction::None:
            delete ctx;
            break;
    }
}

void process_pending_dialogs(AppState& state) {
    const auto events = state.dialog_queue.drain();
    for (const auto& ev : events) {
        if (ev.path.empty()) {
            continue;
        }
        switch (ev.action) {
            case DialogAction::OpenWorldFolder:
                state.open_world(ev.path);
                break;
            case DialogAction::ScanInstanceFolder:
                state.scan_and_add_instance(ev.path);
                break;
            case DialogAction::SelectVanillaJar:
                state.set_vanilla_jar(ev.path);
                break;
            case DialogAction::AddModFile:
                state.add_mod_source(ev.path);
                break;
            case DialogAction::AddModsFolder:
                state.add_mods_from_directory(ev.path);
                break;
            case DialogAction::AddResourcePackFile:
            case DialogAction::AddResourcePackFolder:
                state.add_resource_pack_source(ev.path);
                break;
            case DialogAction::SaveProfileJson:
                state.save_asset_profile(ev.path);
                break;
            case DialogAction::LoadProfileJson:
                state.load_asset_profile(ev.path);
                break;
            case DialogAction::ExportOutputFile:
                state.start_export_job(ev.path);
                break;
            case DialogAction::None:
                break;
        }
    }
}

bool draw_desktop_ui(SDL_Window* window, AppState& state) {
    bool keep_running = true;
    const UiColors colors = make_ui_colors(state.accent);

    handle_global_shortcuts(window, state);

    // 1. Классическое десктопное главное меню
    if (ImGui::BeginMainMenuBar()) {
        const bool busy = state.is_job_running();

        if (ImGui::BeginMenu("Файл")) {
            if (ImGui::MenuItem("Открыть папку мира...", "Ctrl+O", false, !busy)) {
                open_native_dialog(window, state, DialogAction::OpenWorldFolder);
            }
            if (ImGui::MenuItem("Сканировать папку инстанса...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
            }
            if (ImGui::MenuItem("Выбрать client.jar...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::SelectVanillaJar);
            }
            ImGui::Separator();

            const bool can_save =
                (state.session != nullptr && !state.session->is_read_only() &&
                 !busy && state.session->dirty_chunk_count() > 0);
            if (ImGui::MenuItem("Сохранить изменения мира", "Ctrl+S", false, can_save)) {
                state.show_save_confirm_modal = true;
            }
            if (ImGui::MenuItem("Закрыть мир", nullptr, false, state.session != nullptr && !busy)) {
                state.close_world();
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Сохранить профиль ассетов (JSON)...")) {
                open_native_dialog(window, state, DialogAction::SaveProfileJson);
            }
            if (ImGui::MenuItem("Загрузить профиль ассетов (JSON)...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::LoadProfileJson);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Выход", "Alt+F4")) {
                keep_running = false;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Правка")) {
            const bool can_undo = (state.session != nullptr && !busy && state.session->can_undo());
            const bool can_redo = (state.session != nullptr && !busy && state.session->can_redo());
            if (ImGui::MenuItem("Отменить", "Ctrl+Z", false, can_undo)) {
                state.perform_undo();
            }
            if (ImGui::MenuItem("Повторить", "Ctrl+Y", false, can_redo)) {
                state.perform_redo();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Вид")) {
            if (ImGui::BeginMenu("Цветовой акцент")) {
                constexpr AccentPreset kPresets[] = {
                    AccentPreset::AmberCopper,
                    AccentPreset::EmeraldTeal,
                    AccentPreset::SteelBlue,
                };
                for (const auto p : kPresets) {
                    const bool selected = (state.accent == p);
                    if (ImGui::MenuItem(accent_preset_name(p).data(), nullptr, selected)) {
                        state.accent = p;
                        apply_desktop_colors(p);
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Журнал событий", nullptr, &state.show_log_panel);
            ImGui::Separator();
            if (ImGui::MenuItem("Сбросить раскладку панелей")) {
                state.request_layout_reset = true;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Инструменты")) {
            if (ImGui::MenuItem("1. Мир и Моды", "1", state.mode == WorkspaceMode::WorldAndMods)) {
                state.mode = WorkspaceMode::WorldAndMods;
            }
            if (ImGui::MenuItem("2. 3D-Редактор", "2", state.mode == WorkspaceMode::Editor3D)) {
                state.mode = WorkspaceMode::Editor3D;
            }
            if (ImGui::MenuItem("3. Экспорт", "3", state.mode == WorkspaceMode::Export)) {
                state.mode = WorkspaceMode::Export;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Обновить локальные инстансы")) {
                state.refresh_local_instances();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Справка")) {
            if (ImGui::MenuItem("О программе MMEP")) {
                state.show_about_modal = true;
            }
            ImGui::EndMenu();
        }

        ImGui::EndMainMenuBar();
    }

    // 2. Расчёт геометрии главного рабочего поля (Header + DockSpace + StatusBar)
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float header_h = ImGui::GetFrameHeight() + 12.0f;
    const float status_h = ImGui::GetTextLineHeight() + 9.0f;
    const float dock_h = std::max(100.0f, viewport->WorkSize.y - header_h - status_h);

    draw_top_header_strip(
        window,
        state,
        colors,
        viewport->WorkPos,
        viewport->WorkSize.x,
        header_h);

    // 3. Основной DockSpace-хост с программным ImGuiDockBuilder
    const ImVec2 dock_pos(viewport->WorkPos.x, viewport->WorkPos.y + header_h);
    const ImVec2 dock_size(viewport->WorkSize.x, dock_h);

    ImGui::SetNextWindowPos(dock_pos);
    ImGui::SetNextWindowSize(dock_size);
    ImGui::SetNextWindowViewport(viewport->ID);

    const ImGuiWindowFlags host_flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##MMEP_DockHost", nullptr, host_flags);
    ImGui::PopStyleVar(3);

    const ImGuiID dockspace_id = ImGui::GetID("MMEP_MainDockSpace");
    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);

    if (state.request_layout_reset) {
        state.request_layout_reset = false;
        ImGui::DockBuilderRemoveNode(dockspace_id);
        ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspace_id, dock_size);

        ImGuiID dock_main = dockspace_id;
        ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.24f, nullptr, &dock_main);
        ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.34f, nullptr, &dock_main);

        ImGui::DockBuilderDockWindow("Мир и Ассеты###LeftDock", dock_left);
        ImGui::DockBuilderDockWindow("3D Вьюпорт###CenterViewport", dock_main);
        ImGui::DockBuilderDockWindow("Инструменты###RightDock", dock_right);
        ImGui::DockBuilderFinish(dockspace_id);
    }

    ImGui::End();

    // 4. Содержимое трёх рабочих панелей + опциональный журнал
    draw_left_world_and_assets_panel(window, state);
    draw_center_viewport(state, colors);
    draw_right_inspector_panel(window, state);
    draw_log_panel_if_open(state, colors);

    // 5. Нижняя строка состояния
    draw_bottom_status_bar(
        state,
        colors,
        ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + viewport->WorkSize.y - status_h),
        viewport->WorkSize.x,
        status_h);

    // 6. Модальное окно подтверждения сохранения мира (.mmep.bak)
    if (state.show_save_confirm_modal) {
        ImGui::OpenPopup("Подтверждение сохранения мира");
        state.show_save_confirm_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Подтверждение сохранения мира",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::size_t dirty = (state.session != nullptr) ? state.session->dirty_chunk_count() : 0;
        ImGui::Text("Будут перезаписаны измененные чанки: %zu", dirty);
        ImGui::TextDisabled("Для каждого затронутого .mca региона автоматически создается резервная копия .mmep.bak.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Сохранить изменения", ImVec2(175.0f, 0.0f))) {
            state.save_world_changes();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 7. Модальное окно "О программе"
    if (state.show_about_modal) {
        ImGui::OpenPopup("О программе MMEP");
        state.show_about_modal = false;
    }
    if (ImGui::BeginPopupModal("О программе MMEP", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("MMEP - 3D World Editor & Exporter (v0.0.1)");
        ImGui::TextDisabled("Лицензия: MPL-2.0 (Clean-Room C++20)");
        ImGui::TextDisabled("Графический бэкенд: SDL3 + SDL_GPU (%s)", state.active_gpu_driver.c_str());
        ImGui::Separator();
        ImGui::TextWrapped(
            "NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
        ImGui::Spacing();
        if (ImGui::Button("Закрыть", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    return keep_running;
}

} // namespace mmep::desktop
