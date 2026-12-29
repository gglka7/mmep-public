// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout.hpp"
#include "ui_layout_internal.hpp"

#include "ui_export_studio.hpp"
#include "ui_icons.hpp"
#include "ui_mods_manager.hpp"
#include "ui_panels.hpp"
#include "ui_theme.hpp"
#include "ui_viewport.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>

#include "mmep_version_gen.hpp"
#ifndef MMEP_GIT_COMMIT_HASH
#define MMEP_GIT_COMMIT_HASH "unknown"
#endif

namespace mmep::desktop {

namespace {

struct DialogCallbackContext {
    std::weak_ptr<DialogQueue> queue;
    DialogAction action = DialogAction::None;
};

void SDLCALL on_sdl_dialog_completed(void* userdata, const char* const* filelist, int filter) {
    (void)filter;
    std::unique_ptr<DialogCallbackContext> ctx(static_cast<DialogCallbackContext*>(userdata));
    if (ctx == nullptr) {
        return;
    }
    auto queue = ctx->queue.lock();
    if (!queue) {
        return;
    }
    if (filelist == nullptr || filelist[0] == nullptr) {
        queue->push_cancelled(ctx->action);
        return;
    }
    std::vector<std::filesystem::path> all;
    for (int i = 0; filelist[i] != nullptr; ++i) {
        all.push_back(mmep::io::path_from_utf8(filelist[i]));
    }
    if (all.size() > 1) {
        queue->push_many(ctx->action, std::move(all));
    } else if (!all.empty()) {
        queue->push(ctx->action, std::move(all.front()));
    }
}

int std_string_resize_cb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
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

void open_log_folder_in_os(AppState& state) {
    if (state.active_log_path.empty()) {
        state.log_status(StatusSeverity::Warning, "Файл логов не настроен.");
        return;
    }
    const std::filesystem::path dir = state.active_log_path.parent_path();
    if (!open_path_in_os(dir, nullptr)) {
        state.log_status(
            StatusSeverity::Info,
            "Папка логов: " + mmep::io::path_to_utf8(dir));
    }
}

void draw_compact_toggle(const char* label, bool& flag, const UiColors& colors) {
    if (flag) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_subpanel);
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_primary);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
    }
    if (ImGui::Button(label)) {
        flag = !flag;
    }
    ImGui::PopStyleColor(2);
}

