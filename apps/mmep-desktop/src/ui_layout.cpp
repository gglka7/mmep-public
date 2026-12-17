// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout.hpp"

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
    std::vector<std::filesystem::path> all;
    for (int i = 0; filelist[i] != nullptr; ++i) {
        all.push_back(mmep::io::path_from_utf8(filelist[i]));
    }
    if (all.size() > 1) {
        ctx->queue->push_many(ctx->action, std::move(all));
    } else if (!all.empty()) {
        ctx->queue->push(ctx->action, std::move(all.front()));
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

bool input_text_std(const char* label, std::string& str, ImGuiInputTextFlags flags = 0) {
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(
        label,
        str.data(),
        str.capacity() + 1,
        flags,
        std_string_resize_cb,
        &str);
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

void open_log_folder_in_os(AppState& state) {
    if (state.active_log_path.empty()) {
        state.log_status(StatusSeverity::Warning, "Файл логов не настроен.");
        return;
    }
    const std::filesystem::path dir = state.active_log_path.parent_path();
    const std::string url = "file://" + mmep::io::path_to_utf8(dir);
    if (!SDL_OpenURL(url.c_str())) {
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
            const bool is_ro = (sess != nullptr) ? sess->is_read_only() : doc.read_only;

            std::string label = truncate_utf8(doc.display_name, 18);
            if (dirty > 0) {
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

        // 3. Правая часть полосы: измерение, Моды (Prism), Отмена/Повтор/Сохранить, панели и Настройки
        const bool has_active_world = (state.active_doc_idx >= 0 && state.session != nullptr);
        const std::size_t undo_cnt = has_active_world ? state.session->undo_count() : 0;
        const std::size_t redo_cnt = has_active_world ? state.session->redo_count() : 0;
        const std::size_t dirty_cnt = has_active_world ? state.session->dirty_chunk_count() : 0;

        char mods_bar_lbl[40];
        std::snprintf(
            mods_bar_lbl,
            sizeof(mods_bar_lbl),
            "Моды (%zu)##BarMods",
            state.asset_profile.mods.size() + state.local_mods.size());

        const ImGuiStyle& style = ImGui::GetStyle();
        float right_w = 108.0f + 104.0f + 62.0f + style.WindowPadding.x + 20.0f; // Моды + Настройки + Логи
        if (has_active_world) {
            right_w += 108.0f + 6.0f; // Combo измерения
            right_w += 250.0f;        // Отмена / Повтор / Сохранить
            right_w += 155.0f;        // Проект / Свойства
        }

        const float target_x = std::max(ImGui::GetCursorPosX() + 12.0f, width - right_w);
        ImGui::SameLine();
        ImGui::SetCursorPosX(target_x);

        if (draw_icon_small_button(UiIcon::ModPuzzle, mods_bar_lbl, colors, false,
                                   ImGui::ColorConvertFloat4ToU32(colors.accent))) {
            state.mods_manager_tab = 0;
            state.show_mods_manager_modal = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Менеджер модов, ресурспаков, client.jar и сборок (Ctrl+M)");
        }
        ImGui::SameLine(0.0f, 6.0f);

        if (has_active_world) {
            if (!state.dimensions.empty()) {
                ImGui::BeginDisabled(non_stream_busy);
                const std::string& cur_dim =
                    state.dimensions[static_cast<std::size_t>(state.selected_dimension_idx)].id;
                const char* short_dim = cur_dim.c_str();
                if (cur_dim == "minecraft:overworld") {
                    short_dim = "Overworld";
                } else if (cur_dim == "minecraft:the_nether") {
                    short_dim = "Nether";
                } else if (cur_dim == "minecraft:the_end") {
                    short_dim = "The End";
                }
                ImGui::SetNextItemWidth(104.0f);
                if (ImGui::BeginCombo("##DocBarDimCombo", short_dim)) {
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

            ImGui::SameLine(0.0f, 8.0f);
            draw_compact_toggle("Проект", state.show_left_panel, colors);
            ImGui::SameLine(0.0f, 2.0f);
            draw_compact_toggle("Свойства", state.show_right_panel, colors);
            ImGui::SameLine(0.0f, 4.0f);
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
// Полноэкранный приветственный экран MMEP Studio (компактная компоновка, иконки и мульти-автосейвы)
// =============================================================================
void draw_start_home_workspace(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    const ImVec2& size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 18.0f));

    if (ImGui::Begin("##MMEP_StartHomeScreen", nullptr, flags)) {
        const float max_content_w = std::min(1300.0f, ImGui::GetContentRegionAvail().x);
        const float pad_x = std::max(0.0f, (ImGui::GetContentRegionAvail().x - max_content_w) * 0.5f);
        if (pad_x > 4.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
        }

        if (ImGui::BeginChild("##StartHomeInner", ImVec2(max_content_w, 0.0f), ImGuiChildFlags_None)) {
            // 1. Шапка: бренд + бейдж режима защиты + главные кнопки действий
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
            if (ImGui::BeginChild(
                    "##StartHeroCard",
                    ImVec2(-1.0f, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                const ImVec2 logo_pos = ImGui::GetCursorScreenPos();
                draw_ui_icon(
                    ImGui::GetWindowDrawList(),
                    ImVec2(logo_pos.x, logo_pos.y + 2.0f),
                    28.0f,
                    UiIcon::Cube3D,
                    ImGui::ColorConvertFloat4ToU32(colors.accent));
                ImGui::Dummy(ImVec2(32.0f, 28.0f));
                ImGui::SameLine(0.0f, 8.0f);
                if (state.fonts.heading != nullptr) {
                    ImGui::PushFont(state.fonts.heading);
                }
                ImGui::TextUnformatted("MMEP Studio");
                if (state.fonts.heading != nullptr) {
                    ImGui::PopFont();
                }
                ImGui::SameLine(0.0f, 14.0f);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("Редактор и экспортёр миров Minecraft Java 1.18–26.4+  •  MPL-2.0");

                ImGui::Spacing();

                if (draw_icon_button(UiIcon::Folder, "Открыть мир...", colors, true, ImVec2(168.0f, 32.0f))) {
                    open_native_dialog(window, state, DialogAction::OpenWorldFolder);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_button(UiIcon::History, "Проект .mmep...", colors, false, ImVec2(158.0f, 32.0f))) {
                    open_native_dialog(window, state, DialogAction::LoadMmepProjectFile);
                }
                ImGui::SameLine(0.0f, 6.0f);
                char home_mods_btn[64];
                std::snprintf(home_mods_btn, sizeof(home_mods_btn), "Моды и Ресурсы (%zu)", state.asset_profile.mods.size());
                if (draw_icon_button(UiIcon::ModPuzzle, home_mods_btn, colors, false, ImVec2(186.0f, 32.0f),
                                     ImGui::ColorConvertFloat4ToU32(colors.accent))) {
                    state.mods_manager_tab = 0;
                    state.show_mods_manager_modal = true;
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_button(UiIcon::JavaJar, "client.jar...", colors, false, ImVec2(132.0f, 32.0f))) {
                    open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_button(UiIcon::SettingsGear, "Настройки", colors, false, ImVec2(124.0f, 32.0f))) {
                    state.show_preferences_modal = true;
                }

                ImGui::SameLine(0.0f, 14.0f);
                if (ImGui::Checkbox("Безопасная копия", &state.settings.safe_world_copy_mode)) {
                    state.apply_settings_to_runtime();
                    state.save_settings();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Защищает оригинальную папку мира от случайной перезаписи (рекомендуется)");
                }
                ImGui::SameLine(0.0f, 10.0f);
                ImGui::Checkbox("Read-Only", &state.open_read_only);
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            // 2. Уведомление, если client.jar ещё не подключён
            if (!state.has_vanilla_client_loaded()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.28f, 0.21f, 0.11f, 0.94f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 9.0f));
                if (ImGui::BeginChild(
                        "##StartMissingClientJar",
                        ImVec2(-1.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    ImGui::TextColored(colors.status_warn, "Файл текстур Minecraft (client.jar) не подключён");
                    ImGui::SameLine(0.0f, 12.0f);
                    ImGui::TextDisabled("Без него блоки в 3D отображаются упрощёнными цветами.");
                    ImGui::Spacing();
                    if (!state.discovered_client_jars.empty()) {
                        const std::string jar_name =
                            mmep::io::path_to_utf8(state.discovered_client_jars.front().filename());
                        const std::string btn = "Подключить найденный: " + jar_name;
                        if (draw_icon_small_button(UiIcon::Check, btn.c_str(), colors, true)) {
                            state.set_vanilla_jar(state.discovered_client_jars.front());
                        }
                        ImGui::SameLine();
                    }
                    if (draw_icon_small_button(UiIcon::JavaJar, "Выбрать вручную...", colors)) {
                        open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                    }
                    ImGui::SameLine();
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Скачать с Mojang...", colors)) {
                        state.mods_manager_tab = 3;
                        state.show_mods_manager_modal = true;
                        if (state.mojang.all_versions.empty() && !state.is_mojang_job_running()) {
                            state.start_mojang_fetch_manifest();
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // 3. Неблокирующий блок восстановления автосохранений для ВСЕХ карт (выбор пользователя!)
            if (!state.global_autosaves.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.15f, 0.20f, 0.28f, 0.94f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
                if (ImGui::BeginChild(
                        "##StartGlobalAutosaves",
                        ImVec2(-1.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    ImGui::TextColored(
                        colors.accent_hover,
                        "Несохранённые автосохранения (%zu карт) — выберите нужное:",
                        state.global_autosaves.size());
                    ImGui::SameLine();
                    if (draw_icon_small_button(UiIcon::Refresh, "Обновить##RefGlobAs", colors)) {
                        state.refresh_global_autosaves();
                    }
                    ImGui::Spacing();

                    int restore_idx = -1;
                    int discard_idx = -1;
                    if (ImGui::BeginTable(
                            "##GlobalAutosavesTable",
                            5,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("Мир", ImGuiTableColumnFlags_WidthStretch, 1.4f);
                        ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                        ImGui::TableSetupColumn("Чанки", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                        ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 132.0f);
                        ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthFixed, 188.0f);
                        ImGui::TableHeadersRow();

                        for (std::size_t i = 0; i < state.global_autosaves.size(); ++i) {
                            const auto& as = state.global_autosaves[i];
                            ImGui::TableNextRow();
                            ImGui::PushID(static_cast<int>(i + 5000));

                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextUnformatted(as.world_name.c_str());
                            if (!as.world_dir.empty() && ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("%s\nИзмерение: %s",
                                                  mmep::io::path_to_utf8(as.world_dir).c_str(),
                                                  as.dimension_id.c_str());
                            }

                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextDisabled("%s (%zu верс.)", as.kind_label.c_str(), as.version_count);

                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%zu ч.", as.chunk_count);

                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextDisabled("%s", format_unix_datetime_local(as.saved_at_unix).c_str());

                            ImGui::TableSetColumnIndex(4);
                            ImGui::BeginDisabled(as.world_dir.empty());
                            if (draw_icon_small_button(UiIcon::History, "Восстановить", colors, true)) {
                                restore_idx = static_cast<int>(i);
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 4.0f);
                            if (draw_icon_small_button(UiIcon::Trash, "Удалить", colors)) {
                                discard_idx = static_cast<int>(i);
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndTable();
                    }
                    if (restore_idx >= 0) {
                        state.open_and_restore_global_autosave(static_cast<std::size_t>(restore_idx));
                    } else if (discard_idx >= 0) {
                        state.discard_global_autosave(static_cast<std::size_t>(discard_idx));
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            ImGui::Spacing();

            // 4. Двухколоночная студийная область: Недавние и Сборки лаунчеров слева + Стек ресурсов и Вкладки справа
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const float left_w = std::max(360.0f, avail_w * 0.65f - 8.0f);
            const float right_w = std::max(250.0f, avail_w - left_w - 12.0f);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
            if (ImGui::BeginChild("##StartLeftWorlds", ImVec2(left_w, 0.0f), ImGuiChildFlags_Borders)) {
                ImGui::SeparatorText("Недавние миры");
                if (state.settings.recent_worlds.empty()) {
                    ImGui::TextDisabled("История открытых миров пока пуста. Нажмите «Открыть мир...» выше.");
                } else {
                    if (ImGui::BeginTable(
                            "##RecentWorldsTable",
                            3,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("Мир", ImGuiTableColumnFlags_WidthStretch, 1.35f);
                        ImGui::TableSetupColumn("Папка", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                        ImGui::TableSetupColumn("Открыт", ImGuiTableColumnFlags_WidthFixed, 126.0f);
                        ImGui::TableHeadersRow();

                        for (std::size_t i = 0; i < state.settings.recent_worlds.size(); ++i) {
                            const auto& r = state.settings.recent_worlds[i];
                            ImGui::TableNextRow();
                            ImGui::PushID(static_cast<int>(i));

                            ImGui::TableSetColumnIndex(0);
                            if (ImGui::Selectable(
                                    r.name.c_str(),
                                    false,
                                    ImGuiSelectableFlags_SpanAllColumns)) {
                                state.open_world(mmep::io::path_from_utf8(r.path));
                            }
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextDisabled("%s", r.path.c_str());

                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextDisabled("%s", format_unix_datetime_local(r.last_opened_unix).c_str());
                            ImGui::PopID();
                        }
                        ImGui::EndTable();
                    }
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Сборки и миры из лаунчеров");
                if (draw_icon_small_button(UiIcon::Refresh, "Обновить сборки", colors)) {
                    state.refresh_local_instances();
                }
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::Folder, "Добавить папку сборки...", colors)) {
                    open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
                }

                ImGui::Spacing();
                if (state.local_instances.empty()) {
                    ImGui::TextDisabled("Сборки лаунчеров (.minecraft / Prism / Modrinth / MultiMC) не найдены.");
                } else {
                    for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
                        const auto& inst = state.local_instances[i];
                        ImGui::PushID(static_cast<int>(i + 1000));
                        const std::string_view launcher_sv = mmep::assets::launcher_kind_name(inst.launcher);
                        const UiIcon l_icon = launcher_icon_for_name(launcher_sv);
                        const ImU32 l_tint = launcher_tint_for_name(launcher_sv);

                        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
                        if (ImGui::BeginChild(
                                "##InstCard",
                                ImVec2(-1.0f, 0.0f),
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                            const ImVec2 ipos = ImGui::GetCursorScreenPos();
                            draw_ui_icon(ImGui::GetWindowDrawList(), ipos, 18.0f, l_icon, l_tint);
                            ImGui::Dummy(ImVec2(22.0f, 18.0f));
                            ImGui::SameLine(0.0f, 4.0f);
                            ImGui::Text("%s", inst.name.c_str());
                            ImGui::SameLine(0.0f, 8.0f);
                            ImGui::TextDisabled("[%.*s]  •  модов: %zu  •  паков: %zu",
                                                static_cast<int>(launcher_sv.size()),
                                                launcher_sv.data(),
                                                inst.mods.size(),
                                                inst.resource_packs.size());

                            if (draw_icon_small_button(UiIcon::ModPuzzle, "Подключить ассеты сборки", colors)) {
                                state.apply_instance_assets(inst);
                            }

                            if (!inst.worlds.empty()) {
                                ImGui::Spacing();
                                for (std::size_t w = 0; w < inst.worlds.size(); ++w) {
                                    ImGui::PushID(static_cast<int>(w));
                                    if (w > 0 && (w % 3) != 0) {
                                        ImGui::SameLine(0.0f, 6.0f);
                                    }
                                    if (draw_icon_small_button(UiIcon::World, inst.worlds[w].name.c_str(), colors)) {
                                        if (state.vfs_indexed_files == 0) {
                                            state.apply_instance_assets(inst);
                                        }
                                        state.open_world(inst.worlds[w].path);
                                    }
                                    ImGui::PopID();
                                }
                            }
                        }
                        ImGui::EndChild();
                        ImGui::PopStyleVar();
                        ImGui::PopStyleColor();
                        ImGui::Spacing();
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            ImGui::SameLine(0.0f, 12.0f);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
            if (ImGui::BeginChild("##StartRightEnv", ImVec2(right_w, 0.0f), ImGuiChildFlags_Borders)) {
                ImGui::SeparatorText("Общий стек ресурсов");
                if (state.has_vanilla_client_loaded()) {
                    ImGui::TextColored(
                        colors.status_ok,
                        "client.jar: %s",
                        mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar.filename()).c_str());
                } else {
                    ImGui::TextColored(colors.status_warn, "client.jar: не выбран");
                }
                ImGui::TextDisabled("Общих модов: %zu  |  Паков: %zu",
                                    state.asset_profile.mods.size(),
                                    state.asset_profile.resource_packs.size());
                ImGui::TextDisabled("Проиндексировано файлов: %zu", state.vfs_indexed_files);

                ImGui::Spacing();
                if (draw_icon_button(UiIcon::ModPuzzle, "Менеджер модов и паков...", colors, true, ImVec2(-1.0f, 28.0f))) {
                    state.mods_manager_tab = 0;
                    state.show_mods_manager_modal = true;
                }
                if (draw_icon_button(UiIcon::Folder, "Добавить папку модов...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    open_native_dialog(window, state, DialogAction::AddModsFolder);
                }
                if (draw_icon_button(UiIcon::DownloadCloud, "Каталог Modrinth...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    state.mods_manager_tab = 4;
                    state.show_mods_manager_modal = true;
                }
                if (draw_icon_button(UiIcon::InstanceBox, "Установить модпак (.mrpack)...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    open_native_dialog(window, state, DialogAction::ImportMrpackFile);
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Открытые вкладки карт");
                if (state.open_docs.empty()) {
                    ImGui::TextDisabled("Можно открывать сразу несколько миров во вкладках сверху.");
                } else {
                    for (int di = 0; di < static_cast<int>(state.open_docs.size()); ++di) {
                        const auto& d = *state.open_docs[static_cast<std::size_t>(di)];
                        if (draw_icon_button(
                                UiIcon::World,
                                (d.display_name + "##home_open_" + std::to_string(d.id)).c_str(),
                                colors,
                                false,
                                ImVec2(-1.0f, 26.0f))) {
                            state.activate_doc_tab(di);
                        }
                    }
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Быстрая памятка");
                ImGui::TextDisabled("1 / 2 / 3  — 2D Карта / 3D / 2.5D");
                ImGui::TextDisabled("WASD + ПКМ — полёт (%s вверх / %s вниз)",
                                    key_display_name(state.settings.keys.fly_up),
                                    key_display_name(state.settings.keys.fly_down));
                ImGui::TextDisabled("%s          — консоль (/tp, /gm, /help)",
                                    key_display_name(state.settings.keys.open_command_bar));
                ImGui::TextDisabled("Ctrl+,     — Настройки и клавиши");
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleVar();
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

        char ssd_part[40] = {};
        if (ssd_mb >= 0.05) {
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
// Окно настроек (Правка → Настройки... / Ctrl+,) — адаптивная 2-колоночная таблица без обрезки текста
// =============================================================================
void draw_preferences_modal(SDL_Window* window, AppState& state, const UiColors& colors) {
    if (state.show_preferences_modal) {
        ImGui::OpenPopup("Настройки MMEP");
        state.show_preferences_modal = false;
        state.rebinding_key_action = -1;
    }

    ImGui::SetNextWindowSize(ImVec2(940.0f, 640.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(760.0f, 480.0f), ImVec2(1480.0f, 980.0f));
    bool modal_open = true;
    if (!ImGui::BeginPopupModal("Настройки MMEP", &modal_open, ImGuiWindowFlags_NoCollapse)) {
        return;
    }
    if (!modal_open) {
        state.rebinding_key_action = -1;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    const float footer_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 3.0f + 18.0f;
    const float body_h = std::max(220.0f, ImGui::GetContentRegionAvail().y - footer_h);

    // Левая колонка категорий с векторными иконками
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    if (ImGui::BeginChild("##PrefNav", ImVec2(220.0f, body_h), ImGuiChildFlags_Borders)) {
        struct PrefTabInfo {
            UiIcon icon;
            const char* label;
        };
        static constexpr PrefTabInfo kTabs[] = {
            {UiIcon::Layers,       "Интерфейс"},
            {UiIcon::Camera,       "Камера и Навигация"},
            {UiIcon::Cube3D,       "3D, Потоки и Память"},
            {UiIcon::ShieldCopy,   "Файлы и Безопасность"},
            {UiIcon::Help,         "Горячие клавиши"},
        };
        for (int i = 0; i < 5; ++i) {
            if (draw_icon_nav_item(kTabs[i].icon, kTabs[i].label, state.preferences_tab == i, 30.0f, colors)) {
                state.preferences_tab = i;
                state.rebinding_key_action = -1;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, 10.0f);

    // Правая область параметров: адаптивная 2-колоночная таблица без обрезки текста
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    if (ImGui::BeginChild("##PrefContent", ImVec2(0.0f, body_h), ImGuiChildFlags_Borders)) {
        auto begin_pref_table = [&](const char* id) -> bool {
            if (!ImGui::BeginTable(
                    id,
                    2,
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
                return false;
            }
            ImGui::TableSetupColumn("Описание", ImGuiTableColumnFlags_WidthStretch, 1.35f);
            ImGui::TableSetupColumn("Значение", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            return true;
        };

        auto pref_row = [&](const char* title, const char* hint, auto&& draw_widget) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextWrapped("%s", title);
            if (hint != nullptr && hint[0] != '\0') {
                ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                ImGui::TextWrapped("%s", hint);
                ImGui::PopStyleColor();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1.0f);
            draw_widget();
        };

        if (state.preferences_tab == 0) {
            ImGui::SeparatorText("Тема и внешний вид");
            if (begin_pref_table("##PrefUiTbl")) {
                pref_row("Цветовая тема", "Палитра панелей, вьюпорта и границ элементов.", [&]() {
                    int theme_i = static_cast<int>(state.theme);
                    static constexpr ThemePreset kThemes[] = {
                        ThemePreset::BlenderDark,
                        ThemePreset::DarkSlate,
                        ThemePreset::WarmCharcoal,
                    };
                    if (ImGui::BeginCombo("##PrefTheme", theme_preset_name(state.theme).data())) {
                        for (int i = 0; i < 3; ++i) {
                            const bool sel = (theme_i == i);
                            if (ImGui::Selectable(theme_preset_name(kThemes[i]).data(), sel)) {
                                state.theme = kThemes[i];
                                state.settings.theme = state.theme;
                                apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                });
                pref_row("Акцентный цвет", "Цвет активных кнопок, вкладок и рамок выделения.", [&]() {
                    static constexpr AccentPreset kAccents[] = {
                        AccentPreset::BlenderBlue,
                        AccentPreset::AmberCopper,
                        AccentPreset::EmeraldTeal,
                        AccentPreset::Amethyst,
                    };
                    if (ImGui::BeginCombo("##PrefAccent", accent_preset_name(state.accent).data())) {
                        for (int i = 0; i < 4; ++i) {
                            const bool sel = (state.accent == kAccents[i]);
                            if (ImGui::Selectable(accent_preset_name(kAccents[i]).data(), sel)) {
                                state.accent = kAccents[i];
                                state.settings.accent = state.accent;
                                apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                });
                pref_row("Скругление кнопок и полей", "Радиус углов всех элементов интерфейса (0–8 px).", [&]() {
                    if (ImGui::SliderFloat("##PrefRounding", &state.ui_rounding, 0.0f, 8.0f, "%.0f px")) {
                        state.settings.ui_rounding = state.ui_rounding;
                        apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                    }
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 1) {
            ImGui::SeparatorText("Управление камерой 3D и лимиты скорости");
            if (begin_pref_table("##PrefNavTbl")) {
                pref_row("Скорость полёта по умолчанию", "Также регулируется «ПКМ + Колесо» прямо во вьюпорте.", [&]() {
                    const float lo = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
                    const float hi = std::clamp(state.settings.camera_speed_max, std::max(lo + 1.0f, 50.0f), 5000.0f);
                    if (ImGui::SliderFloat("##PrefCamSpeed", &state.settings.default_camera_speed,
                                           lo, hi, "%.0f бл/с", ImGuiSliderFlags_Logarithmic)) {
                        state.camera_speed = state.settings.default_camera_speed;
                    }
                });
                pref_row("Минимум скорости камеры", "Нижний порог при уменьшении скорости колесом мыши.", [&]() {
                    if (ImGui::SliderFloat("##PrefCamMin", &state.settings.camera_speed_min, 0.5f, 50.0f, "%.1f бл/с")) {
                        if (state.settings.camera_speed_max < state.settings.camera_speed_min + 10.0f) {
                            state.settings.camera_speed_max = state.settings.camera_speed_min + 10.0f;
                        }
                    }
                });
                pref_row("Максимум скорости камеры", "Верхний предел скорости полёта для огромных карт (до 5000 бл/с).", [&]() {
                    ImGui::SliderFloat("##PrefCamMax", &state.settings.camera_speed_max,
                                       50.0f, 5000.0f, "%.0f бл/с", ImGuiSliderFlags_Logarithmic);
                });
                pref_row("Ускорение камеры (Shift)", "Во сколько раз быстрее летит камера при удержании Shift.", [&]() {
                    ImGui::SliderFloat("##PrefSprintMul", &state.settings.camera_sprint_multiplier, 1.5f, 10.0f, "x%.1f");
                });
                pref_row("Замедление камеры (Alt)", "Точное позиционирование при удержании Alt.", [&]() {
                    ImGui::SliderFloat("##PrefSlowMul", &state.settings.camera_slow_multiplier, 0.05f, 0.80f, "x%.2f");
                });
                pref_row("Чувствительность мыши", "Скорость вращения камеры при зажатой ПКМ.", [&]() {
                    ImGui::SliderFloat("##PrefMouseSens", &state.settings.mouse_sensitivity, 0.05f, 0.80f, "%.2f");
                });
                pref_row("Инверсия оси Y мыши", "Отразить вертикальное движение обзора.", [&]() {
                    ImGui::Checkbox("Включена##PrefInvY", &state.settings.invert_mouse_y);
                });
                pref_row("Бесконечный курсор при вращении камеры",
                         "Скрывает курсор и позволяет бесконечно вращать/двигать камеру в 3D, 2.5D и 2D без упора в край монитора.", [&]() {
                    ImGui::Checkbox("Убирать курсор в бесконечное пространство##PrefInfMouse",
                                    &state.settings.infinite_mouse_drag);
                });
                pref_row("Поменять E и Q местами",
                         "По умолчанию E вверх, Q вниз. Можно также назначить любые клавиши в разделе «Горячие клавиши».", [&]() {
                    ImGui::Checkbox("Q вверх / E вниз##PrefSwapQE", &state.settings.swap_qe_vertical);
                });
                pref_row("Базовая скорость ходьбы", "Скорость перемещения при включённой физике с коллизией.", [&]() {
                    ImGui::SliderFloat("##PrefWalkSpd", &state.settings.walk_speed, 2.0f, 30.0f, "%.1f бл/с");
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 2) {
            const std::uint64_t sys_ram_mb = query_total_system_ram_bytes() / (1024ULL * 1024ULL);
            const auto& gpu_hw = query_gpu_hardware_info();
            const std::uint64_t gpu_vram_mb = gpu_hw.detected
                ? (gpu_hw.dedicated_vram_bytes / (1024ULL * 1024ULL))
                : 0ULL;
            const unsigned int hw_threads = std::max(1U, std::thread::hardware_concurrency());

            // Шапка обнаруженного железа (как в системной сводке Prism Launcher)
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
            if (ImGui::BeginChild("##PrefHwCard", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::Text("Обнаруженное оборудование:");
                if (gpu_hw.detected) {
                    ImGui::TextDisabled("GPU: %s (%llu МиБ VRAM)  •  ОЗУ: %llu МиБ  •  CPU: %u потоков",
                                        gpu_hw.device_name.c_str(),
                                        static_cast<unsigned long long>(gpu_vram_mb),
                                        static_cast<unsigned long long>(sys_ram_mb),
                                        hw_threads);
                } else {
                    ImGui::TextDisabled("GPU VRAM: не определена (используется ручной лимит)  •  ОЗУ: %llu МиБ  •  CPU: %u потоков",
                                        static_cast<unsigned long long>(sys_ram_mb),
                                        hw_threads);
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::Spacing();

            // Раздел 1: Видеопамять (VRAM)
            ImGui::SeparatorText("Видеопамять (VRAM)");
            if (begin_pref_table("##PrefVramTbl")) {
                pref_row("Адаптивный лимит VRAM",
                         "Автоматически выделяет ~70% от реальной видеопамяти вашей видеокарты.", [&]() {
                    if (ImGui::Checkbox("Авто (по видеокарте)##PrefAutoVram", &state.settings.auto_gpu_vram)) {
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.auto_gpu_vram) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("-> %d МиБ", compute_recommended_vram_budget_mb());
                    }
                });
                pref_row("Предел VRAM под 3D-чанки (МиБ)",
                         "Свободный ручной ввод в МиБ (без искусственного запрета, с предупреждением при превышении физической VRAM).", [&]() {
                    ImGui::BeginDisabled(state.settings.auto_gpu_vram);
                    int vram_val = state.settings.max_gpu_vram_mb;
                    if (ImGui::InputInt("##PrefVramInput", &vram_val, 256, 1024)) {
                        state.settings.max_gpu_vram_mb = std::clamp(vram_val, 128, 131072);
                        state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                    }
                    if (gpu_vram_mb > 0) {
                        if (ImGui::SmallButton("50%##V50")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>(gpu_vram_mb / 2ULL));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("75%##V75")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>((gpu_vram_mb * 3ULL) / 4ULL));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("100%##V100")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>(gpu_vram_mb));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                    }
                    ImGui::EndDisabled();

                    const int eff_v = state.settings.auto_gpu_vram
                        ? compute_recommended_vram_budget_mb()
                        : state.settings.max_gpu_vram_mb;
                    if (gpu_vram_mb > 0) {
                        const float ratio = static_cast<float>(eff_v) / static_cast<float>(gpu_vram_mb);
                        if (static_cast<std::uint64_t>(eff_v) > gpu_vram_mb) {
                            ImGui::TextColored(
                                colors.status_err,
                                "Внимание: %d МиБ превышает физическую VRAM (%llu МиБ)! Возможны фризы (своп в RAM) или сбой драйвера.",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb));
                        } else if (ratio > 0.80f) {
                            ImGui::TextColored(
                                colors.status_warn,
                                "Высоко: %d / %llu МиБ (%.0f%%) — оставьте запас системе и композитору.",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb),
                                ratio * 100.0f);
                        } else {
                            ImGui::TextColored(
                                colors.status_ok,
                                "Оптимально: %d / %llu МиБ (%.0f%% физической VRAM)",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb),
                                ratio * 100.0f);
                        }
                    } else {
                        ImGui::TextDisabled("%.2f ГиБ (физический объём GPU не определён ОС)",
                                            static_cast<double>(eff_v) / 1024.0);
                    }
                });
                ImGui::EndTable();
            }

            // Раздел 2: Оперативная память (RAM) и кэши
            ImGui::Spacing();
            ImGui::SeparatorText("Оперативная память (RAM), кэш и Undo");
            if (begin_pref_table("##PrefRamTbl")) {
                pref_row("Адаптивный потолок ОЗУ",
                         "Автоматически задаёт мягкий предел ~65% от системного ОЗУ (при превышении 3D-стриминг паузится).", [&]() {
                    if (ImGui::Checkbox("Авто (по ОЗУ системы)##PrefAutoRam", &state.settings.auto_ram_budget)) {
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.auto_ram_budget) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("-> %d МиБ", compute_recommended_ram_budget_mb());
                    }
                });
                pref_row("Мягкий предел ОЗУ (МиБ)",
                         "Свободный ввод (можно выставить вплоть до 100% ОЗУ и выше — с предупреждением вместо жёсткого запрета).", [&]() {
                    ImGui::BeginDisabled(state.settings.auto_ram_budget);
                    if (state.settings.ram_budget_mb <= 0) {
                        state.settings.ram_budget_mb = compute_recommended_ram_budget_mb();
                    }
                    int ram_val = state.settings.ram_budget_mb;
                    if (ImGui::InputInt("##PrefRamInput", &ram_val, 512, 1024)) {
                        state.settings.ram_budget_mb = std::clamp(ram_val, 512, 524288);
                        state.apply_settings_to_runtime();
                    }
                    if (sys_ram_mb > 0) {
                        if (ImGui::SmallButton("50%##R50")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>(sys_ram_mb / 2ULL));
                            state.apply_settings_to_runtime();
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("75%##R75")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>((sys_ram_mb * 3ULL) / 4ULL));
                            state.apply_settings_to_runtime();
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("100%##R100")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>(sys_ram_mb));
                            state.apply_settings_to_runtime();
                        }
                    }
                    ImGui::EndDisabled();

                    const int eff_r = state.settings.auto_ram_budget
                        ? compute_recommended_ram_budget_mb()
                        : state.settings.ram_budget_mb;
                    const float r_ratio = (sys_ram_mb > 0) ? (static_cast<float>(eff_r) / static_cast<float>(sys_ram_mb)) : 0.5f;
                    if (sys_ram_mb > 0 && r_ratio >= 0.88f) {
                        ImGui::TextColored(
                            colors.status_err,
                            "Внимание: %d / %llu МиБ (%.0f%%) — высокий риск срабатывания OOM-killer ОС!",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                    } else if (sys_ram_mb > 0 && r_ratio >= 0.72f) {
                        ImGui::TextColored(
                            colors.status_warn,
                            "Повышено: %d / %llu МиБ (%.0f%%) — возможен своп при открытом браузере.",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                    } else {
                        ImGui::TextColored(
                            colors.status_ok,
                            "Безопасно: %d / %llu МиБ (%.0f%% ОЗУ системы)",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                    }
                });
                pref_row("Кэш загруженных чанков (МиБ)",
                         "Объём оперативной памяти под открытые чанки мира (ручной ввод в МиБ).", [&]() {
                    int cache_val = state.settings.world_cache_mb;
                    if (ImGui::InputInt("##PrefCacheInput", &cache_val, 256, 1024)) {
                        state.settings.world_cache_mb = std::clamp(cache_val, 128, 262144);
                        state.apply_settings_to_runtime();
                    }
                    const float ratio = (sys_ram_mb > 0)
                        ? (static_cast<float>(state.settings.world_cache_mb) / static_cast<float>(sys_ram_mb))
                        : 0.2f;
                    const ImVec4 c_col = (ratio > 0.65f) ? colors.status_err
                                       : (ratio > 0.45f) ? colors.status_warn : colors.status_ok;
                    ImGui::TextColored(c_col, "%.2f ГиБ (%.0f%% от ОЗУ системы)",
                                       static_cast<double>(state.settings.world_cache_mb) / 1024.0,
                                       ratio * 100.0f);
                });
                pref_row("Бюджет истории Undo/Redo (МиБ)",
                         "0 = автоматически (20% от бюджета ОЗУ). Последний шаг Undo сохраняется всегда.", [&]() {
                    int undo_val = state.settings.undo_budget_mb;
                    if (ImGui::InputInt("##PrefUndoInput", &undo_val, 128, 512)) {
                        state.settings.undo_budget_mb = std::clamp(undo_val, 0, 131072);
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.undo_budget_mb == 0) {
                        ImGui::TextDisabled("Авто (~%llu МиБ)",
                                            static_cast<unsigned long long>(
                                                std::clamp<std::uint64_t>(state.safe_rss_budget_bytes / 5ULL,
                                                                          128ULL * 1024ULL * 1024ULL,
                                                                          2048ULL * 1024ULL * 1024ULL) /
                                                (1024ULL * 1024ULL)));
                    } else {
                        ImGui::TextDisabled("Ручной лимит: %d МиБ", state.settings.undo_budget_mb);
                    }
                });
                ImGui::EndTable();
            }

            // Раздел 3: Процессор и 3D-стриминг
            ImGui::Spacing();
            ImGui::SeparatorText("Процессор (CPU) и параметры 3D-прогрузки");
            if (begin_pref_table("##Pref3dTbl")) {
                pref_row("Потоки обработки (CPU)",
                         "0 = автоматически по ядрам CPU. Можно ввести любое число потоков вручную.", [&]() {
                    int thr = state.settings.worker_threads;
                    if (ImGui::InputInt("##PrefThreadsInput", &thr, 1, 4)) {
                        state.settings.worker_threads = std::clamp(thr, 0, 128);
                    }
                    if (state.settings.worker_threads > static_cast<int>(hw_threads)) {
                        ImGui::TextColored(colors.status_warn,
                                           "Больше логических ядер (%u) — может вызывать лишние переключения контекста.",
                                           hw_threads);
                    } else {
                        ImGui::TextDisabled("Логических ядер CPU: %u (активно: %u)",
                                            hw_threads, state.resolved_worker_thread_count());
                    }
                });
                pref_row("Радиус 3D-прогрузки вокруг камеры",
                         "Сколько чанков загружать в каждую сторону от камеры (4..128 чанков).", [&]() {
                    if (ImGui::InputInt("##PrefRadiusInput", &state.settings.default_stream_radius, 2, 8)) {
                        state.settings.default_stream_radius = std::clamp(state.settings.default_stream_radius, 4, 128);
                        state.stream_radius_chunks = state.settings.default_stream_radius;
                    }
                });
                pref_row("Авто-переход в режим «Только поверхность»",
                         "Если в 3D грузится больше N чанков, пропускать глубокие подземелья ради скорости (0 = выключен).", [&]() {
                    if (ImGui::InputInt("##PrefSurfThrInput", &state.settings.auto_surface_threshold_chunks, 100, 500)) {
                        state.settings.auto_surface_threshold_chunks =
                            std::clamp(state.settings.auto_surface_threshold_chunks, 0, 16384);
                    }
                });
                pref_row("Скрывать закрытые пещеры (> 64 чанков)",
                         "Отсекает замкнутые подземные полости, невидимые снаружи (ускоряет 3D в 3-5 раз).", [&]() {
                    if (ImGui::Checkbox("Включено##PrefCaves", &state.settings.auto_cull_caves)) {
                        state.stream_cull_caves_auto = state.settings.auto_cull_caves;
                    }
                });
                pref_row("Цветные блоки без client.jar",
                         "Если не выбран client.jar, показывать естественные цвета блоков вместо фиолетовых заглушек.", [&]() {
                    if (ImGui::Checkbox("Включено##PrefColorize", &state.settings.colorize_without_client_jar)) {
                        state.mesh_options.colorize_missing_blocks = state.settings.colorize_without_client_jar;
                    }
                });
                ImGui::EndTable();
            }

            // Раздел 4: Дисплей, VSync и загрузка мира
            ImGui::Spacing();
            ImGui::SeparatorText("Дисплей (VSync / FPS) и открытие миров");
            if (begin_pref_table("##PrefDisplayTbl")) {
                pref_row("Вертикальная синхронизация (VSync)",
                         "Устраняет горизонтальные полосы и разрывы кадров (screen tearing) при движении камеры.", [&]() {
                    static constexpr const char* kVsyncLabels[] = {
                        "Выкл (Immediate — возможны разрывы)",
                        "VSync / FIFO (без разрывов — рекомендуется)",
                        "Mailbox (тройная буферизация, низкая задержка)",
                    };
                    const int cur = std::clamp(state.settings.vsync_mode, 0, 2);
                    if (ImGui::BeginCombo("##PrefVsyncCombo", kVsyncLabels[cur])) {
                        for (int i = 0; i < 3; ++i) {
                            const bool sel = (cur == i);
                            if (ImGui::Selectable(kVsyncLabels[i], sel)) {
                                state.settings.vsync_mode = i;
                                state.request_swapchain_sync = true;
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::TextDisabled("Активный режим Swapchain: %s", state.active_present_mode_label.c_str());
                });
                pref_row("Ограничение FPS",
                         "0 = автоматически по частоте монитора (при VSync). Можно задать ручной лимит (30..360 FPS).", [&]() {
                    int fps = state.settings.max_fps;
                    if (ImGui::InputInt("##PrefMaxFps", &fps, 15, 60)) {
                        state.settings.max_fps = std::clamp(fps, 0, 360);
                    }
                    if (ImGui::SmallButton("Авто##Fps0")) state.settings.max_fps = 0;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("60##Fps60")) state.settings.max_fps = 60;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("120##Fps120")) state.settings.max_fps = 120;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("144##Fps144")) state.settings.max_fps = 144;
                });
                pref_row("Автозагрузка 2D/3D при открытии мира",
                         "Выключено по умолчанию: не запускает холостой рендер сразу при открытии, чтобы огромные карты открывались мгновенно.", [&]() {
                    ImGui::Checkbox("Сразу запускать рендер 2D/3D при открытии##PrefAutoLoadView",
                                    &state.settings.auto_load_view_on_open);
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 3) {
            ImGui::SeparatorText("Защита миров и ресурса SSD");
            if (begin_pref_table("##PrefSsdTbl")) {
                pref_row("Режим безопасной копии мира",
                         "Не ставит session.lock на исходный мир и по умолчанию предлагает сохранять правки в отдельную копию.", [&]() {
                    if (ImGui::Checkbox("Защищать исходный мир##PrefSafeCopy", &state.settings.safe_world_copy_mode)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Копирование мира без износа SSD",
                         "Использует CoW Reflink / Hardlink для нетронутых файлов .mca (0 Б записи на SSD; изменённые регионы пишутся атомарно в новые файлы).", [&]() {
                    if (ImGui::Checkbox("Reflink / Hardlink для нетронутых файлов##PrefZeroCopy",
                                        &state.settings.world_copy_zero_write)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Инкрементальный автосейв",
                         "Переиспользует уже сохранённые неизменённые чанки между версиями автосохранения (экономит SSD).", [&]() {
                    if (ImGui::Checkbox("Писать только изменившиеся чанки##PrefIncAuto",
                                        &state.settings.incremental_autosave)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Однократный бэкап регионов (.mmep.bak)",
                         "Создаёт .mmep.bak один раз до первой правки и не перезаписывает его повторно при каждом Ctrl+S.", [&]() {
                    if (ImGui::Checkbox("Не перезаписывать существующий .mmep.bak##PrefOneBak",
                                        &state.settings.reuse_existing_region_backup)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Записано на диск за сессию",
                         "Суммарный объём данных, записанных ядром MMEP на накопитель с момента запуска.", [&]() {
                    const double mb = static_cast<double>(mmep::io::session_bytes_written()) / (1024.0 * 1024.0);
                    ImGui::Text("%.2f МиБ", mb);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Сбросить счётчик##ResetSsd")) {
                        mmep::io::reset_session_bytes_written();
                    }
                });
                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Автосохранение, пути и журнал");
            if (begin_pref_table("##PrefFilesTbl")) {
                pref_row("Фоновое автосохранение",
                         "Пишет изолированный снимок только если в мире появились новые несохранённые правки.", [&]() {
                    if (ImGui::Checkbox("Включено##PrefAutoEn", &state.autosave_enabled)) {
                        state.settings.autosave_enabled = state.autosave_enabled;
                    }
                });
                pref_row("Интервал автосохранения", "Периодичность записи снимка при наличии правок (1..60 мин).", [&]() {
                    int mins = std::max(1, state.autosave_interval_sec / 60);
                    if (ImGui::InputInt("##PrefAutoMin", &mins, 1, 5)) {
                        mins = std::clamp(mins, 1, 60);
                        state.autosave_interval_sec = mins * 60;
                        state.settings.autosave_interval_min = mins;
                    }
                });
                pref_row("Хранить версий на мир", "Кольцевой буфер снимков для восстановления.", [&]() {
                    if (ImGui::InputInt("##PrefAutoVer", &state.autosave_max_versions, 1, 2)) {
                        state.autosave_max_versions = std::clamp(state.autosave_max_versions, 1, 20);
                        state.settings.autosave_max_versions = state.autosave_max_versions;
                    }
                });
                pref_row("Подробные отладочные логи",
                         "Выключено по умолчанию (логи буферизуются раз в 3 сек для экономии SSD).", [&]() {
                    if (ImGui::Checkbox("Расширенное логирование##PrefVerbose", &state.settings.verbose_debug_logs)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("client.jar по умолчанию", "Автоматически подключается при запуске программы.", [&]() {
                    const float btn_w = 88.0f;
                    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - btn_w - 6.0f));
                    input_text_std("##PrefClientJar", state.settings.default_vanilla_client_jar);
                    ImGui::SameLine();
                    if (ImGui::Button("Обзор...##PrefJarBtn", ImVec2(btn_w, 0.0f))) {
                        open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                    }
                });
                pref_row("Папка автосохранений", "Оставьте пустым для стандартной системной папки.", [&]() {
                    input_text_std("##PrefAutosaveDir", state.settings.autosave_custom_dir);
                });
                pref_row("Запоминать общие моды при запуске",
                         "Восстанавливать глобальный стек модов и ресурспаков при следующем запуске.", [&]() {
                    ImGui::Checkbox("Включено##PrefRemMods", &state.settings.remember_mods_on_startup);
                });
                ImGui::EndTable();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("Файл настроек: %s",
                                mmep::io::path_to_utf8(resolve_settings_file_path()).c_str());
        } else {
            ImGui::SeparatorText("Назначаемые горячие клавиши");
            ImGui::TextDisabled("Нажмите на кнопку клавиши, чтобы назначить новую (Esc — отмена).");
            ImGui::Spacing();

            struct KeyActionRow {
                const char* label;
                int* target;
            };
            KeyActionRow rows[] = {
                {"Подъём камеры вверх (+Y)", &state.settings.keys.fly_up},
                {"Спуск камеры вниз (-Y)", &state.settings.keys.fly_down},
                {"Переключить режим ходьбы / полёта", &state.settings.keys.toggle_walk_physics},
                {"Фокус камеры (блок под курсором / Shift — выделение)", &state.settings.keys.focus_selection},
                {"Переключить режим вьюпорта (2D / 3D / 2.5D)", &state.settings.keys.cycle_viewport_mode},
                {"Инструмент «Выделение»", &state.settings.keys.tool_select},
                {"Пипетка (взять блок и биом под курсором)", &state.settings.keys.tool_eyedropper},
                {"Уменьшить радиус кисти", &state.settings.keys.brush_smaller},
                {"Увеличить радиус кисти", &state.settings.keys.brush_larger},
                {"Открыть командную строку (/tp, /gm)", &state.settings.keys.open_command_bar},
                {"Показать/скрыть рамку кадра HD PNG", &state.settings.keys.toggle_hd_frame},
                {"Удалить блок под курсором", &state.settings.keys.delete_selection},
            };
            constexpr int kRowCount = static_cast<int>(sizeof(rows) / sizeof(rows[0]));

            // Захват нажатой клавиши при активном переназначении
            if (state.rebinding_key_action >= 0 && state.rebinding_key_action < kRowCount) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    state.rebinding_key_action = -1;
                } else {
                    for (int k = static_cast<int>(ImGuiKey_NamedKey_BEGIN);
                         k < static_cast<int>(ImGuiKey_NamedKey_END);
                         ++k) {
                        const ImGuiKey key = static_cast<ImGuiKey>(k);
                        if (key == ImGuiKey_Escape ||
                            key == ImGuiKey_LeftCtrl || key == ImGuiKey_RightCtrl ||
                            key == ImGuiKey_LeftShift || key == ImGuiKey_RightShift ||
                            key == ImGuiKey_LeftAlt || key == ImGuiKey_RightAlt ||
                            key == ImGuiKey_LeftSuper || key == ImGuiKey_RightSuper ||
                            key >= ImGuiKey_MouseLeft) {
                            continue;
                        }
                        if (ImGui::IsKeyPressed(key, false)) {
                            *rows[state.rebinding_key_action].target = k;
                            state.rebinding_key_action = -1;
                            state.save_settings();
                            break;
                        }
                    }
                }
            }

            if (ImGui::BeginTable(
                    "##RebindKeymapTable",
                    2,
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthStretch, 1.8f);
                ImGui::TableSetupColumn("Клавиша", ImGuiTableColumnFlags_WidthFixed, 170.0f);
                ImGui::TableHeadersRow();

                for (int i = 0; i < kRowCount; ++i) {
                    ImGui::TableNextRow();
                    ImGui::PushID(i + 200);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextWrapped("%s", rows[i].label);

                    ImGui::TableSetColumnIndex(1);
                    const bool listening = (state.rebinding_key_action == i);
                    if (listening) {
                        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                        if (ImGui::Button("Нажмите клавишу...", ImVec2(-1.0f, 0.0f))) {
                            state.rebinding_key_action = -1;
                        }
                        ImGui::PopStyleColor(2);
                    } else {
                        char btn_lbl[64];
                        std::snprintf(btn_lbl, sizeof(btn_lbl), "%s##KeyBtn", key_display_name(*rows[i].target));
                        const float clear_w = 26.0f;
                        if (ImGui::Button(btn_lbl, ImVec2(std::max(60.0f, ImGui::GetContentRegionAvail().x - clear_w - 4.0f), 0.0f))) {
                            state.rebinding_key_action = i;
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::Button("×##ClearKey", ImVec2(clear_w, 0.0f))) {
                            *rows[i].target = static_cast<int>(ImGuiKey_None);
                            state.save_settings();
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Отключить эту горячую клавишу");
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            ImGui::Spacing();
            if (draw_icon_small_button(UiIcon::Refresh, "Сбросить все клавиши по умолчанию", colors)) {
                state.settings.keys = KeyBindings{};
                state.rebinding_key_action = -1;
                state.save_settings();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Системные комбинации");
            ImGui::TextDisabled("Ctrl+O — открыть мир  •  Ctrl+S — сохранить  •  Ctrl+Z/Y — отмена/повтор");
            ImGui::TextDisabled("Ctrl+C/X/V — буфер обмена  •  Ctrl+M — моды  •  Ctrl+, — настройки  •  Esc — стоп");
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (draw_icon_button(UiIcon::Save, "Сохранить и закрыть", colors, true, ImVec2(195.0f, 0.0f))) {
        state.rebinding_key_action = -1;
        state.apply_settings_to_runtime();
        state.save_settings();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (draw_icon_button(UiIcon::Refresh, "Сбросить по умолчанию", colors, false, ImVec2(205.0f, 0.0f))) {
        const auto kept_recents = state.settings.recent_worlds;
        const auto kept_jar = state.settings.default_vanilla_client_jar;
        const auto kept_mods = state.settings.saved_mods;
        const auto kept_rps = state.settings.saved_resource_packs;
        state.settings = UserSettings{};
        state.settings.recent_worlds = kept_recents;
        state.settings.default_vanilla_client_jar = kept_jar;
        state.settings.saved_mods = kept_mods;
        state.settings.saved_resource_packs = kept_rps;
        state.rebinding_key_action = -1;
        state.apply_settings_to_runtime();
        apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
        state.save_settings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Закрыть", ImVec2(95.0f, 0.0f))) {
        state.rebinding_key_action = -1;
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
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
    if (io.WantTextInput) {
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
        {"Sponge Schematic (.schem)", "schem"},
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

    switch (action) {
        case DialogAction::OpenWorldFolder:
        case DialogAction::ScanInstanceFolder:
        case DialogAction::AddModsFolder:
        case DialogAction::AddResourcePackFolder:
        case DialogAction::SaveWorldCopyFolder:
        case DialogAction::AddLocalModsFolder:
            SDL_ShowOpenFolderDialog(on_sdl_dialog_completed, ctx, window, nullptr, false);
            break;

        case DialogAction::AddModFile:
        case DialogAction::AddLocalModFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, true);
            break;

        case DialogAction::SelectVanillaJar:
        case DialogAction::AddResourcePackFile:
        case DialogAction::AddLocalResourcePackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, false);
            break;

        case DialogAction::LoadProfileJson:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, nullptr, false);
            break;

        case DialogAction::SaveProfileJson:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, "mmep_profile.json");
            break;

        case DialogAction::SaveMmepProjectFile:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kMmepFilters, 2, "world.mmep");
            break;

        case DialogAction::LoadMmepProjectFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kMmepFilters, 2, nullptr, false);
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

        case DialogAction::ExportIndevPng:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kPngFilters, 1, "mmep_indev_hd.png");
            break;

        case DialogAction::ImportMrpackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kMrpackFilters, 2, nullptr, false);
            break;

        case DialogAction::ImportSchemFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kSchemFilters, 2, nullptr, false);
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
            case DialogAction::LoadProfileJson:
                state.load_asset_profile(ev.path);
                break;
            case DialogAction::ExportOutputFile:
                state.start_export_job(ev.path);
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
                    for (const auto& p : ev.paths) {
                        state.add_local_mod_source(p);
                    }
                } else {
                    state.add_local_mod_source(ev.path);
                }
                break;
            case DialogAction::AddLocalModsFolder:
                state.add_local_mods_from_directory(ev.path);
                break;
            case DialogAction::AddLocalResourcePackFile:
                state.add_local_resource_pack_source(ev.path);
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
                const bool has_ed_world = (state.session != nullptr && !state.session->is_read_only() && !non_stream_busy);
                if (ImGui::MenuItem("Последний сеанс", nullptr, false, has_ed_world)) {
                    state.recover_last_session();
                }
                if (ImGui::MenuItem("Автосохранение...", nullptr, false, has_ed_world)) {
                    state.show_recovery_browser_modal = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Сделать авто-снимок сейчас", nullptr, false, can_save)) {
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
            if (ImGui::MenuItem("Импортировать схематику (.schem)...", nullptr, false, !non_stream_busy)) {
                open_native_dialog(window, state, DialogAction::ImportSchemFile);
            }
            ImGui::Separator();

            const bool can_hd_png = (state.session != nullptr && !busy);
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
            if (ImGui::MenuItem("Импортировать схематику (.schem)...", nullptr, false, !non_stream_busy)) {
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

    // 3. Либо полноэкранный Photoshop-style «Старт», либо рабочее пространство активной карты
    if (state.active_doc_idx < 0 || state.session == nullptr) {
        draw_start_home_workspace(window, state, colors, work_pos, work_size);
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
            ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.21f, nullptr, &dock_main);
            ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.26f, nullptr, &dock_main);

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

    // 5. Модальные окна (Менеджер модов Prism, Настройки, Восстановление Blender, Подтверждение сохранения, О программе)
    draw_mods_manager_modal(window, state, colors);
    draw_preferences_modal(window, state, colors);
    draw_recovery_browser_modal(state, colors);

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

    if (state.show_autosave_restore_modal && state.pending_autosave_recovery.has_value()) {
        ImGui::OpenPopup("Найдено автосохранение");
        state.show_autosave_restore_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Найдено автосохранение",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        if (state.pending_autosave_recovery.has_value()) {
            const auto& entry = *state.pending_autosave_recovery;
            ImGui::TextColored(colors.status_warn, "Обнаружены несохранённые правки предыдущего сеанса.");
            ImGui::Spacing();
            ImGui::Text("Снимок    : %s", entry.kind_label.c_str());
            ImGui::Text("Измерение : %s", entry.info.dimension_id.c_str());
            ImGui::Text("Время     : %s", format_unix_datetime_local(entry.info.saved_at_unix).c_str());
            ImGui::Text("Чанков    : %zu", entry.info.chunks.size());
            ImGui::Spacing();
            ImGui::TextDisabled("Вы также можете в любой момент открыть все версии через «Файл → Восстановить».");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 1.0f));
            if (ImGui::Button("Восстановить", ImVec2(140.0f, 0.0f))) {
                state.restore_pending_autosave();
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopStyleColor(2);
            ImGui::SameLine();
            if (ImGui::Button("Все версии...", ImVec2(115.0f, 0.0f))) {
                ImGui::CloseCurrentPopup();
                state.show_recovery_browser_modal = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Удалить", ImVec2(90.0f, 0.0f))) {
                state.discard_pending_autosave();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Позже", ImVec2(75.0f, 0.0f))) {
                ImGui::CloseCurrentPopup();
            }
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_unsaved_close_tab_modal) {
        ImGui::OpenPopup("Несохранённые изменения во вкладке");
        state.show_unsaved_close_tab_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Несохранённые изменения во вкладке",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const int idx = state.pending_close_doc_idx;
        if (idx >= 0 && idx < static_cast<int>(state.open_docs.size())) {
            const auto& doc = *state.open_docs[static_cast<std::size_t>(idx)];
            const std::size_t dirty = state.doc_dirty_chunk_count(idx);
            ImGui::TextColored(
                colors.status_warn,
                "Во вкладке «%s» есть несохранённые правки (%zu ч.).",
                doc.display_name.c_str(),
                dirty);
            ImGui::TextDisabled("При закрытии без сохранения правки останутся в авто-снимке восстановления (quit).");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (draw_icon_button(UiIcon::Save, "Сохранить и закрыть", colors, true, ImVec2(185.0f, 0.0f))) {
                state.save_doc_tab_and_close(idx);
                state.pending_close_doc_idx = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Закрыть без сохранения", ImVec2(185.0f, 0.0f))) {
                state.close_doc_tab(idx);
                state.pending_close_doc_idx = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Отмена", ImVec2(95.0f, 0.0f))) {
                state.pending_close_doc_idx = -1;
                ImGui::CloseCurrentPopup();
            }
        } else {
            state.pending_close_doc_idx = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (state.show_unsaved_exit_modal) {
        ImGui::OpenPopup("Несохранённые изменения при выходе");
        state.show_unsaved_exit_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Несохранённые изменения при выходе",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::size_t total_dirty = state.total_dirty_chunk_count();
        ImGui::TextColored(
            colors.status_warn,
            "Есть несохранённые правки (%zu чанков).",
            total_dirty);
        for (int i = 0; i < static_cast<int>(state.open_docs.size()); ++i) {
            const std::size_t d = state.doc_dirty_chunk_count(i);
            if (d > 0) {
                ImGui::BulletText(
                    "%s — %zu ч.",
                    state.open_docs[static_cast<std::size_t>(i)]->display_name.c_str(),
                    d);
            }
        }
        ImGui::Spacing();
        ImGui::TextDisabled("При выходе без сохранения будет создан quit-снимок для «Файл → Восстановить».");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (draw_icon_button(UiIcon::Save, "Сохранить всё и выйти", colors, true, ImVec2(195.0f, 0.0f))) {
            if (state.save_all_unsaved_docs()) {
                state.force_exit_confirmed = true;
                keep_running = false;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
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
        ImGui::Text("MMEP - 3D World Editor & Exporter (v0.0.1)");
        ImGui::TextDisabled("Лицензия ядра: MPL-2.0 (независимая реализация на C++20) | Blender-аддон: GPL-3.0-or-later");
        ImGui::TextDisabled("Графический бэкенд: SDL3 + SDL_GPU (%s)", state.active_gpu_driver.c_str());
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

    return keep_running;
}

} // namespace mmep::desktop