// =============================================================================
// Полоса вкладок карт в стиле AutoCAD: [ Старт ] | Карта 1 * x | Карта 2 x | +
// =============================================================================
void draw_autocad_document_tab_bar(
    SDL_Window* window,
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

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_chrome);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 3.0f));

    if (ImGui::Begin("##MMEP_DocumentTabBar", nullptr, flags)) {
        const bool busy = state.is_job_running();
        const bool non_stream_busy = busy && !state.is_streaming_3d_running();

        // 1. Вкладка «Старт» (закреплена слева, как Start Tab в AutoCAD / Home в Photoshop)
        {
            const bool start_active = (state.active_doc_idx < 0);
            if (draw_icon_small_button(UiIcon::Home, "Старт##DocTabStart", colors, start_active)) {
                state.activate_doc_tab(-1);
            }
            if (start_active) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                const ImVec2 r1 = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddLine(
                    ImVec2(r0.x + 2.0f, r0.y),
                    ImVec2(r1.x - 2.0f, r0.y),
                    ImGui::ColorConvertFloat4ToU32(colors.accent),
                    2.0f);
            }
        }

        // 2. Вкладки открытых карт / миров (с аккуратной UTF-8 обрезкой длинных названий и кнопкой закрытия ×)
        auto truncate_utf8 = [](std::string_view s, std::size_t max_chars) -> std::string {
            std::size_t chars = 0;
            std::size_t i = 0;
            while (i < s.size()) {
                const unsigned char c = static_cast<unsigned char>(s[i]);
                std::size_t len = 1;
                if ((c & 0xE0U) == 0xC0U) len = 2;
                else if ((c & 0xF0U) == 0xE0U) len = 3;
                else if ((c & 0xF8U) == 0xF0U) len = 4;
                if (i + len > s.size()) break;
                if (chars + 1 > max_chars) {
                    return std::string(s.substr(0, i)) + "...";
                }
                i += len;
                ++chars;
            }
            return std::string(s);
        };

        int tab_to_activate = -2;
        int tab_to_close = -1;

        for (int i = 0; i < static_cast<int>(state.open_docs.size()); ++i) {
            const auto& doc = *state.open_docs[static_cast<std::size_t>(i)];
            const bool is_active = (i == state.active_doc_idx);
            const auto* sess = is_active ? state.session.get() : doc.session.get();
            const std::size_t dirty = (sess != nullptr) ? sess->dirty_chunk_count() : 0;
            const bool sess_mod = state.doc_has_unsaved_session(i);
            const bool is_ro = (sess != nullptr) ? sess->is_read_only() : doc.read_only;

            std::string label = truncate_utf8(doc.display_name, 18);
            if (dirty > 0 || sess_mod) {
                label += " *";
            } else if (is_ro) {
                label += " [RO]";
            }
            label += "##DocTab_" + std::to_string(doc.id);

            ImGui::SameLine(0.0f, 3.0f);
            ImGui::PushID(static_cast<int>(doc.id));

            if (is_active) {
                ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_panel);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_panel);
                ImGui::PushStyleColor(ImGuiCol_Text, colors.text_primary);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_header);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_subpanel);
                ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
            }
            if (ImGui::Button(label.c_str())) {
                tab_to_activate = i;
            }
            if (is_active) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                const ImVec2 r1 = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddLine(
                    ImVec2(r0.x + 2.0f, r0.y),
                    ImVec2(r1.x - 2.0f, r0.y),
                    ImGui::ColorConvertFloat4ToU32(colors.accent),
                    2.0f);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s\n%s%s",
                                  doc.display_name.c_str(),
                                  mmep::io::path_to_utf8(doc.world_dir).c_str(),
                                  dirty > 0 ? "\nЕсть несохранённые правки" : "");
            }
            ImGui::SameLine(0.0f, 1.0f);
            ImGui::BeginDisabled(non_stream_busy);
            if (ImGui::SmallButton("x##CloseDocTab")) {
                tab_to_close = i;
            }
            ImGui::EndDisabled();
            ImGui::PopStyleColor(3);
            ImGui::PopID();
        }

        // Кнопка «+» для открытия ещё одной карты в новой вкладке
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::BeginDisabled(non_stream_busy);
        if (ImGui::Button("+##NewWorldTab")) {
            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Открыть мир в новой вкладке (Ctrl+O)");
        }
        ImGui::EndDisabled();

        if (tab_to_close >= 0) {
            state.request_close_doc_tab(tab_to_close);
        } else if (tab_to_activate >= 0) {
            state.activate_doc_tab(tab_to_activate);
        }

        // 3. Правая часть полосы: измерение (с авто-шириной без обрезки Overworld!), Отмена/Повтор/Сохранить, панели и Настройки
        const bool has_active_world = (state.active_doc_idx >= 0 && state.session != nullptr);
        const std::size_t undo_cnt = has_active_world ? state.session->undo_count() : 0;
        const std::size_t redo_cnt = has_active_world ? state.session->redo_count() : 0;
        const std::size_t dirty_cnt = has_active_world ? state.session->dirty_chunk_count() : 0;

        // Вкладки режимов работы в стиле Blender (Обзор | Редактирование | Ресурсы | Экспорт)
        if (has_active_world) {
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::TextDisabled("|");
            struct WsBtn { StudioWorkspace ws; const char* lbl; };
            static constexpr WsBtn kWsBtns[] = {
                {StudioWorkspace::Overview,  "Обзор##WsOv"},
                {StudioWorkspace::Editing,   "Редактирование##WsEd"},
                {StudioWorkspace::Resources, "Ресурсы##WsRes"},
                {StudioWorkspace::Export,    "Экспорт##WsExp"},
            };
            for (const auto& wb : kWsBtns) {
                ImGui::SameLine(0.0f, 3.0f);
                const bool act = (state.active_workspace == wb.ws);
                if (act) {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_header);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_subpanel);
                    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                }
                if (ImGui::SmallButton(wb.lbl)) {
                    state.set_studio_workspace(wb.ws);
                }
                ImGui::PopStyleColor(3);
            }
        }

        const char* active_short_dim = "";
        float dim_combo_w = 0.0f;
        if (has_active_world && !state.dimensions.empty()) {
            const std::string& cur_dim =
                state.dimensions[static_cast<std::size_t>(state.selected_dimension_idx)].id;
            active_short_dim = cur_dim.c_str();
            if (cur_dim == "minecraft:overworld") active_short_dim = "Overworld";
            else if (cur_dim == "minecraft:the_nether") active_short_dim = "Nether";
            else if (cur_dim == "minecraft:the_end") active_short_dim = "The End";
            dim_combo_w = std::clamp(ImGui::CalcTextSize(active_short_dim).x + 42.0f, 120.0f, 190.0f);
        }

        const ImGuiStyle& style = ImGui::GetStyle();
        float right_w = 104.0f + 62.0f + style.WindowPadding.x + 16.0f; // Настройки + Лог
        if (has_active_world) {
            right_w += dim_combo_w + 8.0f; // Combo измерения (авто-ширина, не обрезается!)
            right_w += 225.0f;             // Отмена / Повтор / Сохранить
            if (state.active_workspace == StudioWorkspace::Overview ||
                state.active_workspace == StudioWorkspace::Editing) {
                right_w += 150.0f;         // Проект / Свойства
            }
        } else {
            right_w += 116.0f;             // Кнопка Моды на стартовом экране
        }

        const float target_x = std::max(ImGui::GetCursorPosX() + 12.0f, width - right_w);
        ImGui::SameLine();
        ImGui::SetCursorPosX(target_x);

        if (!has_active_world) {
            char mods_bar_lbl[40];
            std::snprintf(
                mods_bar_lbl,
                sizeof(mods_bar_lbl),
                "Моды (%zu)##BarMods",
                state.asset_profile.mods.size() + state.local_mods.size());
            if (draw_icon_small_button(UiIcon::ModPuzzle, mods_bar_lbl, colors, false,
                                       ImGui::ColorConvertFloat4ToU32(colors.accent))) {
                state.mods_manager_tab = 0;
                state.show_mods_manager_modal = true;
            }
            ImGui::SameLine(0.0f, 6.0f);
        }

        if (has_active_world) {
            if (!state.dimensions.empty()) {
                ImGui::BeginDisabled(non_stream_busy);
                ImGui::SetNextItemWidth(dim_combo_w);
                if (ImGui::BeginCombo("##DocBarDimCombo", active_short_dim)) {
                    for (int di = 0; di < static_cast<int>(state.dimensions.size()); ++di) {
                        const bool sel = (di == state.selected_dimension_idx);
                        if (ImGui::Selectable(
                                state.dimensions[static_cast<std::size_t>(di)].id.c_str(), sel)) {
                            state.switch_dimension(di);
                        }
                        if (sel) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                ImGui::SameLine(0.0f, 6.0f);
            }

            const bool can_undo = (!busy && state.session->can_undo());
            const bool can_redo = (!busy && state.session->can_redo());
            char undo_lbl[32];
            char redo_lbl[32];
            std::snprintf(undo_lbl, sizeof(undo_lbl), "%zu##TbUndo", undo_cnt);
            std::snprintf(redo_lbl, sizeof(redo_lbl), "%zu##TbRedo", redo_cnt);

            ImGui::BeginDisabled(!can_undo);
            if (draw_icon_small_button(UiIcon::Undo, undo_lbl, colors)) {
                state.perform_undo();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Отменить (Ctrl+Z)");
            }
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 3.0f);
            ImGui::BeginDisabled(!can_redo);
            if (draw_icon_small_button(UiIcon::Redo, redo_lbl, colors)) {
                state.perform_redo();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Повторить (Ctrl+Y)");
            }
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 4.0f);
            const bool can_save = (!state.session->is_read_only() && !busy && dirty_cnt > 0);
            ImGui::BeginDisabled(!can_save);
            if (draw_icon_small_button(UiIcon::Save, "Сохранить##TbSave", colors, can_save)) {
                state.show_save_confirm_modal = true;
            }
            ImGui::EndDisabled();

            if (state.active_workspace == StudioWorkspace::Overview ||
                state.active_workspace == StudioWorkspace::Editing) {
                ImGui::SameLine(0.0f, 8.0f);
                draw_compact_toggle("Проект", state.show_left_panel, colors);
                ImGui::SameLine(0.0f, 2.0f);
                draw_compact_toggle("Свойства", state.show_right_panel, colors);
                ImGui::SameLine(0.0f, 4.0f);
            } else {
                ImGui::SameLine(0.0f, 6.0f);
            }
        }

        if (draw_icon_small_button(UiIcon::SettingsGear, "Настр.##BarPrefs", colors)) {
            state.show_preferences_modal = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Настройки программы (Ctrl+,)");
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (draw_icon_small_button(UiIcon::LogTerminal, "Лог##BarLog", colors, state.show_log_panel)) {
            state.show_log_panel = !state.show_log_panel;
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// =============================================================================
// Нижняя строка состояния в стиле Blender
// =============================================================================
void draw_bottom_status_bar(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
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

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_chrome);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 3.0f));

    if (ImGui::Begin("##MMEP_BottomStatusBar", nullptr, flags)) {
        const auto st = renderer.scene_stats();
        const double vram_mb = static_cast<double>(st.gpu_geometry_bytes) / (1024.0 * 1024.0);
        const double cache_mb = (state.session != nullptr)
            ? (static_cast<double>(state.session->cached_memory_bytes()) / (1024.0 * 1024.0))
            : 0.0;
        const double rss_mb = static_cast<double>(state.cached_rss_bytes) / (1024.0 * 1024.0);
        const double ssd_mb = static_cast<double>(mmep::io::session_bytes_written()) / (1024.0 * 1024.0);
        const std::size_t dirty_cnt =
            (state.session != nullptr && !state.session->is_read_only())
                ? state.session->dirty_chunk_count()
                : 0;

        char ssd_part[48] = {};
        if (state.settings.show_ssd_write_indicator) {
            std::snprintf(ssd_part, sizeof(ssd_part), " | SSD:%.1f МиБ", ssd_mb);
        }

        char right_buf[260];
        if (!state.last_autosave_label.empty()) {
            std::snprintf(
                right_buf,
                sizeof(right_buf),
                "Автосохр %s | 3D:%zu ч. | VRAM:%.0f МиБ | Кэш:%.0f МиБ | RAM:%.0f МиБ%s",
                state.last_autosave_label.c_str(),
                st.chunk_count,
                vram_mb,
                cache_mb,
                rss_mb,
                ssd_part);
        } else {
            std::snprintf(
                right_buf,
                sizeof(right_buf),
                "3D:%zu ч. | VRAM:%.0f МиБ | Кэш:%.0f МиБ | RAM:%.0f МиБ%s",
                st.chunk_count,
                vram_mb,
                cache_mb,
                rss_mb,
                ssd_part);
        }

        char dirty_badge[48] = {};
        float dirty_badge_w = 0.0f;
        if (dirty_cnt > 0) {
            std::snprintf(dirty_badge, sizeof(dirty_badge), "Не сохр.: %zu ч.", dirty_cnt);
            dirty_badge_w = ImGui::CalcTextSize(dirty_badge).x + 22.0f;
        }

        const ImGuiStyle& style = ImGui::GetStyle();
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        const float right_text_w = ImGui::CalcTextSize(right_buf).x + style.WindowPadding.x;
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }

        const float right_total_w = right_text_w + (dirty_badge_w > 0.0f ? (dirty_badge_w + 10.0f) : 0.0f);
        const float right_start_x = std::max(140.0f, width - right_total_w);

        // Левый текст статуса обрезаем строго до правой телеметрии, чтобы исключить наложение
        const ImVec2 win_pos = ImGui::GetWindowPos();
        ImGui::PushClipRect(
            ImVec2(win_pos.x, win_pos.y),
            ImVec2(win_pos.x + std::max(80.0f, right_start_x - 10.0f), win_pos.y + height),
            true);
        if (const StatusEntry* latest = state.latest_status(); latest != nullptr) {
            ImGui::TextColored(severity_color(colors, latest->severity), "%s", latest->text.c_str());
            if (ImGui::IsItemClicked()) {
                state.show_log_panel = !state.show_log_panel;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s\n(Клик — открыть журнал событий)", latest->text.c_str());
            }
        } else {
            ImGui::TextDisabled("Готово");
        }
        ImGui::PopClipRect();

        ImGui::SameLine();
        ImGui::SetCursorPosX(right_start_x);

        if (dirty_cnt > 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.30f, 0.10f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.55f, 0.39f, 0.14f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
            if (ImGui::SmallButton(dirty_badge)) {
                state.show_save_confirm_modal = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Кликните, чтобы сохранить %zu изменённых чанков (Ctrl+S)", dirty_cnt);
            }
            ImGui::PopStyleColor(3);
            ImGui::SameLine(0.0f, 10.0f);
        }

        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        ImGui::TextDisabled("%s", right_buf);
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// =============================================================================
// Браузер версий автосохранения в стиле Blender (Файл → Восстановить → Автосохранение...)
// =============================================================================
void draw_recovery_browser_modal(AppState& state, const UiColors& colors) {
    if (state.show_recovery_browser_modal) {
        state.refresh_recovery_versions();
        ImGui::OpenPopup("Восстановить автосохранение");
        state.show_recovery_browser_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(580.0f, 340.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::BeginPopupModal("Восстановить автосохранение", nullptr, ImGuiWindowFlags_NoCollapse)) {
        return;
    }

    ImGui::TextDisabled("Выберите снимок для восстановления (оригинальные .mca не изменяются до Ctrl+S):");
    ImGui::Spacing();

    if (state.recovery_versions.empty()) {
        ImGui::TextDisabled("Для текущей карты и измерения нет сохранённых авто-снимков.");
    } else {
        std::filesystem::path to_restore;
        std::filesystem::path to_delete;

        if (ImGui::BeginTable(
                "##RecoveryTable",
                4,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                    ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, ImGui::GetContentRegionAvail().y - 42.0f))) {
            ImGui::TableSetupColumn("Дата и время", ImGuiTableColumnFlags_WidthFixed, 145.0f);
            ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthStretch, 1.2f);
            ImGui::TableSetupColumn("Чанков", ImGuiTableColumnFlags_WidthFixed, 68.0f);
            ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthFixed, 150.0f);
            ImGui::TableHeadersRow();

            for (std::size_t i = 0; i < state.recovery_versions.size(); ++i) {
                const auto& ver = state.recovery_versions[i];
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(i));

                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(format_unix_datetime_local(ver.info.saved_at_unix).c_str());

                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("%s", ver.kind_label.c_str());

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%zu", ver.info.chunks.size());

                ImGui::TableSetColumnIndex(3);
                ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 1.0f));
                if (ImGui::SmallButton("Восстановить")) {
                    to_restore = ver.dir;
                }
                ImGui::PopStyleColor(2);
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Удалить")) {
                    to_delete = ver.dir;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (!to_restore.empty()) {
            state.restore_autosave_from_dir(to_restore);
            ImGui::CloseCurrentPopup();
        } else if (!to_delete.empty()) {
            mmep::world::clear_autosave_snapshot(to_delete);
            state.refresh_recovery_versions();
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Обновить список")) {
        state.refresh_recovery_versions();
    }
    ImGui::SameLine();
    if (ImGui::Button("Закрыть", ImVec2(100.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void draw_log_panel_if_open(AppState& state, const UiColors& colors) {
    if (!state.show_log_panel) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(760.0f, 300.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Журнал событий и Логи###LogPanel", &state.show_log_panel)) {
        if (ImGui::SmallButton("Очистить")) {
            state.status_log.clear();
        }
        if (!state.active_log_path.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Открыть папку логов")) {
                open_log_folder_in_os(state);
            }
            ImGui::SameLine();
            if (draw_icon_small_button(UiIcon::ExportOut, "Собрать баг-репорт (.zip)##LogBugZip", colors)) {
                state.generate_bug_report_zip();
            }
            ImGui::SameLine();
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::TextDisabled("%s", mmep::io::path_to_utf8(state.active_log_path).c_str());
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }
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
    // Never fire global shortcuts while typing, rebinding a key, or when any modal/popup is open!
    if (io.WantTextInput ||
        state.rebinding_key_action >= 0 ||
        state.show_preferences_modal ||
        state.show_mods_manager_modal ||
        state.show_save_confirm_modal ||
        state.show_obj_tex_conflict_modal ||
        state.show_unsaved_close_tab_modal ||
        state.show_unsaved_exit_modal ||
        state.show_command_bar ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        return;
    }

    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Comma, false)) {
            state.show_preferences_modal = true;
        } else if (ImGui::IsKeyPressed(ImGuiKey_M, false)) {
            state.show_mods_manager_modal = true;
        } else if (ImGui::IsKeyPressed(ImGuiKey_W, false) && state.active_doc_idx >= 0) {
            state.request_close_doc_tab(state.active_doc_idx);
        } else if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            if (io.KeyShift) {
                state.perform_redo();
            } else {
                state.perform_undo();
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
            state.perform_redo();
        } else if (ImGui::IsKeyPressed(ImGuiKey_C, false) && state.active_doc_idx >= 0) {
            state.copy_selection_to_clipboard();
        } else if (ImGui::IsKeyPressed(ImGuiKey_X, false) && state.active_doc_idx >= 0) {
            state.cut_selection_to_clipboard();
        } else if (ImGui::IsKeyPressed(ImGuiKey_V, false) && state.active_doc_idx >= 0) {
            if (state.clipboard.has_value() && !state.clipboard->empty()) {
                state.editor_tool = EditorTool::PasteStamp;
                if (state.viewport_mode == ViewportMode::Map2D) {
                    state.set_viewport_mode(ViewportMode::Perspective3D);
                }
                state.log_status(
                    StatusSeverity::Info,
                    "Активен инструмент «Штамп вставки» (ЛКМ в 3D — вставить, R — поворот 90°).");
            } else {
                state.log_status(
                    StatusSeverity::Warning,
                    "Буфер обмена пуст. Сначала выделите область и нажмите Ctrl+C или загрузите .schem.");
            }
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

    if (!io.KeyAlt && !io.KeyShift && state.active_doc_idx >= 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) &&
            (state.is_streaming_3d_running() || state.is_bulk_edit_running())) {
            state.cancel_background_job();
        } else if (ImGui::IsKeyPressed(ImGuiKey_1, false)) {
            state.set_viewport_mode(ViewportMode::Map2D);
        } else if (ImGui::IsKeyPressed(ImGuiKey_2, false)) {
            state.set_viewport_mode(ViewportMode::Perspective3D);
        } else if (ImGui::IsKeyPressed(ImGuiKey_3, false)) {
            state.set_viewport_mode(ViewportMode::IsometricIndev);
        }
    }
}

} // namespace

bool input_text_std(const char* label, std::string& str, ImGuiInputTextFlags flags) {
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(
        label,
        str.data(),
        str.capacity() + 1,
        flags,
        std_string_resize_cb,
        &str);
}

std::string format_unix_datetime_local(std::int64_t unix_sec) {
    if (unix_sec <= 0) {
        return "--";
    }
    const std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_val{};
#ifdef _WIN32
    if (localtime_s(&tm_val, &tt) != 0) {
        return "--";
    }
#else
    if (localtime_r(&tt, &tm_val) == nullptr) {
        return "--";
    }
#endif
    char buf[48];
    std::snprintf(
        buf,
        sizeof(buf),
        "%04d-%02d-%02d %02d:%02d:%02d",
        tm_val.tm_year + 1900,
        tm_val.tm_mon + 1,
        tm_val.tm_mday,
        tm_val.tm_hour,
        tm_val.tm_min,
        tm_val.tm_sec);
    return buf;
}

void open_native_dialog(SDL_Window* window, AppState& state, DialogAction action) {
    auto* ctx = new DialogCallbackContext{state.dialog_queue, action};

    static const SDL_DialogFileFilter kJarFilters[] = {
        {"Minecraft / Mod JAR & ZIP", "jar;zip"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kJsonFilters[] = {
        {"Профиль MMEP (JSON)", "json"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kLuaFilters[] = {
        {"Плагин MMEP (Lua 5.4)", "lua"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kMarkdownFilters[] = {
        {"Markdown документация (.md)", "md"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kGlbFilters[] = {
        {"glTF 2.0 Binary", "glb"},
    };
    static const SDL_DialogFileFilter kObjFilters[] = {
        {"Wavefront OBJ", "obj"},
    };
    static const SDL_DialogFileFilter kSchemFilters[] = {
        {"Sponge Schematic (.schem)", "schem"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kStructureImportFilters[] = {
        {"Схематики и структуры (.schem, .litematic, .nbt)", "schem;litematic;nbt"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kPngFilters[] = {
        {"PNG Image (HD Render)", "png"},
    };
    static const SDL_DialogFileFilter kMrpackFilters[] = {
        {"Modrinth Modpack (.mrpack)", "mrpack"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kMmepFilters[] = {
        {"Проект MMEP (.mmep)", "mmep"},
        {"Все файлы", "*"},
    };

    auto resolve_default_save_path = [&](const char* filename) -> std::string {
        std::error_code ec;
        std::filesystem::path base_dir;
        if (!state.last_export_path.empty() && state.last_export_path.has_parent_path() &&
            std::filesystem::is_directory(state.last_export_path.parent_path(), ec) && !ec) {
            base_dir = state.last_export_path.parent_path();
        } else if (action == DialogAction::ExportIndevPng) {
            if (const char* pics = SDL_GetUserFolder(SDL_FOLDER_PICTURES); pics != nullptr && pics[0] != '\0') {
                base_dir = mmep::io::path_from_utf8(pics);
            }
        } else if (action == DialogAction::ExportOutputFile ||
                   action == DialogAction::SaveEmbeddedLuaSkillDoc ||
                   action == DialogAction::SaveEmbeddedModdingApiDoc) {
            // Never silently default 3D exports into the user's Minecraft saves/world folder:
            // prefer Desktop -> Documents -> Home so exported .obj/.glb files are always easy to find!
            if (const char* desk = SDL_GetUserFolder(SDL_FOLDER_DESKTOP); desk != nullptr && desk[0] != '\0') {
                base_dir = mmep::io::path_from_utf8(desk);
            }
        }
        if (base_dir.empty() &&
            action != DialogAction::ExportOutputFile &&
            !state.current_world_dir.empty() && state.current_world_dir.has_parent_path() &&
            std::filesystem::is_directory(state.current_world_dir.parent_path(), ec) && !ec) {
            base_dir = state.current_world_dir.parent_path();
        }
        if (base_dir.empty()) {
            if (const char* docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS); docs != nullptr && docs[0] != '\0') {
                base_dir = mmep::io::path_from_utf8(docs);
            }
        }
        if (base_dir.empty()) {
            const std::string home = mmep::io::get_env_utf8("HOME");
            if (!home.empty()) {
                base_dir = mmep::io::path_from_utf8(home);
            }
        }
        if (base_dir.empty()) {
            base_dir = std::filesystem::current_path(ec);
        }
        return mmep::io::path_to_utf8(base_dir / filename);
    };

    switch (action) {
        case DialogAction::OpenWorldFolder:
        case DialogAction::ScanInstanceFolder:
        case DialogAction::AddModsFolder:
        case DialogAction::AddResourcePackFolder:
        case DialogAction::SaveWorldCopyFolder:
        case DialogAction::AddLocalModsFolder:
        case DialogAction::AddLocalResourcePackFolder:
            SDL_ShowOpenFolderDialog(on_sdl_dialog_completed, ctx, window, nullptr, false);
            break;

        case DialogAction::AddModFile:
        case DialogAction::AddLocalModFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, true);
            break;

        case DialogAction::SelectVanillaJar:
        case DialogAction::SelectSessionVanillaJar:
        case DialogAction::AddResourcePackFile:
        case DialogAction::AddLocalResourcePackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, false);
            break;

        case DialogAction::LoadProfileJson:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, nullptr, false);
            break;

        case DialogAction::SaveProfileJson: {
            const std::string p = resolve_default_save_path("mmep_profile.json");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, p.c_str());
            break;
        }

        case DialogAction::ExportSettingsJson: {
            const std::string p = resolve_default_save_path("mmep_settings.json");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, p.c_str());
            break;
        }

        case DialogAction::ImportSettingsJson:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, nullptr, false);
            break;

        case DialogAction::SaveAdapterTemplateJson: {
            {
                std::lock_guard lock(state.job.mutex);
                if (state.job.has_mesh_stats) {
                    state.pending_adapter_template_missing = state.job.last_mesh_stats.missing_block_counts;
                } else {
                    state.pending_adapter_template_missing = std::map<std::string, std::size_t>{};
                }
            }
            std::string p;
            const auto adir = state.user_adapters_dir();
            if (!adir.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(adir, ec);
                p = mmep::io::path_to_utf8(adir / "mmep_adapter.json");
            } else {
                p = resolve_default_save_path("mmep_adapter.json");
            }
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, p.c_str());
            break;
        }

        case DialogAction::AddLuaPluginFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kLuaFilters, 2, nullptr, true);
            break;

        case DialogAction::SaveLuaPluginTemplate: {
            std::string p;
            const auto pdir = state.user_plugins_dir();
            if (!pdir.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(pdir, ec);
                p = mmep::io::path_to_utf8(pdir / "custom_mod_plugin.lua");
            } else {
                p = resolve_default_save_path("custom_mod_plugin.lua");
            }
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kLuaFilters, 2, p.c_str());
            break;
        }

        case DialogAction::SaveEmbeddedLuaSkillDoc: {
            const std::string p = resolve_default_save_path("MMEP_LUA_SKILL.md");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kMarkdownFilters, 2, p.c_str());
            break;
        }

        case DialogAction::SaveEmbeddedModdingApiDoc: {
            const std::string p = resolve_default_save_path("MODDING_API.md");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kMarkdownFilters, 2, p.c_str());
            break;
        }

        case DialogAction::SaveMmepProjectFile: {
            const std::string p = resolve_default_save_path("world.mmep");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kMmepFilters, 2, p.c_str());
            break;
        }

        case DialogAction::LoadMmepProjectFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kMmepFilters, 2, nullptr, false);
            break;

        case DialogAction::ExportOutputFile:
            if (state.export_format == ExportFormat::Glb) {
                const std::string p = resolve_default_save_path("mmep_export.glb");
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kGlbFilters, 1, p.c_str());
            } else if (state.export_format == ExportFormat::Obj) {
                const std::string p = resolve_default_save_path("mmep_export.obj");
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kObjFilters, 1, p.c_str());
            } else {
                const std::string p = resolve_default_save_path("mmep_export.schem");
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kSchemFilters, 1, p.c_str());
            }
            break;

        case DialogAction::ExportIndevPng: {
            const std::string p = resolve_default_save_path("mmep_indev_hd.png");
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kPngFilters, 1, p.c_str());
            break;
        }

        case DialogAction::ImportMrpackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kMrpackFilters, 2, nullptr, false);
            break;

        case DialogAction::ImportSchemFile:
        case DialogAction::OpenStructureAsWorld:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kStructureImportFilters, 2, nullptr, false);
            break;

        case DialogAction::None:
            delete ctx;
            break;
    }
}

void process_pending_dialogs(AppState& state) {
    if (!state.dialog_queue) {
        return;
    }
    const auto events = state.dialog_queue->drain();
    for (const auto& ev : events) {
        if (ev.cancelled) {
            if (ev.action == DialogAction::SaveWorldCopyFolder) {
                state.close_tab_after_copy_save = false;
                state.exit_after_copy_save = false;
                state.pending_close_doc_idx = -1;
                state.pending_close_doc_id = 0;
            } else if (ev.action == DialogAction::SaveMmepProjectFile) {
                state.close_tab_after_mmep_save = false;
                state.exit_after_mmep_save = false;
                state.pending_close_doc_idx = -1;
                state.pending_close_doc_id = 0;
            } else if (ev.action == DialogAction::SaveAdapterTemplateJson) {
                state.pending_adapter_template_missing.reset();
            }
            continue;
        }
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
                state.set_vanilla_jar(ev.path, true);
                break;
            case DialogAction::SelectSessionVanillaJar:
                state.set_session_vanilla_jar(ev.path);
                break;
            case DialogAction::AddModFile:
                if (!ev.paths.empty()) {
                    state.add_mod_sources_batch(ev.paths);
                } else {
                    state.add_mod_source(ev.path);
                }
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
            case DialogAction::SaveAdapterTemplateJson:
                state.save_missing_blocks_adapter_template(ev.path);
                break;
            case DialogAction::AddLuaPluginFile:
                if (!ev.paths.empty()) {
                    state.import_lua_plugin_files(ev.paths);
                } else {
                    state.import_lua_plugin_files({ev.path});
                }
                break;
            case DialogAction::SaveLuaPluginTemplate:
                state.save_starter_lua_plugin_template(ev.path);
                break;
            case DialogAction::SaveEmbeddedLuaSkillDoc:
                state.save_embedded_doc(true, ev.path);
                break;
            case DialogAction::SaveEmbeddedModdingApiDoc:
                state.save_embedded_doc(false, ev.path);
                break;
            case DialogAction::LoadProfileJson:
                state.load_asset_profile(ev.path);
                break;
            case DialogAction::ExportOutputFile:
                state.request_export_to_path(ev.path);
                break;
            case DialogAction::ExportIndevPng:
                state.hd_screenshot.pending_output_path = ev.path;
                if (!state.has_loaded_3d_scene && state.session != nullptr && !state.is_job_running()) {
                    state.start_viewport_mesh_job();
                }
                break;
            case DialogAction::ImportMrpackFile:
                state.start_mrpack_install_and_mount(ev.path);
                break;
            case DialogAction::ImportSchemFile:
                state.import_schem_to_clipboard(ev.path);
                break;
            case DialogAction::OpenStructureAsWorld:
                state.open_structure_as_workspace(ev.path);
                break;
            case DialogAction::SaveWorldCopyFolder:
                state.save_world_as_copy(ev.path);
                break;
            case DialogAction::SaveMmepProjectFile:
                state.save_mmep_project(ev.path);
                break;
            case DialogAction::LoadMmepProjectFile:
                state.load_mmep_project(ev.path);
                break;
            case DialogAction::AddLocalModFile:
                if (!ev.paths.empty()) {
                    state.add_local_mod_sources_batch(ev.paths);
                } else {
                    state.add_local_mod_source(ev.path);
                }
                break;
            case DialogAction::AddLocalModsFolder:
                state.add_local_mods_from_directory(ev.path);
                break;
            case DialogAction::AddLocalResourcePackFile:
            case DialogAction::AddLocalResourcePackFolder:
                if (!ev.paths.empty()) {
                    state.add_local_resource_pack_sources_batch(ev.paths);
                } else {
                    state.add_local_resource_pack_source(ev.path);
                }
                break;
            case DialogAction::ExportSettingsJson:
                state.export_settings_file(ev.path);
                break;
            case DialogAction::ImportSettingsJson:
                state.import_settings_file(ev.path);
                break;
            case DialogAction::None:
                break;
        }
    }
}

bool draw_desktop_ui(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    float dt_seconds) {
    bool keep_running = true;
    const UiColors colors = make_ui_colors(state.theme, state.accent);

    handle_global_shortcuts(window, state);

    // 1. Классическое десктопное главное меню (в стиле Blender)
    if (ImGui::BeginMainMenuBar()) {
        const bool busy = state.is_job_running();
        const bool non_stream_busy = busy && !state.is_streaming_3d_running();

        if (ImGui::BeginMenu("Файл")) {
            if (ImGui::MenuItem("Открыть папку мира...", "Ctrl+O", false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::OpenWorldFolder);
            }
            if (ImGui::MenuItem("Открыть структуру (.litematic / .schem / .nbt)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::OpenStructureAsWorld);
            }
            if (ImGui::MenuItem("Стартовый экран", nullptr, state.active_doc_idx < 0)) {
                state.activate_doc_tab(-1);
            }
            if (ImGui::MenuItem("Сканировать папку инстанса...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
            }
            if (ImGui::MenuItem("Менеджер модов и ресурсов...", "Ctrl+M", false, !non_stream_busy)) {
                state.show_mods_manager_modal = true;
            }
            if (ImGui::MenuItem("Выбрать client.jar...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::SelectVanillaJar);
            }
            if (ImGui::MenuItem("Скачать client.jar (Mojang)...", nullptr, false, !non_stream_busy)) {
                state.open_mojang_downloader();
            }
            ImGui::Separator();

            const bool can_save =
                (state.session != nullptr && !state.session->is_read_only() &&
                 !busy && state.session->dirty_chunk_count() > 0);
            if (ImGui::MenuItem("Сохранить изменения мира...", "Ctrl+S", false, can_save)) {
                state.show_save_confirm_modal = true;
            }
            if (ImGui::MenuItem("Сохранить как копию мира...", nullptr, false, state.session != nullptr && !busy)) {
                open_native_dialog(window, state, DialogAction::SaveWorldCopyFolder);
            }
            if (ImGui::MenuItem("Сохранить метаданные проекта (.mmep)...", nullptr, false, state.session != nullptr && !busy)) {
                open_native_dialog(window, state, DialogAction::SaveMmepProjectFile);
            }
            if (ImGui::MenuItem("Открыть проект (.mmep)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::LoadMmepProjectFile);
            }
            if (ImGui::BeginMenu("Восстановить")) {
                // Разрешаем восстановление .mmepbak (камеры/выделения/ресурсов) и ручной снимок
                // даже в режиме Read-Only и при dirty == 0 (P2-15).
                const bool has_world_for_rec = (state.session != nullptr && !non_stream_busy);
                if (ImGui::MenuItem("Последний сеанс", nullptr, false, has_world_for_rec)) {
                    state.recover_last_session();
                }
                if (ImGui::MenuItem("Автосохранение...", nullptr, false, has_world_for_rec)) {
                    state.show_recovery_browser_modal = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Сделать авто-снимок сейчас", nullptr, false, has_world_for_rec && !state.is_active_doc_temp_structure())) {
                    state.run_manual_autosave_now(false);
                }
                if (ImGui::MenuItem("Настройки автосохранения...")) {
                    state.preferences_tab = 3;
                    state.show_preferences_modal = true;
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Закрыть вкладку карты", "Ctrl+W", false, state.active_doc_idx >= 0 && !non_stream_busy)) {
                state.request_close_doc_tab(state.active_doc_idx);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Сохранить профиль ассетов (JSON)...")) {
                open_native_dialog(window, state, DialogAction::SaveProfileJson);
            }
            if (ImGui::MenuItem("Загрузить профиль ассетов (JSON)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::LoadProfileJson);
            }
            if (ImGui::MenuItem("Установить модпак Modrinth (.mrpack)...", nullptr, false,
                                !non_stream_busy && !state.is_modrinth_job_running())) {
                open_native_dialog(window, state, DialogAction::ImportMrpackFile);
            }
            if (ImGui::MenuItem("Импортировать структуру (.schem/.litematic/.nbt)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::ImportSchemFile);
            }
            ImGui::Separator();

            const bool can_hd_png = (state.session != nullptr && !busy);
            if (ImGui::MenuItem("Студия экспорта (GLB / OBJ / .schem)...", nullptr,
                                state.active_workspace == StudioWorkspace::Export,
                                state.session != nullptr)) {
                state.set_studio_workspace(StudioWorkspace::Export);
            }
            if (ImGui::MenuItem("Сохранить HD-скриншот (.png)...", nullptr, false, can_hd_png)) {
                open_native_dialog(window, state, DialogAction::ExportIndevPng);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Выход", "Alt+F4")) {
                if (state.has_any_unsaved_docs()) {
                    state.show_unsaved_exit_modal = true;
                } else {
                    keep_running = false;
                }
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Правка")) {
            const bool can_undo = (state.session != nullptr && !busy && state.session->can_undo());
            const bool can_redo = (state.session != nullptr && !busy && state.session->can_redo());
            const bool has_world = (state.session != nullptr && !non_stream_busy);
            const bool can_edit_world = (has_world && !state.session->is_read_only());
            const bool has_clip = (state.clipboard.has_value() && !state.clipboard->empty());
            if (ImGui::MenuItem("Отменить", "Ctrl+Z", false, can_undo)) {
                state.perform_undo();
            }
            if (ImGui::MenuItem("Повторить", "Ctrl+Y", false, can_redo)) {
                state.perform_redo();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Копировать выделение", "Ctrl+C", false, has_world)) {
                state.copy_selection_to_clipboard();
            }
            if (ImGui::MenuItem("Вырезать выделение", "Ctrl+X", false, can_edit_world)) {
                state.cut_selection_to_clipboard();
            }
            if (ImGui::MenuItem("Штамп вставки", "Ctrl+V", state.editor_tool == EditorTool::PasteStamp, has_world && has_clip)) {
                state.editor_tool = EditorTool::PasteStamp;
                if (state.viewport_mode == ViewportMode::Map2D) {
                    state.set_viewport_mode(ViewportMode::Perspective3D);
                }
            }
            if (ImGui::MenuItem("Повернуть штамп +90°", "R", false, has_clip)) {
                state.rotate_clipboard_90(+1);
            }
            if (ImGui::MenuItem("Импортировать структуру (.schem/.litematic/.nbt)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::ImportSchemFile);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Настройки...", "Ctrl+,")) {
                state.show_preferences_modal = true;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Вид")) {
            ImGui::MenuItem("Панель «Проект и Ресурсы»", nullptr, &state.show_left_panel);
            ImGui::MenuItem("Панель «Свойства»", nullptr, &state.show_right_panel);
            if (ImGui::MenuItem("HUD телеметрии во вьюпорте", "F3", &state.viewport_show_hud)) {
                state.settings.show_viewport_hud = state.viewport_show_hud;
                state.save_settings();
            }
            ImGui::MenuItem("Журнал событий", nullptr, &state.show_log_panel);
            ImGui::MenuItem("Шпаргалка управления", nullptr, &state.show_controls_help);
            ImGui::Separator();
            if (ImGui::MenuItem("Сбросить раскладку панелей")) {
                state.show_left_panel = true;
                state.show_right_panel = true;
                state.request_layout_reset = true;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Навигация")) {
            const bool has_world = (state.session != nullptr);
            if (ImGui::MenuItem("2D Карта", "1", state.viewport_mode == ViewportMode::Map2D, has_world)) {
                state.set_viewport_mode(ViewportMode::Map2D);
            }
            if (ImGui::MenuItem("3D Перспектива", "2", state.viewport_mode == ViewportMode::Perspective3D, has_world)) {
                state.set_viewport_mode(ViewportMode::Perspective3D);
            }
            if (ImGui::MenuItem("2.5D Изометрия", "3", state.viewport_mode == ViewportMode::IsometricIndev, has_world)) {
                state.set_viewport_mode(ViewportMode::IsometricIndev);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Командная строка (/tp, /gm, /help)", "/", state.show_command_bar, has_world)) {
                state.show_command_bar = !state.show_command_bar;
                if (state.show_command_bar) {
                    state.focus_command_bar_input = true;
                    if (state.command_bar_input.empty()) {
                        state.command_bar_input = "/";
                    }
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Загрузить 3D вокруг камеры", nullptr, false, has_world)) {
                state.start_viewport_mesh_around_camera(false);
            }
            if (ImGui::MenuItem("Остановить 3D-прогрузку", "Esc", false, state.is_streaming_3d_running())) {
                state.cancel_background_job();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Обновить локальные инстансы")) {
                state.refresh_local_instances();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Справка")) {
            if (ImGui::MenuItem("Собрать баг-репорт (.zip)", nullptr, false, !state.active_log_path.empty())) {
                state.generate_bug_report_zip();
            }
            if (ImGui::MenuItem("Открыть папку логов", nullptr, false, !state.active_log_path.empty())) {
                open_log_folder_in_os(state);
            }
            ImGui::MenuItem("Шпаргалка управления", nullptr, &state.show_controls_help);
            ImGui::Separator();
            if (ImGui::MenuItem("О программе MMEP")) {
                state.show_about_modal = true;
            }
            ImGui::EndMenu();
        }

        ImGui::EndMainMenuBar();
    }

    // 2. Геометрия главного окна (AutoCAD Document Tab Bar + Рабочее поле + StatusBar)
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float tab_bar_h = ImGui::GetFrameHeight() + 8.0f;
    const float status_h = ImGui::GetTextLineHeight() + 9.0f;
    const float work_h = std::max(100.0f, viewport->WorkSize.y - tab_bar_h - status_h);

    draw_autocad_document_tab_bar(
        window,
        state,
        colors,
        viewport->WorkPos,
        viewport->WorkSize.x,
        tab_bar_h);

    const ImVec2 work_pos(viewport->WorkPos.x, viewport->WorkPos.y + tab_bar_h);
    const ImVec2 work_size(viewport->WorkSize.x, work_h);

    // 3. Полноэкранный «Старт», либо выбранное рабочее пространство (Обзор / Редактирование / Ресурсы / Экспорт)
    if (state.active_doc_idx < 0 || state.session == nullptr) {
        draw_start_home_workspace(window, state, colors, work_pos, work_size);
    } else if (state.active_workspace == StudioWorkspace::Resources) {
        draw_mods_manager_workspace(window, state, colors, work_pos, work_size);
    } else if (state.active_workspace == StudioWorkspace::Export) {
        draw_export_studio_workspace(window, state, renderer, colors, work_pos, work_size);
    } else {
        ImGui::SetNextWindowPos(work_pos);
        ImGui::SetNextWindowSize(work_size);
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
            ImGui::DockBuilderSetNodeSize(dockspace_id, work_size);

            ImGuiID dock_main = dockspace_id;
            const float left_ratio = (work_size.x <= 1440.0f) ? 0.19f : 0.21f;
            const float right_ratio = (work_size.x <= 1440.0f) ? 0.23f : 0.26f;
            ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, left_ratio, nullptr, &dock_main);
            ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, right_ratio, nullptr, &dock_main);

            ImGui::DockBuilderDockWindow("Проект и Ресурсы###LeftDock", dock_left);
            ImGui::DockBuilderDockWindow("Вьюпорт###CenterViewport", dock_main);
            ImGui::DockBuilderDockWindow("Свойства###RightDock", dock_right);
            ImGui::DockBuilderFinish(dockspace_id);
        }

        ImGui::End();

        if (state.show_left_panel) {
            draw_left_world_and_assets_panel(window, state);
        }
        draw_center_viewport(window, state, renderer, colors, dt_seconds);
        if (state.show_right_panel) {
            draw_right_inspector_panel(window, state, renderer);
        }
    }

    draw_log_panel_if_open(state, colors);

    // 4. Нижняя строка состояния
    draw_bottom_status_bar(
        state,
        renderer,
        colors,
        ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + viewport->WorkSize.y - status_h),
        viewport->WorkSize.x,
        status_h);

    // 5. Модальные окна (Менеджер модов, Настройки, Восстановление, Подтверждение сохранения, О программе)
    draw_mods_manager_modal(window, state, colors);
    draw_preferences_modal(window, state, colors);
    draw_recovery_browser_modal(state, colors);

    if (state.show_obj_tex_conflict_modal) {
        ImGui::OpenPopup("Папка textures/ уже существует##ObjTexConflictModal");
        state.show_obj_tex_conflict_modal = false;
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(540.0f, 0.0f), ImVec2(720.0f, 520.0f));
    bool obj_tex_modal_open = true;
    if (ImGui::BeginPopupModal(
            "Папка textures/ уже существует##ObjTexConflictModal",
            &obj_tex_modal_open,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(
            colors.status_warn,
            "Рядом с выбранным .obj уже есть непустая папка textures/ (%zu файл.).",
            state.pending_obj_tex_existing_files);
        ImGui::TextWrapped(
            "Путь: %s\nЧтобы не перемешать или случайно не перезаписать текстуры от прошлого экспорта, выберите действие:",
            mmep::io::path_to_utf8(state.pending_obj_tex_dir).c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const std::string sep_btn = "Создать отдельную папку (" + state.pending_obj_unique_subdir + "/)";
        if (draw_icon_button(UiIcon::Folder, sep_btn.c_str(), colors, true, ImVec2(-1.0f, 30.0f))) {
            state.obj_options.textures_subdir = state.pending_obj_unique_subdir;
            const auto p = state.pending_obj_export_path;
            state.pending_obj_export_path.clear();
            ImGui::CloseCurrentPopup();
            state.start_export_job(p);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Рекомендуется: сохранит текстуры в новую папку и пропишет её в .mtl, не трогая старую textures/.");
        }
        if (draw_icon_button(UiIcon::ExportOut, "Экспортировать с общим атласом (без папки textures/)", colors, false, ImVec2(-1.0f, 28.0f))) {
            state.obj_options.texture_mode = mmep::exporter::TextureExportMode::Atlas;
            state.obj_options.textures_subdir = "textures";
            const auto p = state.pending_obj_export_path;
            state.pending_obj_export_path.clear();
            ImGui::CloseCurrentPopup();
            state.start_export_job(p);
        }
        if (draw_icon_button(UiIcon::Save, "Перезаписать / дописать в существующую textures/", colors, false, ImVec2(-1.0f, 28.0f),
                             ImGui::ColorConvertFloat4ToU32(colors.status_warn))) {
            state.obj_options.textures_subdir = "textures";
            const auto p = state.pending_obj_export_path;
            state.pending_obj_export_path.clear();
            ImGui::CloseCurrentPopup();
            state.start_export_job(p);
        }
        ImGui::Spacing();
        if (ImGui::Button("Отмена", ImVec2(-1.0f, 0.0f)) || !obj_tex_modal_open) {
            state.pending_obj_export_path.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_save_confirm_modal) {
        ImGui::OpenPopup("Сохранение изменений мира");
        state.show_save_confirm_modal = false;
    }
    bool save_modal_open = true;
    if (ImGui::BeginPopupModal(
            "Сохранение изменений мира",
            &save_modal_open,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::size_t dirty = (state.session != nullptr) ? state.session->dirty_chunk_count() : 0;
        const bool safe_mode = (state.session != nullptr) && state.session->is_safe_copy_mode();
        ImGui::Text("Изменено чанков: %zu", dirty);
        if (safe_mode) {
            ImGui::TextColored(
                colors.status_ok,
                "Активен режим безопасной копии: исходный мир защищён от случайной перезаписи.");
            ImGui::TextDisabled("Рекомендуется сохранить копию мира в новую папку, либо явно подтвердить запись в оригинал.");
        } else {
            ImGui::TextDisabled("Для каждого затронутого .mca региона автоматически создаётся резервная копия .mmep.bak.");
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (draw_icon_button(UiIcon::ShieldCopy, "Сохранить как копию мира...", colors, true, ImVec2(235.0f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::SaveWorldCopyFolder);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (draw_icon_button(UiIcon::Save, "Записать в исходный мир", colors, !safe_mode, ImVec2(210.0f, 0.0f))) {
            state.save_world_changes(true);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена", ImVec2(95.0f, 0.0f)) || !save_modal_open) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_unsaved_close_tab_modal) {
        ImGui::OpenPopup("Несохранённые изменения во вкладке");
        state.show_unsaved_close_tab_modal = false;
        state.confirm_overwrite_safe_copy_on_close = false;
    }
    if (ImGui::BeginPopupModal(
            "Несохранённые изменения во вкладке",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const int idx = state.pending_close_doc_idx;
        if (idx >= 0 && idx < static_cast<int>(state.open_docs.size())) {
            const auto& doc = *state.open_docs[static_cast<std::size_t>(idx)];
            const std::size_t dirty = state.doc_dirty_chunk_count(idx);
            const bool sess_mod = state.doc_has_unsaved_session(idx);
            const bool is_safe = state.doc_is_safe_copy_mode(idx);
            if (dirty > 0) {
                ImGui::TextColored(
                    colors.status_warn,
                    "Во вкладке «%s» есть несохранённые правки блоков (%zu ч.).",
                    doc.display_name.c_str(),
                    dirty);
                if (is_safe) {
                    ImGui::TextColored(
                        colors.status_ok,
                        "Активен режим безопасной копии: исходный мир защищён от случайной перезаписи.");
                }
            }
            if (sess_mod) {
                ImGui::TextColored(
                    colors.accent_hover,
                    "Во вкладке «%s» изменены область выделения / границы / настройки сессии.",
                    doc.display_name.c_str());
            }
            ImGui::TextDisabled("Вы можете сохранить мир, сохранить сессию проекта (.mmep) или закрыть без сохранения.");
            if (dirty > 0 && is_safe) {
                ImGui::Spacing();
                ImGui::Checkbox(
                    "Разрешить прямую перезапись исходного мира (опасно)",
                    &state.confirm_overwrite_safe_copy_on_close);
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (dirty > 0) {
                if (is_safe) {
                    if (draw_icon_button(UiIcon::ShieldCopy, "Сохранить копию...", colors, true, ImVec2(190.0f, 0.0f))) {
                        state.activate_doc_tab(idx);
                        state.close_tab_after_copy_save = true;
                        open_native_dialog(window, state, DialogAction::SaveWorldCopyFolder);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!state.confirm_overwrite_safe_copy_on_close);
                    if (draw_icon_button(UiIcon::Save, "Перезаписать оригинал", colors, false, ImVec2(195.0f, 0.0f))) {
                        state.save_doc_tab_and_close(idx, true);
                        state.pending_close_doc_idx = -1;
                        state.pending_close_doc_id = 0;
                        state.confirm_overwrite_safe_copy_on_close = false;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                } else {
                    if (draw_icon_button(UiIcon::Save, "Сохранить мир", colors, true, ImVec2(165.0f, 0.0f))) {
                        state.save_doc_tab_and_close(idx, false);
                        state.pending_close_doc_idx = -1;
                        state.pending_close_doc_id = 0;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                }
            }
            if (draw_icon_button(UiIcon::History, "Сохранить .mmep...", colors, dirty == 0, ImVec2(180.0f, 0.0f))) {
                state.activate_doc_tab(idx);
                state.close_tab_after_mmep_save = true;
                open_native_dialog(window, state, DialogAction::SaveMmepProjectFile);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Не сохранять", ImVec2(130.0f, 0.0f))) {
                state.close_doc_tab(idx, true);
                state.pending_close_doc_idx = -1;
                state.pending_close_doc_id = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Отмена", ImVec2(95.0f, 0.0f))) {
                state.pending_close_doc_idx = -1;
                state.pending_close_doc_id = 0;
                ImGui::CloseCurrentPopup();
            }
        } else {
            state.pending_close_doc_idx = -1;
            state.pending_close_doc_id = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_unsaved_exit_modal) {
        ImGui::OpenPopup("Несохранённые изменения при выходе");
        state.show_unsaved_exit_modal = false;
        state.confirm_overwrite_safe_copy_on_exit = false;
    }
    if (ImGui::BeginPopupModal(
            "Несохранённые изменения при выходе",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::size_t total_dirty = state.total_dirty_chunk_count();
        const bool any_safe = state.any_dirty_doc_is_safe_copy_mode();
        int first_safe_dirty_idx = -1;
        int dirty_doc_count = 0;
        ImGui::TextColored(
            colors.status_warn,
            total_dirty > 0
                ? "Есть несохранённые изменения в мирах (%zu чанков)."
                : "Есть несохранённые изменения области выделения / сессии проекта.",
            total_dirty);
        for (int i = 0; i < static_cast<int>(state.open_docs.size()); ++i) {
            const std::size_t d = state.doc_dirty_chunk_count(i);
            const bool sm = state.doc_has_unsaved_session(i);
            const bool safe_doc = state.doc_is_safe_copy_mode(i);
            if (d > 0) {
                ++dirty_doc_count;
                if (safe_doc && first_safe_dirty_idx < 0) {
                    first_safe_dirty_idx = i;
                }
            }
            if (d > 0 || sm) {
                std::string desc = (d > 0)
                    ? (std::to_string(d) + " изменённых ч.")
                    : std::string("изменена область / сессия");
                if (d > 0 && safe_doc) {
                    desc += " [Безопасная копия]";
                }
                ImGui::BulletText(
                    "%s — %s",
                    state.open_docs[static_cast<std::size_t>(i)]->display_name.c_str(),
                    desc.c_str());
            }
        }
        if (any_safe) {
            ImGui::Spacing();
            ImGui::TextColored(
                colors.status_ok,
                "Миры с пометкой [Безопасная копия] защищены от случайной перезаписи оригинала.");
            ImGui::Checkbox(
                "Подтверждаю перезапись исходных миров в режиме безопасной копии",
                &state.confirm_overwrite_safe_copy_on_exit);
        }
        ImGui::Spacing();
        ImGui::TextDisabled("При выходе без сохранения изменённые блоки попадут в quit-снимок для «Файл → Восстановить».");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (total_dirty > 0) {
            if (any_safe) {
                if (first_safe_dirty_idx >= 0) {
                    if (draw_icon_button(UiIcon::ShieldCopy, "Сохранить копию...", colors, true, ImVec2(190.0f, 0.0f))) {
                        state.activate_doc_tab(first_safe_dirty_idx);
                        state.exit_after_copy_save = (dirty_doc_count == 1);
                        open_native_dialog(window, state, DialogAction::SaveWorldCopyFolder);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                }
                ImGui::BeginDisabled(!state.confirm_overwrite_safe_copy_on_exit);
                if (draw_icon_button(UiIcon::Save, "Перезаписать оригиналы и выйти", colors, false, ImVec2(245.0f, 0.0f))) {
                    if (state.save_all_unsaved_docs(true)) {
                        state.force_exit_confirmed = true;
                        state.confirm_overwrite_safe_copy_on_exit = false;
                        keep_running = false;
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
            } else {
                if (draw_icon_button(UiIcon::Save, "Сохранить миры и выйти", colors, true, ImVec2(205.0f, 0.0f))) {
                    if (state.save_all_unsaved_docs(false)) {
                        state.force_exit_confirmed = true;
                        keep_running = false;
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::SameLine();
            }
        }
        if (state.active_doc_idx >= 0) {
            if (draw_icon_button(UiIcon::History, "Сохранить .mmep и выйти", colors, total_dirty == 0, ImVec2(205.0f, 0.0f))) {
                state.exit_after_mmep_save = true;
                open_native_dialog(window, state, DialogAction::SaveMmepProjectFile);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Выйти без сохранения", ImVec2(175.0f, 0.0f))) {
            state.force_exit_confirmed = true;
            keep_running = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена", ImVec2(95.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_about_modal) {
        ImGui::OpenPopup("О программе MMEP");
        state.show_about_modal = false;
    }
    if (ImGui::BeginPopupModal("О программе MMEP", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto& gpu_hw = query_gpu_hardware_info();
        ImGui::Text("MMEP - 3D World Editor & Exporter (v0.0.1, commit %s)", MMEP_GIT_COMMIT_HASH);
        ImGui::TextDisabled("Лицензия ядра: MPL-2.0 (независимая реализация на C++20) | Blender-аддон: GPL-3.0-or-later");
        ImGui::TextDisabled("Графический бэкенд: SDL3 + SDL_GPU (%s)%s%s",
                            state.active_gpu_driver.c_str(),
                            state.active_gpu_driver_info.empty() ? "" : " | ",
                            state.active_gpu_driver_info.c_str());
        if (gpu_hw.detected) {
            ImGui::TextDisabled("Видеокарта: %s (%llu МиБ VRAM)",
                                gpu_hw.device_name.c_str(),
                                static_cast<unsigned long long>(gpu_hw.dedicated_vram_bytes / (1024ULL * 1024ULL)));
        }
        ImGui::Separator();
        ImGui::TextWrapped(
            "NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
        ImGui::Spacing();
        if (ImGui::Button("Закрыть", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Авто-исчезающее уведомление (toast) в правом нижнем углу после экспорта или баг-репорта
    if (!state.toast_message.empty()) {
        if (std::chrono::steady_clock::now() >= state.toast_expires_at) {
            state.toast_message.clear();
            state.toast_open_dir.clear();
        } else {
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const ImVec2 tpos(vp->WorkPos.x + vp->WorkSize.x - 16.0f, vp->WorkPos.y + vp->WorkSize.y - 34.0f);
            ImGui::SetNextWindowPos(tpos, ImGuiCond_Always, ImVec2(1.0f, 1.0f));
            ImGui::SetNextWindowBgAlpha(0.94f);
            ImGui::PushStyleColor(ImGuiCol_Border, colors.status_ok);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 5.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
            if (ImGui::Begin(
                    "##MMEP_ToastOverlay",
                    nullptr,
                    ImGuiWindowFlags_NoDecoration |
                        ImGuiWindowFlags_NoDocking |
                        ImGuiWindowFlags_AlwaysAutoResize |
                        ImGuiWindowFlags_NoFocusOnAppearing |
                        ImGuiWindowFlags_NoNav |
                        ImGuiWindowFlags_NoSavedSettings)) {
                ImGui::TextColored(colors.status_ok, "%s", state.toast_message.c_str());
                if (!state.toast_open_dir.empty()) {
                    ImGui::SameLine(0.0f, 10.0f);
                    if (ImGui::SmallButton("Открыть папку##ToastOpenDir")) {
                        (void)open_path_in_os(state.toast_open_dir, &state);
                    }
                }
            }
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        }
    }

    return keep_running;
}

std::string make_file_url_from_path(const std::filesystem::path& path) {
    std::error_code ec;
    const auto abs_p = std::filesystem::absolute(path, ec);
    std::string utf8 = mmep::io::path_to_utf8(ec ? path : abs_p);
    std::replace(utf8.begin(), utf8.end(), '\\', '/');
    std::string out = "file://";
    if (utf8.size() >= 2 &&
        ((utf8[0] >= 'A' && utf8[0] <= 'Z') || (utf8[0] >= 'a' && utf8[0] <= 'z')) &&
        utf8[1] == ':') {
        out.push_back('/');
    } else if (utf8.empty() || utf8.front() != '/') {
        out.push_back('/');
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        const bool is_drive_colon = (i == 1 && c == ':' &&
            ((utf8[0] >= 'A' && utf8[0] <= 'Z') || (utf8[0] >= 'a' && utf8[0] <= 'z')));
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' || c == '/' ||
            is_drive_colon;
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4U) & 0x0FU]);
            out.push_back(kHex[c & 0x0FU]);
        }
    }
    return out;
}

bool open_path_in_os(const std::filesystem::path& path, AppState* state) {
    if (path.empty()) {
        return false;
    }
    const std::string url = make_file_url_from_path(path);
    if (SDL_OpenURL(url.c_str())) {
        return true;
    }
    if (state != nullptr) {
        state->log_status(StatusSeverity::Info, "Путь: " + mmep::io::path_to_utf8(path));
    }
    return false;
}

} // namespace mmep::desktop
