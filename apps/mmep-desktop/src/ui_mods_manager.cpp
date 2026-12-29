// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_mods_manager.hpp"

#include "ui_icons.hpp"
#include "ui_layout.hpp"
#include "ui_layout_internal.hpp"
#include "ui_panels.hpp"

#include "mmep/io/path_utf8.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>

namespace mmep::desktop {
namespace {

int mod_str_resize_cb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

bool input_text_mod(const char* label, std::string& str, ImGuiInputTextFlags flags = 0) {
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(label, str.data(), str.capacity() + 1, flags, mod_str_resize_cb, &str);
}

bool icontains(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    auto it = std::search(
        hay.begin(),
        hay.end(),
        needle.begin(),
        needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != hay.end();
}

ImU32 loader_badge_color(std::string_view loader) noexcept {
    if (loader == "Fabric")       return IM_COL32(218, 198, 152, 255);
    if (loader == "Forge")        return IM_COL32(216, 146, 82, 255);
    if (loader == "NeoForge")     return IM_COL32(114, 178, 232, 255);
    if (loader == "Quilt")        return IM_COL32(182, 134, 230, 255);
    if (loader == "ResourcePack") return IM_COL32(118, 200, 140, 255);
    return IM_COL32(170, 176, 188, 255);
}

std::string format_file_size(std::uint64_t bytes) {
    char buf[32];
    if (bytes == 0) {
        return "--";
    }
    if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f МиБ", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.0f КиБ", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu Б", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

void format_compact_dl(char* buf, std::size_t sz, std::uint64_t count) {
    if (count >= 1'000'000ULL) {
        std::snprintf(buf, sz, "%.1fM", static_cast<double>(count) / 1'000'000.0);
    } else if (count >= 1'000ULL) {
        std::snprintf(buf, sz, "%.1fK", static_cast<double>(count) / 1'000.0);
    } else {
        std::snprintf(buf, sz, "%llu", static_cast<unsigned long long>(count));
    }
}

void open_parent_folder_os(const std::filesystem::path& file_path, AppState& state) {
    if (file_path.empty()) return;
    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::is_directory(file_path, ec) ? file_path : file_path.parent_path();
    (void)open_path_in_os(dir, &state);
}

void draw_mods_tab_prism(SDL_Window* window, AppState& state, const UiColors& colors, float body_h) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();
    const float actions_w = 200.0f;
    const float table_area_w = std::max(260.0f, ImGui::GetContentRegionAvail().x - actions_w - 10.0f);

    // Левая/основная область: строка поиска + таблица модов + карточка деталей выбранного мода
    if (ImGui::BeginChild("##PrismModsLeft", ImVec2(table_area_w, body_h), ImGuiChildFlags_None)) {
        // Поиск + сводка
        const ImVec2 ic_pos = ImGui::GetCursorScreenPos();
        draw_ui_icon(
            ImGui::GetWindowDrawList(),
            ImVec2(ic_pos.x + 2.0f, ic_pos.y + 4.0f),
            15.0f,
            UiIcon::Search,
            ImGui::ColorConvertFloat4ToU32(colors.text_muted));
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22.0f);
        ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 190.0f));
        input_text_mod("##ModSearchInput", state.mod_list_filter);
        if (state.mod_list_filter.empty() && !ImGui::IsItemActive()) {
            const ImVec2 r0 = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                "Фильтр модов (название, ID, файл)...");
        }

        std::size_t enabled_cnt = 0;
        for (const auto& m : state.asset_profile.mods) {
            if (m.enabled) ++enabled_cnt;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Вкл: %zu / %zu | VFS: %zu",
                            enabled_cnt,
                            state.asset_profile.mods.size(),
                            state.vfs_indexed_files);

        // Строка фильтров: статус + загрузчик
        {
            static constexpr const char* kStLabels[] = {"Все", "Вкл", "Выкл", "С ассетами"};
            for (int si = 0; si < 4; ++si) {
                if (si > 0) ImGui::SameLine(0.0f, 3.0f);
                const bool act = (state.mod_status_filter == si);
                if (act) {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                char lbl[40];
                std::snprintf(lbl, sizeof(lbl), "%s##ModStChip_%d", kStLabels[si], si);
                if (ImGui::SmallButton(lbl)) {
                    state.mod_status_filter = si;
                }
                if (act) ImGui::PopStyleColor(4);
            }
            ImGui::SameLine(0.0f, 10.0f);
            static constexpr const char* kLdFilter[] = {"Загрузчик: Все", "Fabric", "Forge", "NeoForge", "Quilt"};
            ImGui::SetNextItemWidth(138.0f);
            ImGui::Combo("##ModLdFilterCombo", &state.mod_loader_filter, kLdFilter, 5);
            if (!state.mod_list_filter.empty() || state.mod_status_filter != 0 || state.mod_loader_filter != 0) {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Сброс##ModFiltersReset")) {
                    state.mod_list_filter.clear();
                    state.mod_status_filter = 0;
                    state.mod_loader_filter = 0;
                }
            }
        }

        ImGui::Spacing();
        const float detail_h = 84.0f;
        const float list_h = std::max(140.0f, ImGui::GetContentRegionAvail().y - detail_h - 8.0f);

        int toggle_idx = -1;
        bool toggle_val = false;

        if (ImGui::BeginTable(
                "##PrismModsTable",
                5,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, list_h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("##En", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, 30.0f);
            ImGui::TableSetupColumn("Мод", ImGuiTableColumnFlags_WidthStretch, 2.4f);
            ImGui::TableSetupColumn("Версия", ImGuiTableColumnFlags_WidthFixed, 96.0f);
            ImGui::TableSetupColumn("Загрузчик", ImGuiTableColumnFlags_WidthFixed, 82.0f);
            ImGui::TableSetupColumn("Размер", ImGuiTableColumnFlags_WidthFixed, 72.0f);
            ImGui::TableHeadersRow();

            if (state.asset_profile.mods.empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("Локальные моды ещё не добавлены. Нажмите «+ Добавить файлы...» или «+ Папка mods» справа.");
            } else {
                for (std::size_t i = 0; i < state.asset_profile.mods.size(); ++i) {
                    const auto& mod = state.asset_profile.mods[i];
                    const ModFileMetadata& meta = state.mod_meta_cache.get(mod.path);
                    const std::string& shown_name =
                        meta.display_name.empty() ? mod.display_name : meta.display_name;

                    if (!state.mod_list_filter.empty() &&
                        !icontains(shown_name, state.mod_list_filter) &&
                        !icontains(meta.mod_id, state.mod_list_filter) &&
                        !icontains(mod.display_name, state.mod_list_filter) &&
                        !icontains(meta.loader, state.mod_list_filter)) {
                        continue;
                    }
                    if (state.mod_status_filter == 1 && !mod.enabled) continue;
                    if (state.mod_status_filter == 2 && mod.enabled) continue;
                    if (state.mod_status_filter == 3 && meta.model_count == 0 && meta.texture_count == 0) continue;
                    if (state.mod_loader_filter == 1 && !icontains(meta.loader, "fabric")) continue;
                    if (state.mod_loader_filter == 2 && (!icontains(meta.loader, "forge") || icontains(meta.loader, "neoforge"))) continue;
                    if (state.mod_loader_filter == 3 && !icontains(meta.loader, "neoforge")) continue;
                    if (state.mod_loader_filter == 4 && !icontains(meta.loader, "quilt")) continue;

                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));

                    // Колонка 0: Чекбокс Вкл/Выкл
                    ImGui::TableSetColumnIndex(0);
                    bool en = mod.enabled;
                    ImGui::BeginDisabled(non_stream_busy);
                    if (ImGui::Checkbox("##EnChk", &en)) {
                        toggle_idx = static_cast<int>(i);
                        toggle_val = en;
                    }
                    ImGui::EndDisabled();

                    // Колонка 1: Реальная иконка мода (или загрузчика) + название мода
                    ImGui::TableSetColumnIndex(1);
                    const bool sel = (state.selected_mod_idx == static_cast<int>(i));
                    const ImVec2 cell_p = ImGui::GetCursorScreenPos();
                    const ImTextureID mod_tex = state.thumbnails.get_pack_icon(mod.path);
                    if (mod_tex != 0) {
                        ImGui::GetWindowDrawList()->AddImageRounded(
                            mod_tex,
                            ImVec2(cell_p.x + 1.0f, cell_p.y + 1.0f),
                            ImVec2(cell_p.x + 18.0f, cell_p.y + 18.0f),
                            ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                            mod.enabled ? IM_COL32_WHITE : IM_COL32(180, 180, 180, 160),
                            3.0f);
                    } else {
                        const ImU32 ic_col = mod.enabled
                            ? loader_badge_color(meta.loader)
                            : ImGui::ColorConvertFloat4ToU32(colors.text_muted);
                        draw_ui_icon(
                            ImGui::GetWindowDrawList(),
                            ImVec2(cell_p.x + 2.0f, cell_p.y + 2.0f),
                            15.0f,
                            UiIcon::ModPuzzle,
                            ic_col);
                    }
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 23.0f);
                    if (!mod.enabled) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                    }
                    const std::string row_label = shown_name + "##modrow_" + std::to_string(i);
                    if (ImGui::Selectable(row_label.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns)) {
                        state.selected_mod_idx = static_cast<int>(i);
                    }
                    if (!mod.enabled) {
                        ImGui::PopStyleColor();
                    }

                    // Колонка 2: Версия
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextDisabled("%s", meta.version.empty() ? "--" : meta.version.c_str());

                    // Колонка 3: Загрузчик
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextColored(
                        ImGui::ColorConvertU32ToFloat4(loader_badge_color(meta.loader)),
                        "%s",
                        meta.loader.c_str());

                    // Колонка 4: Размер
                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextDisabled("%s", format_file_size(meta.file_size_bytes).c_str());

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }

        if (toggle_idx >= 0) {
            state.set_mod_enabled(static_cast<std::size_t>(toggle_idx), toggle_val);
        }

        // Нижняя карточка описания выбранного мода (как в Prism Launcher!)
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
        if (ImGui::BeginChild("##ModDetailBox", ImVec2(0.0f, detail_h), ImGuiChildFlags_Borders)) {
            if (state.selected_mod_idx >= 0 &&
                state.selected_mod_idx < static_cast<int>(state.asset_profile.mods.size())) {
                const auto& mod = state.asset_profile.mods[static_cast<std::size_t>(state.selected_mod_idx)];
                const ModFileMetadata& meta = state.mod_meta_cache.get(mod.path);
                ImGui::TextUnformatted(meta.display_name.empty() ? mod.display_name.c_str() : meta.display_name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled(
                    "(%s | файл: %s | моделей: %zu, текстур: %zu)",
                    meta.mod_id.empty() ? meta.loader.c_str() : meta.mod_id.c_str(),
                    mod.display_name.c_str(),
                    meta.model_count,
                    meta.texture_count);
                if (!meta.authors.empty()) {
                    ImGui::TextDisabled("Авторы: %s", meta.authors.c_str());
                }
                if (!meta.description.empty()) {
                    ImGui::TextWrapped("%s", meta.description.c_str());
                } else {
                    ImGui::TextDisabled("Путь: %s", mmep::io::path_to_utf8(mod.path).c_str());
                }
            } else {
                ImGui::TextDisabled("Выберите мод в таблице выше, чтобы увидеть версию, авторов, ассеты и путь.");
                ImGui::TextDisabled("Любые локальные .jar / .zip загружаются свободно, без проверок хэшей и подписей.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);

    // Правая вертикальная панель действий (в стиле Prism Launcher!)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
    if (ImGui::BeginChild("##PrismModsActions", ImVec2(actions_w, body_h), ImGuiChildFlags_Borders)) {
        ImGui::BeginDisabled(non_stream_busy);

        if (draw_icon_button(UiIcon::Plus, "Добавить файлы...", colors, true, ImVec2(-1.0f, 30.0f))) {
            open_native_dialog(window, state, DialogAction::AddModFile);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Выбрать один или сразу несколько локальных .jar / .zip файлов без проверки хэшей");
        }
        if (draw_icon_button(UiIcon::Folder, "Добавить папку mods", colors, false, ImVec2(-1.0f, 28.0f))) {
            open_native_dialog(window, state, DialogAction::AddModsFolder);
        }
        if (draw_icon_button(UiIcon::DownloadCloud, "Скачать с Modrinth", colors, false, ImVec2(-1.0f, 28.0f))) {
            state.modrinth.project_type = mmep::net::ModrinthProjectType::Mod;
            state.modrinth.mount_into_session = false;
            state.mods_manager_tab = 4;
            if (state.modrinth.hits.empty()) {
                state.start_modrinth_search();
            }
        }
        if (draw_icon_button(UiIcon::InstanceBox, "Установить .mrpack", colors, false, ImVec2(-1.0f, 28.0f))) {
            open_native_dialog(window, state, DialogAction::ImportMrpackFile);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const bool has_mods = !state.asset_profile.mods.empty();
        const bool has_sel =
            (state.selected_mod_idx >= 0 &&
             state.selected_mod_idx < static_cast<int>(state.asset_profile.mods.size()));

        ImGui::BeginDisabled(!has_mods);
        if (draw_icon_button(UiIcon::Check, "Включить все", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.set_all_mods_enabled(true);
        }
        if (draw_icon_button(UiIcon::Stop, "Выключить все", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.set_all_mods_enabled(false);
        }
        if (draw_icon_button(UiIcon::Trash, "Очистить список", colors, false, ImVec2(-1.0f, 26.0f),
                             ImGui::ColorConvertFloat4ToU32(colors.status_warn))) {
            state.clear_all_mods();
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginDisabled(!has_sel || state.selected_mod_idx == 0);
        if (draw_icon_button(UiIcon::ArrowUp, "Поднять выше", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.move_mod(static_cast<std::size_t>(state.selected_mod_idx), -1);
        }
        ImGui::EndDisabled();

        ImGui::BeginDisabled(!has_sel || state.selected_mod_idx + 1 >= static_cast<int>(state.asset_profile.mods.size()));
        if (draw_icon_button(UiIcon::ArrowDown, "Опустить ниже", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.move_mod(static_cast<std::size_t>(state.selected_mod_idx), +1);
        }
        ImGui::EndDisabled();

        ImGui::BeginDisabled(!has_sel);
        if (draw_icon_button(UiIcon::Folder, "Открыть папку", colors, false, ImVec2(-1.0f, 26.0f))) {
            open_parent_folder_os(
                state.asset_profile.mods[static_cast<std::size_t>(state.selected_mod_idx)].path,
                state);
        }
        if (draw_icon_button(UiIcon::Trash, "Удалить мод", colors, false, ImVec2(-1.0f, 26.0f),
                             ImGui::ColorConvertFloat4ToU32(colors.status_err))) {
            const std::size_t rm = static_cast<std::size_t>(state.selected_mod_idx);
            state.remove_mod(rm);
            if (state.selected_mod_idx >= static_cast<int>(state.asset_profile.mods.size())) {
                state.selected_mod_idx = static_cast<int>(state.asset_profile.mods.size()) - 1;
            }
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (draw_icon_button(UiIcon::Save, "Сохранить профиль", colors, false, ImVec2(-1.0f, 26.0f))) {
            open_native_dialog(window, state, DialogAction::SaveProfileJson);
        }
        if (draw_icon_button(UiIcon::Folder, "Загрузить профиль", colors, false, ImVec2(-1.0f, 26.0f))) {
            open_native_dialog(window, state, DialogAction::LoadProfileJson);
        }

        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void draw_resource_packs_tab_prism(SDL_Window* window, AppState& state, const UiColors& colors, float body_h) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();
    const float actions_w = 200.0f;
    const float table_area_w = std::max(260.0f, ImGui::GetContentRegionAvail().x - actions_w - 10.0f);

    if (ImGui::BeginChild("##PrismRpLeft", ImVec2(table_area_w, body_h), ImGuiChildFlags_None)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Базовые текстуры:");
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::BeginDisabled(non_stream_busy);
        if (draw_icon_small_button(UiIcon::ResourcePack, "Современная Ванилла", colors, !state.use_programmer_art)) {
            state.toggle_programmer_art(false);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::ResourcePack, "Ванильный Programmer Art", colors, state.use_programmer_art)) {
            state.toggle_programmer_art(true);
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Верхние ресурспаки перекрывают нижние и применяются сразу к 3D и к экспорту.");

        // Поиск по списку ресурспаков
        {
            const ImVec2 ic_pos = ImGui::GetCursorScreenPos();
            draw_ui_icon(
                ImGui::GetWindowDrawList(),
                ImVec2(ic_pos.x + 2.0f, ic_pos.y + 4.0f),
                15.0f,
                UiIcon::Search,
                ImGui::ColorConvertFloat4ToU32(colors.text_muted));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22.0f);
            ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - (state.rp_list_filter.empty() ? 4.0f : 68.0f)));
            input_text_mod("##RpSearchInput", state.rp_list_filter);
            if (state.rp_list_filter.empty() && !ImGui::IsItemActive()) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                    ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                    "Поиск ресурспака (название, путь)...");
            }
            if (!state.rp_list_filter.empty()) {
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Сброс##RpSearchReset")) {
                    state.rp_list_filter.clear();
                }
            }
        }
        ImGui::Spacing();

        int toggle_idx = -1;
        bool toggle_val = false;

        if (ImGui::BeginTable(
                "##PrismRpTable",
                4,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, std::max(140.0f, ImGui::GetContentRegionAvail().y)))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("##En", ImGuiTableColumnFlags_WidthFixed, 30.0f);
            ImGui::TableSetupColumn("Ресурспак", ImGuiTableColumnFlags_WidthStretch, 2.2f);
            ImGui::TableSetupColumn("Текстур", ImGuiTableColumnFlags_WidthFixed, 76.0f);
            ImGui::TableSetupColumn("Размер", ImGuiTableColumnFlags_WidthFixed, 76.0f);
            ImGui::TableHeadersRow();

            if (state.asset_profile.resource_packs.empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("Ресурспаки не добавлены.");
            } else {
                for (std::size_t i = 0; i < state.asset_profile.resource_packs.size(); ++i) {
                    const auto& rp = state.asset_profile.resource_packs[i];
                    const ModFileMetadata& meta = state.mod_meta_cache.get(rp.path);
                    if (!state.rp_list_filter.empty() &&
                        !icontains(rp.display_name, state.rp_list_filter) &&
                        !icontains(mmep::io::path_to_utf8(rp.path), state.rp_list_filter)) {
                        continue;
                    }
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));

                    ImGui::TableSetColumnIndex(0);
                    bool en = rp.enabled;
                    ImGui::BeginDisabled(non_stream_busy);
                    if (ImGui::Checkbox("##RpEnChk", &en)) {
                        toggle_idx = static_cast<int>(i);
                        toggle_val = en;
                    }
                    ImGui::EndDisabled();

                    ImGui::TableSetColumnIndex(1);
                    const bool sel = (state.selected_rp_idx == static_cast<int>(i));
                    const ImVec2 cp = ImGui::GetCursorScreenPos();
                    const ImTextureID rp_tex = state.thumbnails.get_pack_icon(rp.path);
                    if (rp_tex != 0) {
                        ImGui::GetWindowDrawList()->AddImageRounded(
                            rp_tex,
                            ImVec2(cp.x + 1.0f, cp.y + 1.0f),
                            ImVec2(cp.x + 19.0f, cp.y + 19.0f),
                            ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                            rp.enabled ? IM_COL32_WHITE : IM_COL32(180, 180, 180, 160),
                            3.0f);
                    } else {
                        draw_ui_icon(
                            ImGui::GetWindowDrawList(),
                            ImVec2(cp.x + 2.0f, cp.y + 2.0f),
                            15.0f,
                            UiIcon::ResourcePack,
                            rp.enabled ? loader_badge_color("ResourcePack")
                                       : ImGui::ColorConvertFloat4ToU32(colors.text_muted));
                    }
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 24.0f);
                    if (ImGui::Selectable((rp.display_name + "##rprow_" + std::to_string(i)).c_str(),
                                          sel, ImGuiSelectableFlags_SpanAllColumns)) {
                        state.selected_rp_idx = static_cast<int>(i);
                    }

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextDisabled("%zu", meta.texture_count);

                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextDisabled("%s", meta.is_directory ? "Папка" : format_file_size(meta.file_size_bytes).c_str());

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        if (toggle_idx >= 0) {
            state.set_resource_pack_enabled(static_cast<std::size_t>(toggle_idx), toggle_val);
        }
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
    if (ImGui::BeginChild("##PrismRpActions", ImVec2(actions_w, body_h), ImGuiChildFlags_Borders)) {
        ImGui::BeginDisabled(non_stream_busy);
        if (draw_icon_button(UiIcon::Plus, "Добавить ZIP...", colors, true, ImVec2(-1.0f, 30.0f))) {
            open_native_dialog(window, state, DialogAction::AddResourcePackFile);
        }
        if (draw_icon_button(UiIcon::Folder, "Добавить папку", colors, false, ImVec2(-1.0f, 28.0f))) {
            open_native_dialog(window, state, DialogAction::AddResourcePackFolder);
        }
        if (draw_icon_button(UiIcon::DownloadCloud, "Modrinth паки", colors, false, ImVec2(-1.0f, 28.0f))) {
            state.open_modrinth_for_resource_packs(false);
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const bool has_sel =
            (state.selected_rp_idx >= 0 &&
             state.selected_rp_idx < static_cast<int>(state.asset_profile.resource_packs.size()));
        ImGui::BeginDisabled(!has_sel || state.selected_rp_idx == 0);
        if (draw_icon_button(UiIcon::ArrowUp, "Приоритет выше", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.move_resource_pack(static_cast<std::size_t>(state.selected_rp_idx), -1);
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!has_sel || state.selected_rp_idx + 1 >= static_cast<int>(state.asset_profile.resource_packs.size()));
        if (draw_icon_button(UiIcon::ArrowDown, "Приоритет ниже", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.move_resource_pack(static_cast<std::size_t>(state.selected_rp_idx), +1);
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!has_sel);
        if (draw_icon_button(UiIcon::Folder, "Открыть папку", colors, false, ImVec2(-1.0f, 26.0f))) {
            open_parent_folder_os(
                state.asset_profile.resource_packs[static_cast<std::size_t>(state.selected_rp_idx)].path, state);
        }
        if (draw_icon_button(UiIcon::Trash, "Удалить пак", colors, false, ImVec2(-1.0f, 26.0f),
                             ImGui::ColorConvertFloat4ToU32(colors.status_err))) {
            state.remove_resource_pack(static_cast<std::size_t>(state.selected_rp_idx));
            if (state.selected_rp_idx >= static_cast<int>(state.asset_profile.resource_packs.size())) {
                state.selected_rp_idx = static_cast<int>(state.asset_profile.resource_packs.size()) - 1;
            }
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void draw_client_jar_tab_prism(SDL_Window* window, AppState& state, const UiColors& colors) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();

    bool mj_busy = false;
    std::string mj_stage;
    std::uint64_t mj_now = 0;
    std::uint64_t mj_total = 0;
    {
        std::lock_guard lock(state.mojang.mutex);
        mj_busy = state.mojang.running;
        mj_stage = state.mojang.stage;
        mj_now = state.mojang.progress_now;
        mj_total = state.mojang.progress_total;
    }

    ImGui::SeparatorText("Активный клиент Minecraft (текстуры и модели блоков)");

    if (state.has_vanilla_client_loaded()) {
        ImGui::TextColored(colors.status_ok, "Подключён: %s",
                           mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar).c_str());
        ImGui::SameLine();
        if (draw_icon_small_button(UiIcon::Folder, "Папка##OpenJarFolder", colors)) {
            open_parent_folder_os(state.asset_profile.vanilla_client_jar, state);
        }
    } else {
        ImGui::TextColored(colors.status_warn,
                           "client.jar не выбран — в 3D отображаются цветные блоки без текстур.");
    }
    ImGui::TextDisabled("Индексировано файлов VFS: %zu | Блоков в каталоге: %zu",
                        state.vfs_indexed_files,
                        state.vfs_block_ids.size());
    ImGui::Spacing();

    ImGui::BeginDisabled(non_stream_busy || mj_busy);
    if (draw_icon_button(UiIcon::JavaJar, "Выбрать client.jar на диске...", colors, true, ImVec2(245.0f, 28.0f))) {
        open_native_dialog(window, state, DialogAction::SelectVanillaJar);
    }
    ImGui::SameLine();
    if (draw_icon_button(UiIcon::Refresh, "Пересканировать", colors, false, ImVec2(150.0f, 28.0f))) {
        state.discovered_client_jars = discover_local_client_jars(state.settings.custom_launcher_dirs);
        state.discovered_programmer_art_packs = discover_local_programmer_art_packs();
        if (state.programmer_art_path.empty() && !state.discovered_programmer_art_packs.empty()) {
            state.programmer_art_path = state.discovered_programmer_art_packs.front();
        }
    }
    ImGui::SameLine(0.0f, 12.0f);
    if (draw_icon_button(UiIcon::ResourcePack, "Ванилла##JarVan", colors, !state.use_programmer_art, ImVec2(105.0f, 28.0f))) {
        state.toggle_programmer_art(false);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (draw_icon_button(UiIcon::ProgrammerArt, "Programmer Art##JarPA", colors, state.use_programmer_art, ImVec2(150.0f, 28.0f))) {
        state.toggle_programmer_art(true);
    }
    ImGui::EndDisabled();

    // 1. Локально найденные версии (компактно, с прокруткой если много)
    ImGui::Spacing();
    char local_hdr[96];
    std::snprintf(local_hdr, sizeof(local_hdr),
                  "Найденные локальные версии (%zu)##LocalJarsHdr",
                  state.discovered_client_jars.size());
    if (ImGui::CollapsingHeader(
            local_hdr,
            state.discovered_client_jars.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
        if (state.discovered_client_jars.empty()) {
            ImGui::TextDisabled("Локальные client.jar не найдены в стандартных папках (.minecraft, PrismLauncher, Modrinth, кэш MMEP).");
        } else {
            auto looks_like_snapshot_jar = [](std::string_view lbl) -> bool {
                std::string low;
                low.reserve(lbl.size());
                for (unsigned char c : lbl) low.push_back(static_cast<char>(std::tolower(c)));
                if (low.find("snapshot") != std::string::npos ||
                    low.find("-pre") != std::string::npos ||
                    low.find("-rc") != std::string::npos ||
                    low.find("combat") != std::string::npos ||
                    low.find("experimental") != std::string::npos) {
                    return true;
                }
                for (std::size_t k = 2; k + 2 < low.size(); ++k) {
                    if (low[k] == 'w' &&
                        std::isdigit(static_cast<unsigned char>(low[k - 1])) &&
                        std::isdigit(static_cast<unsigned char>(low[k - 2])) &&
                        std::isdigit(static_cast<unsigned char>(low[k + 1])) &&
                        std::isdigit(static_cast<unsigned char>(low[k + 2]))) {
                        return true;
                    }
                }
                return false;
            };

            // Компактный фильтр локальных версий (поиск + Снапшоты + Без дублей)
            const float chk_w = 215.0f;
            ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - chk_w - 8.0f));
            input_text_mod("##LocalJarFilter", state.local_jars_filter);
            if (state.local_jars_filter.empty() && !ImGui::IsItemActive()) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                    ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                    "Фильтр локальных версий (1.20.1, 1.21.4)...");
            }
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::Checkbox("Снапшоты##LocJarSnap", &state.local_jars_show_snapshots);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::Checkbox("Без дублей##LocJarDedup", &state.local_jars_dedup);

            const auto& active_jar = state.effective_vanilla_jar();
            std::vector<std::pair<std::size_t, std::string>> filtered_jars;
            std::set<std::string> seen_labels;
            for (std::size_t i = 0; i < state.discovered_client_jars.size(); ++i) {
                const auto& jar = state.discovered_client_jars[i];
                const bool is_cur = (!active_jar.empty() && jar == active_jar);
                const std::string lbl = format_client_jar_label(jar);
                if (!is_cur && !state.local_jars_show_snapshots && looks_like_snapshot_jar(lbl)) {
                    continue;
                }
                if (!state.local_jars_filter.empty() &&
                    !icontains(lbl, state.local_jars_filter) &&
                    !icontains(mmep::io::path_to_utf8(jar), state.local_jars_filter)) {
                    continue;
                }
                if (!is_cur && state.local_jars_dedup && !seen_labels.insert(lbl).second) {
                    continue;
                }
                seen_labels.insert(lbl);
                filtered_jars.emplace_back(i, lbl);
            }

            const float list_h = std::min(260.0f, std::max(84.0f, static_cast<float>(filtered_jars.size()) * 27.0f + 12.0f));
            if (ImGui::BeginChild("##LocalJarsList", ImVec2(0.0f, list_h), ImGuiChildFlags_Borders)) {
                if (filtered_jars.empty()) {
                    ImGui::TextDisabled("По текущему фильтру локальных версий не найдено.");
                }
                for (const auto& [i, lbl] : filtered_jars) {
                    const auto& jar = state.discovered_client_jars[i];
                    const bool is_cur = (!active_jar.empty() && jar == active_jar);
                    const bool is_cached_mmep = is_mmep_cached_client_jar(jar);
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::BeginDisabled(non_stream_busy || mj_busy);
                    if (draw_icon_small_button(UiIcon::Check, is_cur ? "Активен" : "Подключить", colors, is_cur)) {
                        state.set_vanilla_jar(jar, true);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine(0.0f, 6.0f);
                    if (is_cached_mmep) {
                        ImGui::TextColored(colors.accent, "[Кэш MMEP]");
                    } else {
                        ImGui::TextColored(colors.status_ok, "[Лаунчер]");
                    }
                    ImGui::SameLine(0.0f, 6.0f);
                    ImGui::TextUnformatted(lbl.c_str());
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", mmep::io::path_to_utf8(jar).c_str());
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            if (state.session != nullptr && !state.session_client_jar.empty()) {
                ImGui::Spacing();
                ImGui::TextDisabled("Активен локальный JAR вкладки: %s",
                                    format_client_jar_label(state.session_client_jar).c_str());
                ImGui::SameLine(0.0f, 8.0f);
                if (ImGui::SmallButton("Сделать по умолчанию для всех")) {
                    state.set_vanilla_jar(state.session_client_jar, true);
                }
            }
        }
    }

    // 2. Встроенный загрузчик официальных client.jar Mojang (Live → Зеркала → Кэш → Встроенный каталог сборки)
    if (state.mojang.all_versions.empty()) {
        state.mojang.all_versions = mmep::net::frozen_mojang_manifest_entries();
        state.mojang.manifest_source = mmep::net::ManifestSource::FrozenBuildSnapshot;
    }
    if (!mj_busy && !state.mojang.auto_fetch_attempted) {
        state.mojang.auto_fetch_attempted = true;
        state.start_mojang_fetch_manifest();
        mj_busy = true;
    }
    ImGui::Spacing();
    ImGui::SeparatorText("Скачать официальный client.jar (Mojang + резерв)");

    // Бейдж активного источника манифеста
    {
        const char* src_label = "Встроенный каталог сборки";
        ImVec4 src_col = colors.status_warn;
        switch (state.mojang.manifest_source) {
            case mmep::net::ManifestSource::LiveMojangPiston:
                src_label = "Источник: Mojang Live";
                src_col = colors.status_ok;
                break;
            case mmep::net::ManifestSource::MirrorLauncherMeta:
                src_label = "Источник: Резерв (LauncherMeta)";
                src_col = colors.accent_hover;
                break;
            case mmep::net::ManifestSource::MirrorPrismMeta:
                src_label = "Источник: Резерв (Prism Meta)";
                src_col = colors.accent_hover;
                break;
            case mmep::net::ManifestSource::LocalDiskCache:
                src_label = "Источник: Локальный кэш";
                src_col = colors.status_warn;
                break;
            case mmep::net::ManifestSource::FrozenBuildSnapshot:
                src_label = "Источник: Встроенный каталог сборки (26.4.1)";
                src_col = colors.status_warn;
                break;
        }
        ImGui::TextColored(src_col, "%s", src_label);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Цепочка отказоустойчивости:\n"
                "1) piston-meta.mojang.com (Live)\n"
                "2) launchermeta.mojang.com (резерв)\n"
                "3) meta.prismlauncher.org (резерв)\n"
                "4) Локальный кэш на диске\n"
                "5) Встроенный каталог сборки (1.12.2–26.4.1, только URL + SHA-1)%s%s",
                state.mojang.manifest_source_note.empty() ? "" : "\n\nДиагностика: ",
                state.mojang.manifest_source_note.c_str());
        }
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextDisabled("| Проверка SHA-1 | ru_ru.json | Кэш: %s",
                            mmep::io::path_to_utf8(state.mojang_data_dir() / "versions").c_str());
    }

    ImGui::BeginDisabled(mj_busy);
    const std::string world_mc_ver = state.infer_world_mc_version_id();
    std::string abtn_display;
    float auto_btn_w = 0.0f;
    if (!world_mc_ver.empty()) {
        abtn_display = "Под карту (" + world_mc_ver + ")";
        auto_btn_w = std::min(320.0f, ImGui::CalcTextSize(abtn_display.c_str()).x + 22.0f);
    }
    const float fetch_btn_w = 175.0f;
    const float snap_w = 104.0f;
    ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - fetch_btn_w - snap_w - auto_btn_w - 22.0f));
    input_text_mod("##MojangVerFilter", state.mojang.search_query);
    if (state.mojang.search_query.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r0 = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(r0.x + 8.0f, r0.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Поиск версии (1.21.4, 1.20.1, 26.4.1)...");
    }
    if (!world_mc_ver.empty()) {
        ImGui::SameLine(0.0f, 4.0f);
        const std::string abtn_id = abtn_display + "##MojangAutoMapVer";
        if (ImGui::Button(abtn_id.c_str(), ImVec2(auto_btn_w, 0.0f))) {
            state.mojang.search_query = world_mc_ver;
            state.mojang.selected_version_id = world_mc_ver;
            const bool looks_plain_release =
                !world_mc_ver.empty() &&
                std::isdigit(static_cast<unsigned char>(world_mc_ver.front())) &&
                world_mc_ver.find(' ') == std::string::npos &&
                world_mc_ver.find('w') == std::string::npos &&
                world_mc_ver.find("snapshot") == std::string::npos &&
                world_mc_ver.find("pre") == std::string::npos &&
                world_mc_ver.find("rc") == std::string::npos;
            if (!looks_plain_release) {
                state.mojang.show_snapshots = true;
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Автоматически подобрать версию client.jar под открытую карту (%s)", world_mc_ver.c_str());
        }
    }
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::Checkbox("Снапшоты", &state.mojang.show_snapshots);
    ImGui::SameLine(0.0f, 6.0f);
    if (draw_icon_button(
            UiIcon::Refresh,
            "Обновить список",
            colors,
            false,
            ImVec2(fetch_btn_w, 0.0f))) {
        state.start_mojang_fetch_manifest();
    }
    ImGui::EndDisabled();

    if (mj_busy) {
        ImGui::Spacing();
        if (mj_total > 0) {
            char prog_lbl[96];
            std::snprintf(
                prog_lbl,
                sizeof(prog_lbl),
                "%s  (%.1f / %.1f МиБ)",
                mj_stage.c_str(),
                static_cast<double>(mj_now) / (1024.0 * 1024.0),
                static_cast<double>(mj_total) / (1024.0 * 1024.0));
            const float frac = std::clamp(
                static_cast<float>(mj_now) / static_cast<float>(mj_total), 0.0f, 1.0f);
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), prog_lbl);
        } else {
            ImGui::TextColored(colors.accent, "%s", mj_stage.c_str());
        }
    }

    if (state.mojang.all_versions.empty()) {
        if (!mj_busy) {
            ImGui::Spacing();
            ImGui::TextDisabled("Нажмите «Загрузить список версий», чтобы выбрать и скачать официальный client.jar Minecraft (1.18–26.4+).");
        }
        return;
    }

    mmep::net::VersionFilterOptions fopt{};
    fopt.search_query = state.mojang.search_query;
    fopt.show_releases = true;
    fopt.show_snapshots = state.mojang.show_snapshots;
    fopt.newest_first = true;
    const auto filtered = mmep::net::filter_and_sort_versions(state.mojang.all_versions, fopt);

    const mmep::net::MojangVersionEntry* selected_entry = nullptr;
    for (const auto& v : filtered) {
        if (v.id == state.mojang.selected_version_id) {
            selected_entry = &v;
            break;
        }
    }
    if (selected_entry == nullptr && !filtered.empty()) {
        state.mojang.selected_version_id = filtered.front().id;
        selected_entry = &filtered.front();
    }

    ImGui::Spacing();
    const float dl_bar_h = 38.0f;
    const float tbl_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - dl_bar_h - 6.0f);
    const std::filesystem::path versions_root = state.mojang_data_dir() / "versions";

    if (ImGui::BeginTable(
            "##MojangVersionsTable",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp,
            ImVec2(0.0f, tbl_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Версия Minecraft", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("Дата выхода", ImGuiTableColumnFlags_WidthFixed, 108.0f);
        ImGui::TableSetupColumn("Статус", ImGuiTableColumnFlags_WidthFixed, 118.0f);
        ImGui::TableHeadersRow();

        // Кешируем наличие локальных/кэшированных client.jar (~1 Гц и после скачиваний),
        // чтобы не делать до 150 stat() + сканов лаунчеров на каждом кадре 60-180 FPS!
        struct MojangJarScanCache {
            std::filesystem::path versions_root;
            double last_scan_time = -10.0;
            bool was_busy = false;
            std::size_t discovered_count = 0;
            std::unordered_set<std::string> cached_ver_ids;
            std::unordered_map<std::string, std::filesystem::path> launcher_jar_by_ver;
        };
        static MojangJarScanCache s_mj_cache;
        const double now_mj_t = ImGui::GetTime();
        const bool need_mj_rescan =
            (s_mj_cache.versions_root != versions_root) ||
            (s_mj_cache.was_busy && !mj_busy) ||
            (s_mj_cache.discovered_count != state.discovered_client_jars.size()) ||
            ((now_mj_t - s_mj_cache.last_scan_time) >= 1.0);
        if (need_mj_rescan) {
            s_mj_cache.versions_root = versions_root;
            s_mj_cache.last_scan_time = now_mj_t;
            s_mj_cache.discovered_count = state.discovered_client_jars.size();
            s_mj_cache.cached_ver_ids.clear();
            s_mj_cache.launcher_jar_by_ver.clear();

            std::error_code scan_ec;
            if (std::filesystem::is_directory(versions_root, scan_ec) && !scan_ec) {
                auto dit = std::filesystem::directory_iterator(
                    versions_root, std::filesystem::directory_options::skip_permission_denied, scan_ec);
                const auto dend = std::filesystem::directory_iterator();
                for (; !scan_ec && dit != dend; dit.increment(scan_ec)) {
                    std::error_code fec;
                    if (!dit->is_directory(fec) || fec) continue;
                    const std::filesystem::path cjar = dit->path() / "client.jar";
                    if (std::filesystem::is_regular_file(cjar, fec) && !fec) {
                        s_mj_cache.cached_ver_ids.insert(mmep::io::path_to_utf8(dit->path().filename()));
                    }
                }
            }

            for (const auto& j : state.discovered_client_jars) {
                if (is_mmep_cached_client_jar(j)) continue;
                const std::string stem = mmep::io::path_to_utf8(j.stem());
                if (!stem.empty() && !s_mj_cache.launcher_jar_by_ver.contains(stem)) {
                    s_mj_cache.launcher_jar_by_ver.emplace(stem, j);
                }
                if (j.has_parent_path()) {
                    const std::string pdir = mmep::io::path_to_utf8(j.parent_path().filename());
                    if (!pdir.empty() && !s_mj_cache.launcher_jar_by_ver.contains(pdir)) {
                        s_mj_cache.launcher_jar_by_ver.emplace(pdir, j);
                    }
                }
            }
        }
        s_mj_cache.was_busy = mj_busy;

        auto find_launcher_jar_for_version = [&](const std::string& ver_id) -> std::filesystem::path {
            if (auto it = s_mj_cache.launcher_jar_by_ver.find(ver_id);
                it != s_mj_cache.launcher_jar_by_ver.end()) {
                return it->second;
            }
            return {};
        };
        const auto& active_eff_jar = state.effective_vanilla_jar();
        const std::size_t max_rows = std::min<std::size_t>(filtered.size(), 150);
        for (std::size_t i = 0; i < max_rows; ++i) {
            const auto& v = filtered[i];
            const bool is_sel = (v.id == state.mojang.selected_version_id);
            const std::filesystem::path cached_jar = versions_root / v.id / "client.jar";
            const bool is_cached = s_mj_cache.cached_ver_ids.contains(v.id);
            const std::filesystem::path launcher_jar = find_launcher_jar_for_version(v.id);
            const bool is_active = (!active_eff_jar.empty() &&
                                    ((is_cached && active_eff_jar == cached_jar) ||
                                     (!launcher_jar.empty() && active_eff_jar == launcher_jar)));

            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable((v.id + "##mjrow_" + std::to_string(i)).c_str(),
                                  is_sel, ImGuiSelectableFlags_SpanAllColumns)) {
                state.mojang.selected_version_id = v.id;
                selected_entry = &v;
            }

            ImGui::TableSetColumnIndex(1);
            if (v.type == "release") {
                ImGui::TextColored(colors.status_ok, "Релиз");
            } else {
                ImGui::TextDisabled("%s", v.type.c_str());
            }

            ImGui::TableSetColumnIndex(2);
            const std::string date_short =
                (v.release_time.size() >= 10) ? v.release_time.substr(0, 10) : v.release_time;
            ImGui::TextDisabled("%s", date_short.c_str());

            ImGui::TableSetColumnIndex(3);
            if (is_active) {
                ImGui::TextColored(colors.status_ok, "Активен");
            } else if (!launcher_jar.empty()) {
                ImGui::TextColored(colors.accent_hover, "В лаунчере");
            } else if (is_cached) {
                ImGui::TextColored(colors.accent, "В кэше");
            } else {
                ImGui::TextDisabled("Mojang CDN");
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    std::filesystem::path sel_launcher_jar;
    if (selected_entry != nullptr) {
        const std::string needle_slash = "/" + selected_entry->id + "/";
        const std::string needle_jar = selected_entry->id + ".jar";
        for (const auto& j : state.discovered_client_jars) {
            if (is_mmep_cached_client_jar(j)) continue;
            const std::string s = mmep::io::path_to_utf8(j);
            const std::string fname = mmep::io::path_to_utf8(j.filename());
            if (fname == needle_jar ||
                s.find(needle_slash) != std::string::npos ||
                s.find("\\" + selected_entry->id + "\\") != std::string::npos) {
                sel_launcher_jar = j;
                break;
            }
        }
    }
    ImGui::BeginDisabled(mj_busy || non_stream_busy || selected_entry == nullptr);
    if (!sel_launcher_jar.empty()) {
        const std::string lbtn = "Применить из лаунчера (" + selected_entry->id + ")";
        const float lw = std::min(380.0f, ImGui::CalcTextSize(lbtn.c_str()).x + 42.0f);
        if (draw_icon_button(UiIcon::Check, lbtn.c_str(), colors, true, ImVec2(lw, 30.0f))) {
            state.set_vanilla_jar(sel_launcher_jar, true);
        }
        ImGui::SameLine(0.0f, 6.0f);
    }
    std::string btn_label = (selected_entry != nullptr)
        ? ("Скачать и подключить " + selected_entry->id)
        : "Выберите версию выше";
    const float dlw = std::min(360.0f, std::max(210.0f, ImGui::CalcTextSize(btn_label.c_str()).x + 42.0f));
    if (draw_icon_button(UiIcon::DownloadCloud, btn_label.c_str(), colors, sel_launcher_jar.empty(), ImVec2(dlw, 30.0f))) {
        if (selected_entry != nullptr) {
            state.start_mojang_install_version(*selected_entry);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Показано: %zu / %zu",
                        std::min<std::size_t>(filtered.size(), 150),
                        filtered.size());
}

void draw_modrinth_tab_prism(SDL_Window* window, AppState& state, const UiColors& colors) {
    bool mr_busy = false;
    std::string mr_stage;
    std::uint64_t p_now = 0;
    std::uint64_t p_tot = 0;
    {
        std::lock_guard lock(state.modrinth.mutex);
        mr_busy = state.modrinth.running;
        mr_stage = state.modrinth.stage;
        p_now = state.modrinth.progress_now;
        p_tot = state.modrinth.progress_total;
    }
    const bool busy = mr_busy || (state.is_job_running() && !state.is_streaming_3d_running());
    const bool is_rp = (state.modrinth.project_type == mmep::net::ModrinthProjectType::ResourcePack);

    auto run_fresh_search = [&]() {
        state.modrinth.offset = 0;
        state.modrinth.append_next_results = false;
        state.start_modrinth_search();
    };

    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 110.0f));
    const bool enter = input_text_mod("##MrModalQuery", state.modrinth.query, ImGuiInputTextFlags_EnterReturnsTrue);
    if (state.modrinth.query.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r0 = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(r0.x + 8.0f, r0.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            is_rp ? "Поиск ресурспаков на Modrinth (напр. Faithful, Bare Bones, Stay True)..."
                  : "Поиск модов и модпаков на Modrinth (напр. Create, Sodium, Biomes O' Plenty)...");
    }
    ImGui::SameLine();
    if (draw_icon_button(UiIcon::Search, "Поиск", colors, true, ImVec2(-1.0f, 0.0f)) || enter) {
        run_fresh_search();
    }

    static constexpr const char* kTypes[] = {"Все", "Моды", "Ресурспаки", "Модпаки (.mrpack)"};
    static constexpr const char* kLoaders[] = {"Любой загрузчик", "fabric", "forge", "neoforge", "quilt"};
    static constexpr const char* kRpCategories[] = {
        "Любая категория", "16x", "32x", "64x", "128x", "Ванильный стиль", "Реализм",
        "Минимализм", "Модовые", "Интерфейс (GUI)", "Твики"
    };
    static constexpr const char* kModCategories[] = {
        "Любая категория", "Декор", "Технологии", "Генерация мира", "Магия",
        "Хранение", "Библиотеки", "Утилиты", "Оптимизация"
    };
    static constexpr const char* kSorts[] = {"Релевантность", "Загрузки", "Подписки", "Новые", "Обновлённые"};

    const std::string world_mc_ver = state.infer_world_mc_version_id();
    const float map_ver_btn_w = world_mc_ver.empty() ? 0.0f : 112.0f;
    const int cols = is_rp ? 4 : 5;
    const float avail_row = std::max(320.0f, ImGui::GetContentRegionAvail().x - map_ver_btn_w - (map_ver_btn_w > 0.0f ? 6.0f : 0.0f));
    const float col_w = std::max(80.0f, (avail_row - static_cast<float>(cols - 1) * 6.0f) / static_cast<float>(cols));

    int ti = static_cast<int>(state.modrinth.project_type);
    ImGui::SetNextItemWidth(col_w);
    if (ImGui::Combo("##MrModalType", &ti, kTypes, 4)) {
        state.modrinth.project_type = static_cast<mmep::net::ModrinthProjectType>(ti);
        state.modrinth.category_idx = 0;
        run_fresh_search();
    }
    ImGui::SameLine(0.0f, 6.0f);

    // Категория (динамическая: для ресурспаков — разрешения/стили, для модов — тематика)
    ImGui::SetNextItemWidth(col_w);
    if (is_rp) {
        if (state.modrinth.category_idx >= static_cast<int>(std::size(kRpCategories))) {
            state.modrinth.category_idx = 0;
        }
        if (ImGui::Combo("##MrModalCatRp", &state.modrinth.category_idx, kRpCategories, static_cast<int>(std::size(kRpCategories)))) {
            run_fresh_search();
        }
    } else {
        if (state.modrinth.category_idx >= static_cast<int>(std::size(kModCategories))) {
            state.modrinth.category_idx = 0;
        }
        if (ImGui::Combo("##MrModalCatMod", &state.modrinth.category_idx, kModCategories, static_cast<int>(std::size(kModCategories)))) {
            run_fresh_search();
        }
    }

    // Загрузчик скрываем для ресурспаков (у паков нет загрузчика в Modrinth API)
    if (!is_rp) {
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::Combo("##MrModalLoader", &state.modrinth.loader_idx, kLoaders, 5)) {
            run_fresh_search();
        }
    }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(col_w);
    if (input_text_mod("##MrModalMcVer", state.modrinth.game_version, ImGuiInputTextFlags_EnterReturnsTrue)) {
        run_fresh_search();
    }
    if (state.modrinth.game_version.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r0 = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(r0.x + 8.0f, r0.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Версия MC (1.20.1)");
    }
    if (!world_mc_ver.empty()) {
        ImGui::SameLine(0.0f, 4.0f);
        char vbtn[64];
        std::snprintf(vbtn, sizeof(vbtn), "MC %s##MrUseMapVer", world_mc_ver.c_str());
        if (ImGui::Button(vbtn, ImVec2(map_ver_btn_w, 0.0f))) {
            state.modrinth.game_version = world_mc_ver;
            run_fresh_search();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Подставить версию открытой карты (%s)", world_mc_ver.c_str());
        }
    }

    ImGui::SameLine(0.0f, 6.0f);
    int si = static_cast<int>(state.modrinth.sort);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##MrModalSort", &si, kSorts, 5)) {
        state.modrinth.sort = static_cast<mmep::net::ModrinthSortIndex>(si);
        run_fresh_search();
    }

    // Строка назначения подключения (В текущую карту vs В общий стек) + счётчик выдачи
    if (state.session != nullptr) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Подключать скачанное:");
        ImGui::SameLine(0.0f, 6.0f);
        if (draw_icon_small_button(UiIcon::World, "В эту карту (сессию)##MrMountSess", colors, state.modrinth.mount_into_session)) {
            state.modrinth.mount_into_session = true;
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::ModPuzzle, "В общий стек##MrMountGlob", colors, !state.modrinth.mount_into_session)) {
            state.modrinth.mount_into_session = false;
        }
        ImGui::SameLine(0.0f, 12.0f);
    }
    if (state.modrinth.total_hits > 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Показано %zu из %u", state.modrinth.hits.size(), state.modrinth.total_hits);
    }
    ImGui::EndDisabled();

    if (mr_busy) {
        ImGui::TextColored(colors.accent, "%s", mr_stage.c_str());
        if (p_tot > 0) {
            ImGui::ProgressBar(static_cast<float>(p_now) / static_cast<float>(p_tot), ImVec2(-1.0f, 0.0f));
        }
    }

    ImGui::Spacing();
    // Очищаем декоративные 4-байтовые эмодзи и CJK-скобки вне набора глифов Inter, чтобы в каталоге
    // Modrinth не появлялись «[♦♦♦voxy♦♦]» вместо читаемых символов!
    auto sanitize_mr_text = [](std::string_view src) -> std::string {
        std::string out;
        out.reserve(src.size());
        std::size_t i = 0;
        while (i < src.size()) {
            const unsigned char c0 = static_cast<unsigned char>(src[i]);
            if (c0 < 0x80) {
                out.push_back(static_cast<char>(c0));
                ++i;
            } else if ((c0 & 0xE0) == 0xC0 && i + 1 < src.size()) {
                // 2-byte UTF-8 (Latin-1, Cyrillic, Greek, etc.) — supported by Inter
                out.append(src.substr(i, 2));
                i += 2;
            } else if ((c0 & 0xF0) == 0xE0 && i + 2 < src.size()) {
                const std::uint32_t cp =
                    ((static_cast<std::uint32_t>(c0 & 0x0F) << 12) |
                     (static_cast<std::uint32_t>(static_cast<unsigned char>(src[i + 1]) & 0x3F) << 6) |
                     static_cast<std::uint32_t>(static_cast<unsigned char>(src[i + 2]) & 0x3F));
                if (cp == 0x3010 || cp == 0x3014 || cp == 0x300C || cp == 0x300E) {
                    out.push_back('[');
                } else if (cp == 0x3011 || cp == 0x3015 || cp == 0x300D || cp == 0x300F) {
                    out.push_back(']');
                } else if (cp == 0x3001 || cp == 0xFF0C) {
                    out.append(", ");
                } else if (cp == 0x3002) {
                    out.push_back('.');
                } else if (cp >= 0x2000 && cp <= 0x22FF) {
                    // Punctuation, dashes, bullets, arrows, math symbols in Inter
                    out.append(src.substr(i, 3));
                } else if (cp >= 0x2600 && cp <= 0x27BF) {
                    // Decorative stars/dingbats -> skip cleanly instead of diamond
                } else if (cp >= 0x3000) {
                    // Unmapped CJK/fullwidth outside Latin+Cyrillic font atlas -> skip diamond
                } else {
                    out.append(src.substr(i, 3));
                }
                i += 3;
            } else if ((c0 & 0xF8) == 0xF0 && i + 3 < src.size()) {
                // 4-byte non-BMP emoji (ImGui 16-bit ImWchar cannot render) -> strip cleanly
                i += 4;
            } else {
                ++i;
            }
        }
        // Схлопываем лишние пробелы по краям после удаления эмодзи
        while (!out.empty() && out.front() == ' ') out.erase(out.begin());
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out.empty() ? std::string(src) : out;
    };

    const bool can_load_more = (!busy && state.modrinth.hits.size() < state.modrinth.total_hits);
    const float avail_w = std::max(320.0f, ImGui::GetContentRegionAvail().x);
    const float avail_h = std::max(220.0f, ImGui::GetContentRegionAvail().y);
    const bool two_pane = (avail_w >= 680.0f);
    const float left_w = two_pane ? std::floor(avail_w * 0.56f) : avail_w;
    const float right_w = two_pane ? std::max(240.0f, avail_w - left_w - 8.0f) : avail_w;
    const float load_more_h = can_load_more ? 30.0f : 0.0f;
    const float left_tbl_h = two_pane
        ? std::max(150.0f, avail_h - load_more_h - 4.0f)
        : std::max(130.0f, avail_h * 0.52f - load_more_h);

    // 2-панельная раскладка в стиле Prism Launcher: слева каталог с иконками, справа полная сводка проекта!
    auto fit_utf8_ellipsis = [](const std::string& text, float max_px) -> std::string {
        if (text.empty() || max_px <= 16.0f || ImGui::CalcTextSize(text.c_str()).x <= max_px) {
            return text;
        }
        const float dots_w = ImGui::CalcTextSize("...").x;
        const float budget = std::max(8.0f, max_px - dots_w);
        std::size_t lo = 0;
        std::size_t hi = text.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo + 1) / 2;
            while (mid > lo && (static_cast<unsigned char>(text[mid]) & 0xC0) == 0x80) {
                --mid;
            }
            if (mid == lo) {
                // Step forward across a multi-byte UTF-8 codepoint (3-4 bytes) when binary search rounds down to lo
                std::size_t next_cp = lo + 1;
                while (next_cp < hi && (static_cast<unsigned char>(text[next_cp]) & 0xC0) == 0x80) {
                    ++next_cp;
                }
                if (next_cp <= hi &&
                    ImGui::CalcTextSize(text.data(), text.data() + next_cp).x <= budget) {
                    lo = next_cp;
                    continue;
                }
                break;
            }
            const ImVec2 sz = ImGui::CalcTextSize(text.data(), text.data() + mid);
            if (sz.x <= budget) {
                lo = mid;
            } else {
                hi = mid - 1;
            }
        }
        while (lo > 0 && (static_cast<unsigned char>(text[lo]) & 0xC0) == 0x80) {
            --lo;
        }
        while (lo > 0 && text[lo - 1] == ' ') {
            --lo;
        }
        return text.substr(0, lo) + "...";
    };

    const float row_h = std::max(40.0f, ImGui::GetTextLineHeightWithSpacing() * 2.0f + 8.0f);
    ImGui::BeginGroup();
    if (ImGui::BeginTable(
            "##MrModalTable",
            3,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp,
            ImVec2(left_w, left_tbl_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Проект", ImGuiTableColumnFlags_WidthStretch, 2.4f);
        ImGui::TableSetupColumn("Автор / Тип", ImGuiTableColumnFlags_WidthFixed, 128.0f);
        ImGui::TableSetupColumn("Загрузки", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(state.modrinth.hits.size()); ++i) {
            const auto& h = state.modrinth.hits[static_cast<std::size_t>(i)];
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_h);
            ImGui::PushID(i);
            ImGui::TableSetColumnIndex(0);
            const bool sel = (state.modrinth.selected_hit_idx == i);
            const std::string clean_title = sanitize_mr_text(h.title);
            const ImVec2 row_start = ImGui::GetCursorPos();
            if (ImGui::Selectable(("##mrmhit_" + std::to_string(i)).c_str(),
                                  sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0.0f, row_h - 2.0f))) {
                state.modrinth.selected_hit_idx = i;
                const std::string pid = h.project_id.empty() ? h.slug : h.project_id;
                if (!busy && state.modrinth.versions_project_id != pid) {
                    state.start_modrinth_fetch_versions(i);
                }
            }
            const float icon_y_off = std::max(2.0f, (row_h - 30.0f) * 0.5f);
            ImGui::SetCursorPos(ImVec2(row_start.x + 2.0f, row_start.y + icon_y_off));
            const ImTextureID icon_tex = state.thumbnails.get_remote_icon(h.icon_url);
            if (icon_tex != 0) {
                ImGui::Image(icon_tex, ImVec2(28.0f, 28.0f));
            } else {
                const ImVec2 ip = ImGui::GetCursorScreenPos();
                const UiIcon fallback_ic = (h.project_type == "resourcepack")
                    ? UiIcon::ResourcePack
                    : (h.project_type == "modpack" ? UiIcon::InstanceBox : UiIcon::ModPuzzle);
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ip, ImVec2(ip.x + 28.0f, ip.y + 28.0f), IM_COL32(34, 38, 48, 220), 4.0f);
                draw_ui_icon(
                    ImGui::GetWindowDrawList(),
                    ImVec2(ip.x + 5.0f, ip.y + 5.0f),
                    18.0f,
                    fallback_ic,
                    ImGui::ColorConvertFloat4ToU32(colors.accent));
                ImGui::Dummy(ImVec2(28.0f, 28.0f));
            }
            ImGui::SetCursorPos(ImVec2(row_start.x + 38.0f, row_start.y + 4.0f));
            const float col0_text_w = std::max(48.0f, ImGui::GetContentRegionAvail().x - 4.0f);
            ImGui::BeginGroup();
            const std::string fitted_title = fit_utf8_ellipsis(clean_title, col0_text_w);
            ImGui::TextUnformatted(fitted_title.c_str());
            if (!h.description.empty()) {
                const std::string fitted_desc = fit_utf8_ellipsis(sanitize_mr_text(h.description), col0_text_w);
                ImGui::TextDisabled("%s", fitted_desc.c_str());
            }
            ImGui::EndGroup();

            ImGui::TableSetColumnIndex(1);
            const float col1_w = std::max(40.0f, ImGui::GetContentRegionAvail().x - 2.0f);
            const std::string fitted_author = fit_utf8_ellipsis(sanitize_mr_text(h.author), col1_w);
            ImGui::TextDisabled("%s", fitted_author.c_str());
            if (h.project_type == "resourcepack") {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(loader_badge_color("ResourcePack")), "Ресурспак");
            } else if (h.project_type == "modpack") {
                ImGui::TextColored(colors.accent_hover, "Модпак");
            } else {
                ImGui::TextDisabled("Мод");
            }

            ImGui::TableSetColumnIndex(2);
            char dl[24];
            format_compact_dl(dl, sizeof(dl), h.downloads);
            ImGui::TextDisabled("%s", dl);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (can_load_more) {
        if (draw_icon_button(UiIcon::Plus, "Загрузить ещё (+25)", colors, false, ImVec2(left_w, 24.0f))) {
            state.modrinth.offset = static_cast<std::uint32_t>(state.modrinth.hits.size());
            state.modrinth.append_next_results = true;
            state.start_modrinth_search();
        }
    }
    ImGui::EndGroup();

    if (two_pane) {
        ImGui::SameLine(0.0f, 8.0f);
    } else {
        ImGui::Spacing();
    }

    // Правая панель сводки проекта (в стиле Prism Launcher)
    const float summary_h = two_pane ? avail_h : std::max(180.0f, ImGui::GetContentRegionAvail().y);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    if (ImGui::BeginChild("##MrPrismSummaryPane", ImVec2(right_w, summary_h), ImGuiChildFlags_Borders)) {
        if (state.modrinth.selected_hit_idx >= 0 &&
            state.modrinth.selected_hit_idx < static_cast<int>(state.modrinth.hits.size())) {
            const auto& hit = state.modrinth.hits[static_cast<std::size_t>(state.modrinth.selected_hit_idx)];
            const std::string pid = hit.project_id.empty() ? hit.slug : hit.project_id;
            const std::string clean_title = sanitize_mr_text(hit.title);
            const std::string clean_desc = sanitize_mr_text(hit.description);

            // Шапка сводки: крупная иконка 52x52 + Название + Автор + Загрузки
            const ImTextureID big_icon = state.thumbnails.get_remote_icon(hit.icon_url);
            if (big_icon != 0) {
                ImGui::Image(big_icon, ImVec2(52.0f, 52.0f));
            } else {
                const ImVec2 ip = ImGui::GetCursorScreenPos();
                const UiIcon fallback_ic = (hit.project_type == "resourcepack")
                    ? UiIcon::ResourcePack
                    : (hit.project_type == "modpack" ? UiIcon::InstanceBox : UiIcon::ModPuzzle);
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ip, ImVec2(ip.x + 52.0f, ip.y + 52.0f), IM_COL32(34, 38, 48, 220), 6.0f);
                draw_ui_icon(
                    ImGui::GetWindowDrawList(),
                    ImVec2(ip.x + 11.0f, ip.y + 11.0f),
                    30.0f,
                    fallback_ic,
                    ImGui::ColorConvertFloat4ToU32(colors.accent));
                ImGui::Dummy(ImVec2(52.0f, 52.0f));
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::BeginGroup();
            if (state.fonts.heading != nullptr) ImGui::PushFont(state.fonts.heading);
            ImGui::TextWrapped("%s", clean_title.c_str());
            if (state.fonts.heading != nullptr) ImGui::PopFont();
            char dl_buf[24];
            format_compact_dl(dl_buf, sizeof(dl_buf), hit.downloads);
            ImGui::TextDisabled("Автор: %s  •  %s скач.", sanitize_mr_text(hit.author).c_str(), dl_buf);
            if (hit.project_type == "resourcepack") {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(loader_badge_color("ResourcePack")), "Ресурспак");
            } else if (hit.project_type == "modpack") {
                ImGui::TextColored(colors.accent_hover, "Модпак");
            } else {
                ImGui::TextColored(colors.accent, "Мод");
            }
            if (!hit.slug.empty()) {
                ImGui::SameLine(0.0f, 8.0f);
                if (ImGui::SmallButton("Открыть на Modrinth")) {
                    const std::string ptype_seg = hit.project_type.empty() ? "mod" : hit.project_type;
                    const std::string url = "https://modrinth.com/" + ptype_seg + "/" + hit.slug;
                    SDL_OpenURL(url.c_str());
                }
            }
            ImGui::EndGroup();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Описание проекта (с полным переносом строк)
            if (!clean_desc.empty()) {
                ImGui::TextWrapped("%s", clean_desc.c_str());
                ImGui::Spacing();
            }

            // Категории и поддерживаемые версии MC (сводка как в Prism Launcher)
            if (!hit.categories.empty()) {
                std::string cats;
                const std::size_t lim = std::min<std::size_t>(hit.categories.size(), 8);
                for (std::size_t ci = 0; ci < lim; ++ci) {
                    if (ci > 0) cats += ", ";
                    cats += hit.categories[ci];
                }
                ImGui::TextDisabled("Категории: %s", cats.c_str());
            }
            if (!hit.versions.empty()) {
                std::string ver_summary;
                if (hit.versions.size() == 1) {
                    ver_summary = hit.versions.front();
                } else {
                    ver_summary = hit.versions.front() + " .. " + hit.versions.back() +
                                  " (" + std::to_string(hit.versions.size()) + " версий MC)";
                }
                ImGui::TextDisabled("Версии MC: %s", ver_summary.c_str());
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Выбор версии и установка");
            if (state.modrinth.versions_project_id == pid && !state.modrinth.versions.empty()) {
                if (state.modrinth.selected_version_idx < 0 ||
                    state.modrinth.selected_version_idx >= static_cast<int>(state.modrinth.versions.size())) {
                    state.modrinth.selected_version_idx = 0;
                }
                const auto& v = state.modrinth.versions[static_cast<std::size_t>(state.modrinth.selected_version_idx)];
                const std::string pv = v.version_number +
                                       (v.game_versions.empty() ? "" : (" [MC " + v.game_versions.front() + "]"));
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::BeginCombo("##MrModalVer", pv.c_str())) {
                    const std::size_t lim = std::min<std::size_t>(state.modrinth.versions.size(), 40);
                    for (std::size_t vi = 0; vi < lim; ++vi) {
                        const auto& item = state.modrinth.versions[vi];
                        std::string lbl = item.version_number;
                        if (!item.game_versions.empty()) lbl += " [MC " + item.game_versions.front() + "]";
                        if (!item.loaders.empty() && hit.project_type != "resourcepack") {
                            lbl += " (" + item.loaders.front() + ")";
                        }
                        lbl += "##mrmv_" + std::to_string(vi);
                        if (ImGui::Selectable(lbl.c_str(), static_cast<int>(vi) == state.modrinth.selected_version_idx)) {
                            state.modrinth.selected_version_idx = static_cast<int>(vi);
                        }
                    }
                    ImGui::EndCombo();
                }

                // Сводка выбранной версии (файл, размер, загрузчики, дата)
                if (!v.loaders.empty() && hit.project_type != "resourcepack") {
                    std::string lds;
                    for (std::size_t li = 0; li < v.loaders.size(); ++li) {
                        if (li > 0) lds += ", ";
                        lds += v.loaders[li];
                    }
                    ImGui::TextDisabled("Загрузчики: %s", lds.c_str());
                }
                if (const auto* pf = v.primary_file()) {
                    const double kb = static_cast<double>(pf->size) / 1024.0;
                    if (kb >= 1024.0) {
                        ImGui::TextDisabled("Файл: %s (%.1f МиБ)", pf->filename.c_str(), kb / 1024.0);
                    } else {
                        ImGui::TextDisabled("Файл: %s (%.0f КиБ)", pf->filename.c_str(), kb);
                    }
                }
                const std::size_t req_deps = (hit.project_type == "mod") ? v.required_dependency_count() : 0;
                if (hit.project_type == "mod") {
                    ImGui::Checkbox("Скачивать обязательные зависимости (как в Prism)", &state.modrinth.download_required_deps);
                    if (req_deps > 0) {
                        ImGui::TextColored(colors.accent_hover, "Обязательных зависимостей: %zu", req_deps);
                    }
                }

                ImGui::Spacing();
                ImGui::BeginDisabled(busy);
                std::string dl_lbl = (state.modrinth.mount_into_session && state.session != nullptr)
                    ? "Скачать в эту карту"
                    : "Скачать и подключить";
                if (req_deps > 0 && state.modrinth.download_required_deps) {
                    dl_lbl += " (+" + std::to_string(req_deps) + " завис.)";
                }
                if (draw_icon_button(UiIcon::DownloadCloud, dl_lbl.c_str(), colors, true, ImVec2(-1.0f, 30.0f))) {
                    state.start_modrinth_download_and_mount(state.modrinth.selected_version_idx);
                }
                ImGui::EndDisabled();
            } else {
                ImGui::BeginDisabled(busy);
                if (draw_icon_button(UiIcon::Refresh, "Загрузить список версий", colors, false, ImVec2(-1.0f, 28.0f))) {
                    state.start_modrinth_fetch_versions(state.modrinth.selected_hit_idx);
                }
                ImGui::EndDisabled();
            }

            ImGui::Spacing();
            if (draw_icon_small_button(UiIcon::InstanceBox, "Установить локальный .mrpack...", colors)) {
                open_native_dialog(window, state, DialogAction::ImportMrpackFile);
            }
        } else {
            if (state.modrinth.hits.empty()) {
                ImGui::TextWrapped(
                    "Введите название мода, ресурспака или модпака выше, либо нажмите кнопку ниже, "
                    "чтобы открыть самые популярные проекты на Modrinth.");
                ImGui::Spacing();
                ImGui::BeginDisabled(busy);
                if (draw_icon_button(UiIcon::Search, "Показать популярные проекты", colors, true, ImVec2(-1.0f, 30.0f))) {
                    state.modrinth.offset = 0;
                    state.modrinth.append_next_results = false;
                    state.start_modrinth_search();
                }
                ImGui::EndDisabled();
            } else {
                ImGui::TextWrapped(
                    "Выберите мод, ресурспак или модпак в списке слева, "
                    "чтобы увидеть подробную сводку, описание и версии для установки.");
            }
            ImGui::Spacing();
            if (draw_icon_small_button(UiIcon::InstanceBox, "Установить локальный .mrpack...", colors)) {
                open_native_dialog(window, state, DialogAction::ImportMrpackFile);
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void draw_local_world_assets_tab(SDL_Window* window, AppState& state, const UiColors& colors, float inner_h) {
    if (state.session == nullptr) {
        ImGui::TextDisabled("Откройте карту, чтобы управлять её модами, ресурспаками и client.jar на уровне сессии.");
        ImGui::TextWrapped(
            "Ресурсы сессии применяются ТОЛЬКО к текущей открытой вкладке мира (можно полностью изолировать от общих модов) "
            "и автоматически подменяются при переключении вкладок.");
        return;
    }

    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();

    // Верхняя карточка управления сессией мира «в лоб»
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    if (ImGui::BeginChild("##SessHeaderBox", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        ImGui::TextColored(
            colors.accent_hover,
            "Сессия мира: %s",
            mmep::io::path_to_utf8(state.current_world_dir.filename()).c_str());
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::BeginDisabled(non_stream_busy);
        bool isolate = state.session_isolate_global_assets;
        if (ImGui::Checkbox("Изолировать от общих модов и ресурспаков", &isolate)) {
            state.set_session_isolate_global_assets(isolate);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Когда включено, эта карта использует ТОЛЬКО свой список модов/паков ниже "
                "и игнорирует глобальные настройки. Другие вкладки и settings.json не затрагиваются.");
        }

        // Строка 1: Подтянуть сборку лаунчера прямо в эту сессию + добавить файлы
        if (!state.local_instances.empty()) {
            ImGui::SetNextItemWidth(260.0f);
            if (ImGui::BeginCombo("##ModalApplyInstToSess", "Подтянуть сборку в эту карту...")) {
                for (std::size_t ii = 0; ii < state.local_instances.size(); ++ii) {
                    const auto& inst = state.local_instances[ii];
                    char ilbl[192];
                    std::snprintf(ilbl, sizeof(ilbl), "%s  (модов: %zu, паков: %zu)##MInstSess_%zu",
                                  inst.name.c_str(),
                                  inst.mods.size(),
                                  inst.resource_packs.size(),
                                  ii);
                    if (ImGui::Selectable(ilbl)) {
                        state.apply_instance_assets_to_session(inst, true);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, 6.0f);
        }

        if (draw_icon_small_button(UiIcon::Plus, "+ Мод (.jar)...", colors, true)) {
            open_native_dialog(window, state, DialogAction::AddLocalModFile);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::Folder, "+ Папка модов...", colors)) {
            open_native_dialog(window, state, DialogAction::AddLocalModsFolder);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::ResourcePack, "+ Ресурспак...", colors)) {
            open_native_dialog(window, state, DialogAction::AddLocalResourcePackFile);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth паки", colors)) {
            state.open_modrinth_for_resource_packs(true);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::Trash, "Сбросить сессию", colors)) {
            state.clear_session_assets();
        }

        // Строка 2: client.jar и базовые текстуры только для этой карты
        const auto& eff_jar = state.effective_vanilla_jar();
        const bool is_sess_jar = !state.session_client_jar.empty();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Клиент этой карты:");
        ImGui::SameLine(0.0f, 6.0f);
        if (eff_jar.empty()) {
            ImGui::TextColored(colors.status_warn, "не выбран");
        } else {
            ImGui::TextColored(
                is_sess_jar ? colors.accent_hover : colors.status_ok,
                "%s%s",
                mmep::io::path_to_utf8(eff_jar.filename()).c_str(),
                is_sess_jar ? " (локальный)" : " (общий)");
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (draw_icon_small_button(UiIcon::JavaJar, "Выбрать JAR карты...", colors)) {
            open_native_dialog(window, state, DialogAction::SelectSessionVanillaJar);
        }
        if (is_sess_jar) {
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Вернуть общий JAR")) {
                state.set_session_vanilla_jar({});
            }
        }
        ImGui::SameLine(0.0f, 10.0f);
        const bool eff_pa = state.effective_use_programmer_art();
        if (draw_icon_small_button(UiIcon::ResourcePack, "Ванилла##SessVan", colors, !eff_pa)) {
            state.set_session_programmer_art(false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (draw_icon_small_button(UiIcon::ProgrammerArt, "Programmer Art##SessPA", colors, eff_pa)) {
            state.set_session_programmer_art(true);
        }
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    (void)inner_h;
    const auto& missing_mods = state.cached_missing_mods_report();
    std::vector<const MissingModReport*> real_missing;
    std::vector<const MissingModReport*> datapack_only;
    for (const auto& rep : missing_mods) {
        if (rep.is_datapack_or_server_only()) datapack_only.push_back(&rep);
        else real_missing.push_back(&rep);
    }

    if (!real_missing.empty()) {
        char mhdr[160];
        std::snprintf(mhdr, sizeof(mhdr), "Не хватает клиентских модов для этой карты (%zu)##SessMissingModsHdr", real_missing.size());
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.36f, 0.27f, 0.14f, 0.55f));
        if (ImGui::CollapsingHeader(mhdr, ImGuiTreeNodeFlags_DefaultOpen)) {
            std::vector<std::string> batch_sel;
            for (const auto* rep : real_missing) {
                if (state.modrinth.selected_missing_mods.contains(rep->mod_namespace)) {
                    batch_sel.push_back(rep->mod_namespace);
                }
            }
            if (ImGui::SmallButton("Выбрать все##MgrSelAllMiss")) {
                for (const auto* rep : real_missing) state.modrinth.selected_missing_mods.insert(rep->mod_namespace);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Снять выделение##MgrClrAllMiss")) {
                state.modrinth.selected_missing_mods.clear();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(batch_sel.empty() || state.is_modrinth_job_running());
            char bdl[64];
            std::snprintf(bdl, sizeof(bdl), "Скачать выбранные с Modrinth (%zu)##MgrBatchDl", batch_sel.size());
            if (draw_icon_small_button(UiIcon::DownloadCloud, bdl, colors, !batch_sel.empty())) {
                state.start_modrinth_batch_download_missing(batch_sel);
            }
            ImGui::EndDisabled();

            std::string search_ns;
            const bool local_lists_empty = state.local_mods.empty() && state.local_resource_packs.empty();
            const float max_mh = local_lists_empty
                ? std::max(180.0f, ImGui::GetContentRegionAvail().y - 135.0f)
                : 170.0f;
            const float mh = std::min(max_mh, static_cast<float>(real_missing.size()) * 27.0f + 28.0f);
            if (ImGui::BeginTable(
                    "##SessMissingModsTbl",
                    5,
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                    ImVec2(0.0f, mh))) {
                ImGui::TableSetupColumn("##Sel", ImGuiTableColumnFlags_WidthFixed, 26.0f);
                ImGui::TableSetupColumn("Namespace / Mod ID", ImGuiTableColumnFlags_WidthStretch, 1.4f);
                ImGui::TableSetupColumn("Источник", ImGuiTableColumnFlags_WidthFixed, 130.0f);
                ImGui::TableSetupColumn("Блоки / ID", ImGuiTableColumnFlags_WidthFixed, 120.0f);
                ImGui::TableSetupColumn("Поиск", ImGuiTableColumnFlags_WidthFixed, 176.0f);
                ImGui::TableHeadersRow();
                for (std::size_t i = 0; i < real_missing.size(); ++i) {
                    const auto& rep = *real_missing[i];
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i + 9000));
                    ImGui::TableSetColumnIndex(0);
                    bool chk = state.modrinth.selected_missing_mods.contains(rep.mod_namespace);
                    if (ImGui::Checkbox("##MgrMissChk", &chk)) {
                        if (chk) state.modrinth.selected_missing_mods.insert(rep.mod_namespace);
                        else state.modrinth.selected_missing_mods.erase(rep.mod_namespace);
                    }
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextColored(rep.missing_blocks > 0 ? colors.status_warn : colors.text_primary, "%s", rep.mod_namespace.c_str());
                    if (ImGui::IsItemHovered() && !rep.sample_blocks.empty()) {
                        std::string tip = "Примеры блоков:";
                        for (const auto& sb : rep.sample_blocks) tip += "\n  • " + sb;
                        ImGui::SetTooltip("%s", tip.c_str());
                    }
                    ImGui::TableSetColumnIndex(2);
                    if (rep.mounted_in_vfs) {
                        ImGui::TextDisabled("в VFS (неполн.)");
                    } else if (rep.declared_in_level_dat && rep.unique_ids > 0) {
                        ImGui::TextDisabled("level.dat + чанки");
                    } else {
                        ImGui::TextDisabled("чанки / 3D");
                    }
                    ImGui::TableSetColumnIndex(3);
                    if (rep.missing_blocks > 0) {
                        ImGui::TextColored(colors.status_warn, "%zu бл. (%zu ID)", rep.missing_blocks, rep.unique_ids);
                    } else {
                        ImGui::TextDisabled("%zu ID блоков", rep.unique_ids);
                    }
                    ImGui::TableSetColumnIndex(4);
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Найти на Modrinth", colors, true)) {
                        search_ns = rep.mod_namespace;
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (!search_ns.empty()) {
                state.open_modrinth_for_missing_mod(search_ns, true);
            }
        }
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }
    if (!datapack_only.empty()) {
        char dph[96];
        std::snprintf(dph, sizeof(dph), "Датапаки / серверные плагины из level.dat (0 бл., %zu)##SessDpOnlyHdr", datapack_only.size());
        if (ImGui::CollapsingHeader(dph)) {
            ImGui::TextDisabled("Не регистрируют модовых блоков в палитрах чанков — докачка клиентских JAR не требуется.");
            for (const auto* rep : datapack_only) {
                ImGui::BulletText("%s", rep->mod_namespace.c_str());
            }
        }
        ImGui::Spacing();
    }

    const float rem_h = std::max(160.0f, ImGui::GetContentRegionAvail().y);
    const float half_h = std::max(85.0f, rem_h * 0.52f);

    ImGui::SeparatorText("Моды этой сессии мира");
    if (state.local_mods.empty()) {
        ImGui::TextDisabled(
            state.session_isolate_global_assets
                ? "Список пуст (изоляция ВКЛ — карта рендерится на чистой ванилле)."
                : "Нет локальных модов (используются общие моды + ванилла).");
    } else if (ImGui::BeginTable(
                   "##LocalModsTbl",
                   3,
                   ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                       ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                   ImVec2(0.0f, half_h))) {
        ImGui::TableSetupColumn("Вкл", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("Файл мода", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Приоритет / Действие", ImGuiTableColumnFlags_WidthFixed, 134.0f);
        ImGui::TableHeadersRow();

        int remove_idx = -1;
        int move_idx = -1;
        int move_delta = 0;
        for (std::size_t i = 0; i < state.local_mods.size(); ++i) {
            auto& m = state.local_mods[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableSetColumnIndex(0);
            bool en = m.enabled;
            if (ImGui::Checkbox("##lmod_en", &en)) {
                state.set_local_mod_enabled(i, en);
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(m.display_name.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", mmep::io::path_to_utf8(m.path).c_str());
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::BeginDisabled(i == 0);
            if (ImGui::SmallButton("^")) { move_idx = static_cast<int>(i); move_delta = -1; }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 3.0f);
            ImGui::BeginDisabled(i + 1 >= state.local_mods.size());
            if (ImGui::SmallButton("v")) { move_idx = static_cast<int>(i); move_delta = +1; }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::SmallButton("Убрать")) {
                remove_idx = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (move_idx >= 0) {
            state.move_local_mod(static_cast<std::size_t>(move_idx), move_delta);
        }
        if (remove_idx >= 0) {
            state.remove_local_mod(static_cast<std::size_t>(remove_idx));
        }
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Ресурспаки этой сессии мира (сверху вниз — приоритет)");
    if (state.local_resource_packs.empty()) {
        ImGui::TextDisabled(
            state.session_isolate_global_assets
                ? "Нет локальных ресурспаков (общие отключены изоляцией)."
                : "Нет локальных ресурспаков (используются общие).");
    } else if (ImGui::BeginTable(
                   "##LocalRpsTbl",
                   3,
                   ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                       ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                   ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Вкл", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("Ресурспак", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Приоритет / Действие", ImGuiTableColumnFlags_WidthFixed, 134.0f);
        ImGui::TableHeadersRow();

        int remove_rp = -1;
        int move_rp = -1;
        int move_rp_d = 0;
        for (std::size_t i = 0; i < state.local_resource_packs.size(); ++i) {
            auto& rp = state.local_resource_packs[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i + 1000));
            ImGui::TableSetColumnIndex(0);
            bool en = rp.enabled;
            if (ImGui::Checkbox("##lrp_en", &en)) {
                state.set_local_resource_pack_enabled(i, en);
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(rp.display_name.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::BeginDisabled(i == 0);
            if (ImGui::SmallButton("^")) { move_rp = static_cast<int>(i); move_rp_d = -1; }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 3.0f);
            ImGui::BeginDisabled(i + 1 >= state.local_resource_packs.size());
            if (ImGui::SmallButton("v")) { move_rp = static_cast<int>(i); move_rp_d = +1; }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::SmallButton("Убрать")) {
                remove_rp = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (move_rp >= 0) {
            state.move_local_resource_pack(static_cast<std::size_t>(move_rp), move_rp_d);
        }
        if (remove_rp >= 0) {
            state.remove_local_resource_pack(static_cast<std::size_t>(remove_rp));
        }
    }
}

void draw_instances_tab_prism(SDL_Window* window, AppState& state, const UiColors& colors) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();
    ImGui::BeginDisabled(non_stream_busy);
    if (draw_icon_button(UiIcon::Folder, "Сканировать папку инстанса...", colors, true, ImVec2(245.0f, 28.0f))) {
        open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
    }
    ImGui::SameLine();
    if (draw_icon_button(UiIcon::Refresh, "Обновить список", colors, false, ImVec2(165.0f, 28.0f))) {
        state.refresh_local_instances();
    }
    ImGui::EndDisabled();
    ImGui::Spacing();

    if (state.local_instances.empty()) {
        ImGui::TextDisabled("Сборки Prism Launcher / MultiMC / .minecraft не найдены.");
        ImGui::TextDisabled("Укажите папку любого инстанса кнопкой выше — MMEP подхватит все моды, ресурспаки и миры.");
        return;
    }

    if (ImGui::BeginChild("##PrismInstGrid", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
            const auto& inst = state.local_instances[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
            if (ImGui::BeginChild("##InstCard", ImVec2(0.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                const std::string_view launcher_sv = mmep::assets::launcher_kind_name(inst.launcher);
                const ImVec2 ip = ImGui::GetCursorScreenPos();
                draw_ui_icon(
                    ImGui::GetWindowDrawList(),
                    ip,
                    22.0f,
                    launcher_icon_for_name(launcher_sv),
                    launcher_tint_for_name(launcher_sv));
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 30.0f);
                ImGui::Text("%s", inst.name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("[%.*s] — модов: %zu | ресурспаков: %zu | миров: %zu",
                                    static_cast<int>(launcher_sv.size()),
                                    launcher_sv.data(),
                                    inst.mods.size(),
                                    inst.resource_packs.size(),
                                    inst.worlds.size());

                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 30.0f);
                ImGui::BeginDisabled(non_stream_busy);
                if (state.session != nullptr) {
                    if (draw_icon_small_button(UiIcon::World, "В эту карту (сессия)", colors, true)) {
                        state.selected_instance_idx = static_cast<int>(i);
                        state.apply_instance_assets_to_session(inst, true);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Применить моды, паки и client.jar этой сборки ТОЛЬКО к текущей открытой карте (с изоляцией)");
                    }
                    ImGui::SameLine(0.0f, 6.0f);
                }
                if (draw_icon_small_button(UiIcon::ModPuzzle, "В общий стек", colors, state.session == nullptr)) {
                    state.selected_instance_idx = static_cast<int>(i);
                    state.apply_instance_assets(inst);
                }
                if (!inst.worlds.empty()) {
                    ImGui::Spacing();
                    for (std::size_t wi = 0; wi < inst.worlds.size(); ++wi) {
                        if (wi > 0 && (wi % 3) != 0) {
                            ImGui::SameLine(0.0f, 6.0f);
                        }
                        ImGui::PushID(static_cast<int>(wi));
                        if (draw_icon_small_button(UiIcon::World, inst.worlds[wi].name.c_str(), colors)) {
                            state.selected_instance_idx = static_cast<int>(i);
                            if (state.vfs_indexed_files == 0) {
                                state.apply_instance_assets(inst);
                            }
                            state.open_world(inst.worlds[wi].path);
                            if (state.active_workspace == StudioWorkspace::Resources) {
                                state.set_studio_workspace(StudioWorkspace::Overview);
                            }
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndDisabled();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void draw_mod_adapters_tab_prism(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();
    const auto adapters = state.mod_adapters;

    std::map<std::string, std::size_t> missing_counts;
    std::size_t missing_instances = 0;
    {
        std::lock_guard lock(state.job.mutex);
        if (state.job.has_mesh_stats) {
            missing_counts = state.job.last_mesh_stats.missing_block_counts;
            for (const auto& [bid, cnt] : missing_counts) {
                (void)bid;
                missing_instances += cnt;
            }
        }
    }

    if (ImGui::BeginChild("##PrismAdaptersMain", ImVec2(0.0f, body_h), ImGuiChildFlags_None)) {
        ImGui::SeparatorText("Адаптеры модов (API v2)");

        const std::size_t total_rules = adapters ? adapters->total_rule_count() : 0;
        const std::size_t geom_cnt = adapters ? adapters->geometry_template_count() : 0;
        const std::size_t alias_cnt = adapters ? adapters->block_alias_count() : 0;
        const std::size_t tex_cnt = adapters ? adapters->texture_alias_count() : 0;
        const std::size_t tint_cnt = adapters ? adapters->block_tint_count() : 0;
        const std::size_t alpha_cnt = adapters ? adapters->alpha_override_count() : 0;
        const std::size_t hidden_cnt = adapters ? adapters->hidden_block_count() : 0;
        const std::size_t src_cnt = adapters ? adapters->loaded_sources().size() : 0;

        ImGui::TextWrapped(
            "Загружено правил: %zu (геометрия v2: %zu | алиасы: %zu | текстуры: %zu | оттенки: %zu | альфа: %zu | скрытые: %zu)",
            total_rules, geom_cnt, alias_cnt, tex_cnt, tint_cnt, alpha_cnt, hidden_cnt);
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
        ImGui::TextWrapped(
            "Встроенные C++ кодеки (9): LittleTiles, Chisels & Bits, Yuushya, Create (+CTM/Vault/Tank), FramedBlocks, Domum Ornamentum, API v2, Athena CTM, CTM/Fusion.");
        ImGui::PopStyleColor();

        ImGui::Spacing();

        // Блок генерации v2 JSON-шаблона для неизвестных блоков текущей сцены
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
        if (ImGui::BeginChild(
                "##AdapterGenBox",
                ImVec2(0.0f, 0.0f),
                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            if (!missing_counts.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                ImGui::TextWrapped(
                    "В текущей 3D-сцене найдено неизвестных блоков: %zu видов (%zu шт.)",
                    missing_counts.size(),
                    missing_instances);
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, colors.status_ok);
                ImGui::TextWrapped(
                    "В текущей 3D-сцене неизвестных блоков нет (0 видов). Можно сохранить пустой стартовый шаблон API v2.");
                ImGui::PopStyleColor();
            }

            ImGui::Spacing();
            ImGui::BeginDisabled(non_stream_busy);
            if (draw_icon_button(
                    UiIcon::Save,
                    "Шаблон mmep_adapter.json...",
                    colors,
                    !missing_counts.empty(),
                    ImVec2(0.0f, 28.0f))) {
                open_native_dialog(window, state, DialogAction::SaveAdapterTemplateJson);
            }
            if (ImGui::IsItemHovered()) {
                if (!missing_counts.empty()) {
                    std::string tip = "Сгенерировать валидный JSON схемы v2 (geometry_templates) для всех неизвестных блоков сцены:";
                    std::size_t shown = 0;
                    for (const auto& [bid, cnt] : missing_counts) {
                        if (shown >= 8) {
                            tip += "\n  ...и ещё " + std::to_string(missing_counts.size() - shown) + " видов";
                            break;
                        }
                        tip += "\n  • " + bid + " (" + std::to_string(cnt) + ")";
                        ++shown;
                    }
                    ImGui::SetTooltip("%s", tip.c_str());
                } else {
                    ImGui::SetTooltip("Сохранить пустой валидный шаблон mmep_adapter.json (schema_version: 2).");
                }
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::Refresh, "Обновить", colors, false, ImVec2(0.0f, 28.0f))) {
                state.reload_mod_adapters();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Перечитать mmep_adapter.json из VFS и папок adapters/ и обновить 3D-сцену");
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::Folder, "Папка adapters/", colors, false, ImVec2(0.0f, 28.0f))) {
                const auto adir = state.user_adapters_dir();
                if (!adir.empty()) {
                    std::error_code ec;
                    std::filesystem::create_directories(adir, ec);
                    (void)open_path_in_os(adir, &state);
                }
            }
            if (ImGui::IsItemHovered()) {
                const auto adir = state.user_adapters_dir();
                ImGui::SetTooltip("Открыть пользовательскую папку адаптеров:\n%s",
                                  mmep::io::path_to_utf8(adir).c_str());
            }
            // Вторая строка: встроенная документация API v2 (ЛКМ открыть, ПКМ скопировать/сохранить .md)
            if (draw_icon_button(UiIcon::Layers, "Справка API v2 (ПКМ: копировать/сохранить)", colors, false, ImVec2(0.0f, 26.0f))) {
                const auto doc = state.materialize_embedded_doc(false);
                if (!doc.empty()) {
                    (void)open_path_in_os(doc, &state);
                } else {
                    state.show_toast("Не удалось открыть встроенный MODDING_API.md");
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("ЛКМ — открыть встроенный MODDING_API.md\nПКМ — скопировать в буфер обмена или сохранить файл .md");
            }
            if (ImGui::BeginPopupContextItem("##ModdingApiDocCtx")) {
                if (ImGui::MenuItem("Скопировать MODDING_API.md в буфер обмена")) {
                    const std::string copy_str(state.embedded_modding_api_markdown());
                    ImGui::SetClipboardText(copy_str.c_str());
                    state.show_toast("MODDING_API.md скопирован в буфер обмена!");
                }
                if (ImGui::MenuItem("Сохранить MODDING_API.md как файл...")) {
                    open_native_dialog(window, state, DialogAction::SaveEmbeddedModdingApiDoc);
                }
                if (ImGui::MenuItem("Открыть в редакторе")) {
                    const auto doc = state.materialize_embedded_doc(false);
                    if (!doc.empty()) (void)open_path_in_os(doc, &state);
                }
                ImGui::EndPopup();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Spacing();

        if (adapters && src_cnt > 0) {
            char src_hdr[96];
            std::snprintf(src_hdr, sizeof(src_hdr), "Источники адаптеров (%zu)##AdaptersSrcHdr", src_cnt);
            if (ImGui::CollapsingHeader(src_hdr)) {
                for (const auto& src : adapters->loaded_sources()) {
                    ImGui::BulletText("%s", src.c_str());
                }
            }
            ImGui::Spacing();
        }

        // Строка фильтра + категории правил
        {
            const ImVec2 ic_pos = ImGui::GetCursorScreenPos();
            draw_ui_icon(
                ImGui::GetWindowDrawList(),
                ImVec2(ic_pos.x + 2.0f, ic_pos.y + 4.0f),
                15.0f,
                UiIcon::Search,
                ImGui::ColorConvertFloat4ToU32(colors.text_muted));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22.0f);
            ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - (state.adapter_rule_filter.empty() ? 4.0f : 68.0f)));
            input_text_mod("##AdapterRuleFilter", state.adapter_rule_filter);
            if (state.adapter_rule_filter.empty() && !ImGui::IsItemActive()) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                    ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                    "Фильтр правил (ID блока, примитив, цель)...");
            }
            if (!state.adapter_rule_filter.empty()) {
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Сброс##AdapterFilterReset")) {
                    state.adapter_rule_filter.clear();
                }
            }

            static constexpr const char* kCatLabels[] = {
                "Все", "Геометрия v2", "Алиасы", "Текстуры", "Оттенки", "Альфа", "Скрытые"
            };
            for (int ci = 0; ci < 7; ++ci) {
                if (ci > 0) ImGui::SameLine(0.0f, 3.0f);
                const bool act = (state.adapter_rule_category == ci);
                if (act) {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                char lbl[48];
                std::snprintf(lbl, sizeof(lbl), "%s##AdCatChip_%d", kCatLabels[ci], ci);
                if (ImGui::SmallButton(lbl)) {
                    state.adapter_rule_category = ci;
                }
                if (act) ImGui::PopStyleColor(4);
            }
        }

        ImGui::Spacing();

        struct AdapterRuleRow {
            int category = 0;
            const char* kind_label = "";
            ImVec4 kind_color{};
            std::string key;
            std::string detail;
            std::string tooltip;
            bool has_swatch = false;
            std::array<std::uint8_t, 4> swatch_rgba{255, 255, 255, 255};
        };

        auto prim_kind_name = [](mmep::assets::ParametricPrimitiveKind k) noexcept -> const char* {
            switch (k) {
                case mmep::assets::ParametricPrimitiveKind::Box:        return "box";
                case mmep::assets::ParametricPrimitiveKind::Cylinder:   return "cylinder";
                case mmep::assets::ParametricPrimitiveKind::SlopedRoof: return "sloped_roof";
                case mmep::assets::ParametricPrimitiveKind::SignBoard:  return "sign_board";
            }
            return "box";
        };
        auto format_tint = [](const mmep::assets::AdapterTintSpec& t) -> std::string {
            switch (t.kind) {
                case mmep::assets::AdapterTintKind::None:    return "none";
                case mmep::assets::AdapterTintKind::Grass:   return "grass";
                case mmep::assets::AdapterTintKind::Foliage: return "foliage";
                case mmep::assets::AdapterTintKind::Water:   return "water";
                case mmep::assets::AdapterTintKind::Fixed: {
                    char hex[16];
                    std::snprintf(hex, sizeof(hex), "#%02X%02X%02X",
                                  t.fixed_rgba[0], t.fixed_rgba[1], t.fixed_rgba[2]);
                    return hex;
                }
            }
            return "none";
        };
        auto alpha_name = [](mmep::assets::AlphaClass a) noexcept -> const char* {
            switch (a) {
                case mmep::assets::AlphaClass::Opaque:      return "opaque";
                case mmep::assets::AlphaClass::Cutout:      return "cutout";
                case mmep::assets::AlphaClass::Translucent: return "translucent";
            }
            return "opaque";
        };

        std::vector<AdapterRuleRow> rows;
        if (adapters) {
            rows.reserve(total_rules);

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 1) {
                for (const auto& [bid, rule] : adapters->geometry_templates()) {
                    AdapterRuleRow r{};
                    r.category = 1;
                    r.kind_label = "Геометрия v2";
                    r.kind_color = colors.accent_hover;
                    r.key = bid;

                    std::string prims_summary;
                    std::string tip = "Шаблон v2: " + bid;
                    std::size_t per_face_cnt = 0;
                    for (std::size_t pi = 0; pi < rule.primitives.size(); ++pi) {
                        const auto& p = rule.primitives[pi];
                        if (pi > 0) prims_summary += ", ";
                        prims_summary += prim_kind_name(p.kind);
                        std::size_t pfaces = 0;
                        for (const auto& ft : p.face_textures) {
                            if (!ft.empty()) ++pfaces;
                        }
                        per_face_cnt += pfaces;
                        if (pi < 8) {
                            tip += "\n  [" + std::to_string(pi) + "] " + prim_kind_name(p.kind);
                            if (!p.texture.empty()) tip += " tex=" + p.texture;
                            if (pfaces > 0) tip += " faces=" + std::to_string(pfaces);
                            if (p.rotation_deg[0] != 0.0f || p.rotation_deg[1] != 0.0f || p.rotation_deg[2] != 0.0f) {
                                char rbuf[64];
                                std::snprintf(rbuf, sizeof(rbuf), " rot=[%.1f,%.1f,%.1f]",
                                              p.rotation_deg[0], p.rotation_deg[1], p.rotation_deg[2]);
                                tip += rbuf;
                            }
                        }
                    }
                    r.detail = std::to_string(rule.primitives.size()) + " прим. [" + prims_summary + "]";
                    if (rule.facing_rotate) r.detail += " | facing";
                    if (per_face_cnt > 0) r.detail += " | faces:" + std::to_string(per_face_cnt);
                    if (rule.rotation_deg[0] != 0.0f || rule.rotation_deg[1] != 0.0f || rule.rotation_deg[2] != 0.0f) {
                        char rbuf[64];
                        std::snprintf(rbuf, sizeof(rbuf), " | rot=[%.0f,%.0f,%.0f]",
                                      rule.rotation_deg[0], rule.rotation_deg[1], rule.rotation_deg[2]);
                        r.detail += rbuf;
                    }
                    r.tooltip = std::move(tip);
                    rows.push_back(std::move(r));
                }
            }

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 2) {
                for (const auto& [bid, rule] : adapters->block_aliases()) {
                    AdapterRuleRow r{};
                    r.category = 2;
                    r.kind_label = "Алиас блока";
                    r.kind_color = ImVec4(0.48f, 0.78f, 0.96f, 1.0f);
                    r.key = bid;
                    r.detail = "-> " + rule.target_block_id;
                    if (!rule.property_overrides.empty()) {
                        r.detail += " (" + std::to_string(rule.property_overrides.size()) + " св-в)";
                    }
                    if (rule.tint.has_value()) {
                        r.detail += " | tint=" + format_tint(*rule.tint);
                        if (rule.tint->kind == mmep::assets::AdapterTintKind::Fixed) {
                            r.has_swatch = true;
                            r.swatch_rgba = rule.tint->fixed_rgba;
                        }
                    }
                    rows.push_back(std::move(r));
                }
            }

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 3) {
                for (const auto& [src_t, dst_t] : adapters->texture_aliases()) {
                    AdapterRuleRow r{};
                    r.category = 3;
                    r.kind_label = "Алиас текстуры";
                    r.kind_color = ImVec4(0.75f, 0.62f, 0.94f, 1.0f);
                    r.key = src_t;
                    r.detail = "-> " + dst_t;
                    rows.push_back(std::move(r));
                }
            }

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 4) {
                for (const auto& [bid, spec] : adapters->block_tints()) {
                    AdapterRuleRow r{};
                    r.category = 4;
                    r.kind_label = "Оттенок";
                    r.kind_color = colors.status_ok;
                    r.key = bid;
                    r.detail = format_tint(spec);
                    if (spec.kind == mmep::assets::AdapterTintKind::Fixed) {
                        r.has_swatch = true;
                        r.swatch_rgba = spec.fixed_rgba;
                    }
                    rows.push_back(std::move(r));
                }
            }

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 5) {
                for (const auto& [bid, ac] : adapters->alpha_overrides()) {
                    AdapterRuleRow r{};
                    r.category = 5;
                    r.kind_label = "Альфа";
                    r.kind_color = ImVec4(0.92f, 0.78f, 0.44f, 1.0f);
                    r.key = bid;
                    r.detail = alpha_name(ac);
                    rows.push_back(std::move(r));
                }
            }

            if (state.adapter_rule_category == 0 || state.adapter_rule_category == 6) {
                for (const auto& bid : adapters->hidden_technical_blocks()) {
                    AdapterRuleRow r{};
                    r.category = 6;
                    r.kind_label = "Скрытый";
                    r.kind_color = colors.text_muted;
                    r.key = bid;
                    r.detail = "Технический блок (пропускается без куба)";
                    rows.push_back(std::move(r));
                }
            }
        }

        if (!state.adapter_rule_filter.empty()) {
            std::erase_if(rows, [&](const AdapterRuleRow& r) {
                return !icontains(r.key, state.adapter_rule_filter) &&
                       !icontains(r.detail, state.adapter_rule_filter) &&
                       !icontains(r.kind_label, state.adapter_rule_filter);
            });
        }
        std::sort(rows.begin(), rows.end(), [](const AdapterRuleRow& a, const AdapterRuleRow& b) {
            if (a.category != b.category) return a.category < b.category;
            return a.key < b.key;
        });

        const float tbl_h = std::max(140.0f, ImGui::GetContentRegionAvail().y);
        if (ImGui::BeginTable(
                "##PrismAdapterRulesTbl",
                3,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp |
                    ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate,
                ImVec2(0.0f, tbl_h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort, 114.0f, 0);
            ImGui::TableSetupColumn("ID блока / текстуры", ImGuiTableColumnFlags_WidthStretch, 1.5f, 1);
            ImGui::TableSetupColumn("Правило / параметры", ImGuiTableColumnFlags_WidthStretch, 1.8f, 2);
            ImGui::TableHeadersRow();

            if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                if (sort_specs->SpecsCount > 0) {
                    const ImGuiTableColumnSortSpecs& sp = sort_specs->Specs[0];
                    const bool asc = (sp.SortDirection != ImGuiSortDirection_Descending);
                    std::sort(rows.begin(), rows.end(), [&](const AdapterRuleRow& a, const AdapterRuleRow& b) {
                        int cmp = 0;
                        if (sp.ColumnUserID == 0) {
                            cmp = (a.category < b.category) ? -1 : ((a.category > b.category) ? 1 : a.key.compare(b.key));
                        } else if (sp.ColumnUserID == 1) {
                            cmp = a.key.compare(b.key);
                            if (cmp == 0) cmp = (a.category < b.category) ? -1 : ((a.category > b.category) ? 1 : 0);
                        } else {
                            cmp = a.detail.compare(b.detail);
                            if (cmp == 0) cmp = a.key.compare(b.key);
                        }
                        return asc ? (cmp < 0) : (cmp > 0);
                    });
                }
                sort_specs->SpecsDirty = false;
            }

            if (rows.empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("Нет загруженных правил по текущему фильтру.");
            } else {
                for (std::size_t ri = 0; ri < rows.size(); ++ri) {
                    const auto& r = rows[ri];
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(ri));

                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextColored(r.kind_color, "%s", r.kind_label);

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(r.key.c_str());

                    ImGui::TableSetColumnIndex(2);
                    if (r.has_swatch) {
                        const ImVec2 p = ImGui::GetCursorScreenPos();
                        const ImU32 col = IM_COL32(r.swatch_rgba[0], r.swatch_rgba[1], r.swatch_rgba[2], 255);
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(p.x, p.y + 2.0f),
                            ImVec2(p.x + 12.0f, p.y + 14.0f),
                            col,
                            2.0f);
                        ImGui::GetWindowDrawList()->AddRect(
                            ImVec2(p.x, p.y + 2.0f),
                            ImVec2(p.x + 12.0f, p.y + 14.0f),
                            IM_COL32(255, 255, 255, 90),
                            2.0f);
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 17.0f);
                    }
                    ImGui::TextUnformatted(r.detail.c_str());
                    if (!r.tooltip.empty() && ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", r.tooltip.c_str());
                    }

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
}

void draw_lua_plugins_tab_prism(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h) {
    const bool non_stream_busy = state.is_job_running() && !state.is_streaming_3d_running();
    const auto registry = state.lua_plugins;
    const float actions_w = 212.0f;
    const float table_area_w = std::max(260.0f, ImGui::GetContentRegionAvail().x - actions_w - 10.0f);

    if (ImGui::BeginChild("##PrismLuaLeft", ImVec2(table_area_w, body_h), ImGuiChildFlags_None)) {
        ImGui::SeparatorText("Менеджер плагинов MMEP (Lua 5.4, песочница)");

        const std::size_t total_cnt = registry ? registry->total_plugin_count() : 0;
        const std::size_t active_cnt = registry ? registry->active_plugin_count() : 0;
        const std::size_t handles_cnt = registry ? registry->handled_pattern_count() : 0;
        std::size_t error_cnt = 0;
        if (registry) {
            for (const auto& p : registry->plugins()) {
                if (!p.valid || p.runtime_tripped() || p.runtime_error_count() > 0) {
                    ++error_cnt;
                }
            }
        }

        ImGui::Text(
            "Активно: %zu / %zu | Шаблонов блоков (handles): %zu",
            active_cnt, total_cnt, handles_cnt);
        if (error_cnt > 0) {
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::TextColored(colors.status_err, "С ошибками: %zu", error_cnt);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_ok);
        ImGui::TextWrapped(
            "Песочница Lua 5.4: без os/io/сети/loadfile | лимиты: 50K оп./блок, 8 МиБ ОЗУ | 0%% накладных расходов на ванильные блоки.");
        ImGui::PopStyleColor();

        ImGui::Spacing();

        // Поиск + фильтры статуса
        {
            const ImVec2 ic_pos = ImGui::GetCursorScreenPos();
            draw_ui_icon(
                ImGui::GetWindowDrawList(),
                ImVec2(ic_pos.x + 2.0f, ic_pos.y + 4.0f),
                15.0f,
                UiIcon::Search,
                ImGui::ColorConvertFloat4ToU32(colors.text_muted));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 22.0f);
            ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 240.0f));
            input_text_mod("##LuaPluginSearch", state.lua_plugin_filter);
            if (state.lua_plugin_filter.empty() && !ImGui::IsItemActive()) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                    ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                    "Фильтр плагинов (имя, автор, ID блока)...");
            }

            static constexpr const char* kLuaStLabels[] = {"Все", "Вкл", "Выкл", "Ошибки"};
            for (int si = 0; si < 4; ++si) {
                ImGui::SameLine(0.0f, si == 0 ? 8.0f : 3.0f);
                const bool act = (state.lua_plugin_status_filter == si);
                if (act) {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                char lbl[40];
                std::snprintf(lbl, sizeof(lbl), "%s##LuaStChip_%d", kLuaStLabels[si], si);
                if (ImGui::SmallButton(lbl)) {
                    state.lua_plugin_status_filter = si;
                }
                if (act) ImGui::PopStyleColor(4);
            }
        }

        ImGui::Spacing();
        const float detail_h = 112.0f;
        const float list_h = std::max(140.0f, ImGui::GetContentRegionAvail().y - detail_h - 8.0f);

        std::string pending_toggle_id;
        bool pending_toggle_val = false;

        if (ImGui::BeginTable(
                "##PrismLuaPluginsTable",
                5,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, list_h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("##En", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, 30.0f);
            ImGui::TableSetupColumn("Плагин MMEP", ImGuiTableColumnFlags_WidthStretch, 2.2f);
            ImGui::TableSetupColumn("Версия / Автор", ImGuiTableColumnFlags_WidthFixed, 126.0f);
            ImGui::TableSetupColumn("Блоки", ImGuiTableColumnFlags_WidthFixed, 56.0f);
            ImGui::TableSetupColumn("Статус", ImGuiTableColumnFlags_WidthFixed, 84.0f);
            ImGui::TableHeadersRow();

            if (!registry || registry->plugins().empty()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled(
                    "Lua-плагинов пока нет. Нажмите «+ Добавить плагин (.lua)...» или «Создать шаблон (.lua)» справа.");
            } else {
                const auto& plist = registry->plugins();
                for (std::size_t i = 0; i < plist.size(); ++i) {
                    const auto& pl = plist[i];
                    const bool has_err = !pl.valid || pl.runtime_tripped() || pl.runtime_error_count() > 0;
                    if (state.lua_plugin_status_filter == 1 && !(pl.enabled && pl.valid && !pl.runtime_tripped())) continue;
                    if (state.lua_plugin_status_filter == 2 && pl.enabled) continue;
                    if (state.lua_plugin_status_filter == 3 && !has_err) continue;
                    if (!state.lua_plugin_filter.empty()) {
                        bool match = icontains(pl.name, state.lua_plugin_filter) ||
                                     icontains(pl.id, state.lua_plugin_filter) ||
                                     icontains(pl.author, state.lua_plugin_filter) ||
                                     icontains(pl.source_label, state.lua_plugin_filter);
                        if (!match) {
                            for (const auto& h : pl.handles) {
                                if (icontains(h, state.lua_plugin_filter)) {
                                    match = true;
                                    break;
                                }
                            }
                        }
                        if (!match) continue;
                    }

                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));

                    ImGui::TableSetColumnIndex(0);
                    bool en = pl.enabled;
                    ImGui::BeginDisabled(non_stream_busy);
                    if (ImGui::Checkbox("##LuaEnChk", &en)) {
                        pending_toggle_id = pl.id;
                        pending_toggle_val = en;
                    }
                    ImGui::EndDisabled();

                    ImGui::TableSetColumnIndex(1);
                    const bool sel = (state.selected_lua_plugin_idx == static_cast<int>(i));
                    if (!pl.enabled) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                    }
                    const std::string row_lbl = pl.name + "##luarow_" + std::to_string(i);
                    if (ImGui::Selectable(row_lbl.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns)) {
                        state.selected_lua_plugin_idx = static_cast<int>(i);
                        state.lua_plugin_delete_confirm_id.clear();
                    }
                    if (!pl.enabled) {
                        ImGui::PopStyleColor();
                    }

                    ImGui::TableSetColumnIndex(2);
                    std::string ver_auth;
                    if (!pl.version.empty()) ver_auth = "v" + pl.version;
                    if (!pl.author.empty()) {
                        if (!ver_auth.empty()) ver_auth += " · ";
                        ver_auth += pl.author;
                    }
                    ImGui::TextDisabled("%s", ver_auth.empty() ? "--" : ver_auth.c_str());

                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextDisabled("%zu", pl.handles.size());

                    ImGui::TableSetColumnIndex(4);
                    if (!pl.valid) {
                        ImGui::TextColored(colors.status_err, "Ошибка");
                    } else if (pl.runtime_tripped()) {
                        ImGui::TextColored(colors.status_err, "Откл.(сбой)");
                    } else if (!pl.enabled) {
                        ImGui::TextDisabled("Выкл");
                    } else if (pl.runtime_error_count() > 0) {
                        ImGui::TextColored(colors.status_warn, "Ош.(%llu)",
                                           static_cast<unsigned long long>(pl.runtime_error_count()));
                    } else {
                        ImGui::TextColored(colors.status_ok, "Активен");
                    }

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }

        if (!pending_toggle_id.empty()) {
            state.set_lua_plugin_enabled(pending_toggle_id, pending_toggle_val);
        }

        // Нижняя карточка деталей выбранного Lua-плагина
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
        if (ImGui::BeginChild("##LuaDetailBox", ImVec2(0.0f, detail_h), ImGuiChildFlags_Borders)) {
            if (registry && state.selected_lua_plugin_idx >= 0 &&
                state.selected_lua_plugin_idx < static_cast<int>(registry->plugins().size())) {
                const auto& pl = registry->plugins()[static_cast<std::size_t>(state.selected_lua_plugin_idx)];
                ImGui::TextUnformatted(pl.name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("(ID: %s | файл: %s)", pl.id.c_str(), pl.source_label.c_str());
                if (!pl.load_error.empty()) {
                    ImGui::TextColored(colors.status_err, "Ошибка загрузки: %s", pl.load_error.c_str());
                } else if (const std::string rerr = pl.last_runtime_error(); !rerr.empty()) {
                    ImGui::TextColored(colors.status_warn, "Последняя ошибка выполнения (%llu): %s",
                                       static_cast<unsigned long long>(pl.runtime_error_count()),
                                       rerr.c_str());
                }
                if (!pl.description.empty()) {
                    ImGui::TextWrapped("%s", pl.description.c_str());
                }
                if (!pl.handles.empty()) {
                    std::string hlist = "Блоки (handles): ";
                    for (std::size_t hi = 0; hi < std::min<std::size_t>(pl.handles.size(), 8); ++hi) {
                        if (hi > 0) hlist += ", ";
                        hlist += pl.handles[hi];
                    }
                    if (pl.handles.size() > 8) {
                        hlist += " (+ещё " + std::to_string(pl.handles.size() - 8) + ")";
                    }
                    ImGui::TextDisabled("%s", hlist.c_str());
                }
                if (!pl.file_path.empty()) {
                    ImGui::TextDisabled("Путь: %s", mmep::io::path_to_utf8(pl.file_path).c_str());
                }
            } else {
                ImGui::TextDisabled("Выберите Lua-плагин в таблице выше, чтобы увидеть обрабатываемые блоки, автора и диагностику.");
                ImGui::TextWrapped("Как создать плагин через ИИ: нажмите ПКМ по кнопке «Гайд AI (SKILL.md)» справа, скопируйте скилл и отправьте его ИИ вместе с выводом `mmep-cli inspect-mod <mod.jar>`.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);

    // Правая вертикальная панель действий менеджера плагинов MMEP
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
    if (ImGui::BeginChild("##PrismLuaActions", ImVec2(actions_w, body_h), ImGuiChildFlags_Borders)) {
        ImGui::BeginDisabled(non_stream_busy);

        if (draw_icon_button(UiIcon::Plus, "Добавить плагин (.lua)", colors, true, ImVec2(-1.0f, 30.0f))) {
            open_native_dialog(window, state, DialogAction::AddLuaPluginFile);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Установить один или несколько .lua файлов в папку plugins/ и сразу применить");
        }
        if (draw_icon_button(UiIcon::Save, "Создать шаблон (.lua)", colors, false, ImVec2(-1.0f, 28.0f))) {
            open_native_dialog(window, state, DialogAction::SaveLuaPluginTemplate);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Сохранить готовый стартовый Lua-плагин (с неизвестными блоками текущей сцены)");
        }
        if (draw_icon_button(UiIcon::Refresh, "Обновить плагины", colors, false, ImVec2(-1.0f, 28.0f))) {
            state.reload_lua_plugins();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Перечитать папку plugins/ и перестроить 3D-сцену");
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const bool has_plugins = registry && !registry->plugins().empty();
        const bool has_sel = registry &&
            state.selected_lua_plugin_idx >= 0 &&
            state.selected_lua_plugin_idx < static_cast<int>(registry->plugins().size());

        ImGui::BeginDisabled(!has_plugins);
        if (draw_icon_button(UiIcon::Check, "Включить все", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.set_all_lua_plugins_enabled(true);
        }
        if (draw_icon_button(UiIcon::Stop, "Выключить все", colors, false, ImVec2(-1.0f, 26.0f))) {
            state.set_all_lua_plugins_enabled(false);
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (draw_icon_button(UiIcon::Folder, "Папка plugins/", colors, false, ImVec2(-1.0f, 26.0f))) {
            const auto pdir = state.user_plugins_dir();
            if (!pdir.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(pdir, ec);
                (void)open_path_in_os(pdir, &state);
            }
        }
        if (ImGui::IsItemHovered()) {
            const auto pdir = state.user_plugins_dir();
            ImGui::SetTooltip("Открыть пользовательскую папку Lua-плагинов:\n%s",
                              mmep::io::path_to_utf8(pdir).c_str());
        }
        if (draw_icon_button(UiIcon::Layers, "Гайд AI (SKILL.md)", colors, false, ImVec2(-1.0f, 26.0f))) {
            const auto doc = state.materialize_embedded_doc(true);
            if (!doc.empty()) {
                (void)open_path_in_os(doc, &state);
            } else {
                state.show_toast("Не удалось открыть встроенный MMEP_LUA_SKILL.md.");
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("ЛКМ — открыть встроенный MMEP_LUA_SKILL.md (работает без папки docs/)\nПКМ — скопировать в буфер обмена для ИИ или сохранить .md на диск");
        }
        if (ImGui::BeginPopupContextItem("##LuaSkillDocCtx")) {
            if (ImGui::MenuItem("Скопировать SKILL.md в буфер (для ИИ)")) {
                const std::string copy_str(state.embedded_lua_skill_markdown());
                ImGui::SetClipboardText(copy_str.c_str());
                state.show_toast("MMEP_LUA_SKILL.md скопирован в буфер обмена!");
            }
            if (ImGui::MenuItem("Сохранить MMEP_LUA_SKILL.md на диск...")) {
                open_native_dialog(window, state, DialogAction::SaveEmbeddedLuaSkillDoc);
            }
            if (ImGui::MenuItem("Открыть в редакторе")) {
                const auto doc = state.materialize_embedded_doc(true);
                if (!doc.empty()) (void)open_path_in_os(doc, &state);
            }
            ImGui::EndPopup();
        }
        if (draw_icon_button(UiIcon::Copy, "Копировать SKILL (ИИ)", colors, false, ImVec2(-1.0f, 26.0f))) {
            const std::string copy_str(state.embedded_lua_skill_markdown());
            ImGui::SetClipboardText(copy_str.c_str());
            state.show_toast("MMEP_LUA_SKILL.md скопирован в буфер обмена!");
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Мгновенно скопировать встроенный скилл Lua-API в буфер обмена (Ctrl+V в чат с ИИ)");
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginDisabled(!has_sel);
        if (has_sel) {
            const auto& sel_pl = registry->plugins()[static_cast<std::size_t>(state.selected_lua_plugin_idx)];
            if (draw_icon_button(UiIcon::Folder, "Открыть файл", colors, false, ImVec2(-1.0f, 26.0f))) {
                if (!sel_pl.file_path.empty()) {
                    (void)open_path_in_os(sel_pl.file_path, &state);
                }
            }
            const bool confirming = (state.lua_plugin_delete_confirm_id == sel_pl.id);
            if (draw_icon_button(
                    UiIcon::Trash,
                    confirming ? "Подтвердить удаление?" : "Удалить плагин",
                    colors,
                    false,
                    ImVec2(-1.0f, 26.0f),
                    ImGui::ColorConvertFloat4ToU32(colors.status_err))) {
                if (confirming) {
                    state.delete_lua_plugin_file(sel_pl.id);
                } else {
                    state.lua_plugin_delete_confirm_id = sel_pl.id;
                }
            }
        } else {
            (void)draw_icon_button(UiIcon::Folder, "Открыть файл", colors, false, ImVec2(-1.0f, 26.0f));
            (void)draw_icon_button(UiIcon::Trash, "Удалить плагин", colors, false, ImVec2(-1.0f, 26.0f),
                                   ImGui::ColorConvertFloat4ToU32(colors.status_err));
        }
        ImGui::EndDisabled();

        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void draw_mods_manager_inner(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    bool is_modal) {
    const float footer_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 3.0f + 18.0f;
    const float body_h = std::max(220.0f, ImGui::GetContentRegionAvail().y - footer_h);

    // Левая боковая панель разделов с иконками (Общие vs Локальные слои ресурсов)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    if (ImGui::BeginChild("##PrismSidebar", ImVec2(210.0f, body_h), ImGuiChildFlags_Borders)) {
        char mods_lbl[48];
        char local_lbl[48];
        char rp_lbl[48];
        char inst_lbl[48];
        char adapters_lbl[64];
        char lua_lbl[64];
        std::snprintf(mods_lbl, sizeof(mods_lbl), "Общие моды (%zu)", state.asset_profile.mods.size());
        std::snprintf(local_lbl, sizeof(local_lbl), "Эта карта (%zu)",
                      state.local_mods.size() + state.local_resource_packs.size());
        std::snprintf(rp_lbl, sizeof(rp_lbl), "Ресурспаки (%zu)", state.asset_profile.resource_packs.size());
        std::snprintf(inst_lbl, sizeof(inst_lbl), "Сборки (%zu)", state.local_instances.size());
        const std::size_t adapter_rules_cnt = state.mod_adapters ? state.mod_adapters->total_rule_count() : 0;
        std::snprintf(adapters_lbl, sizeof(adapters_lbl), "Адаптеры API v2 (%zu)", adapter_rules_cnt);
        const std::size_t lua_total_cnt = state.lua_plugins ? state.lua_plugins->total_plugin_count() : 0;
        std::snprintf(lua_lbl, sizeof(lua_lbl), "Плагины MMEP (%zu)", lua_total_cnt);

        if (state.session != nullptr) {
            if (draw_icon_nav_item(UiIcon::World, local_lbl, state.mods_manager_tab == 1, 30.0f, colors,
                                   ImGui::ColorConvertFloat4ToU32(colors.accent_hover))) {
                state.mods_manager_tab = 1;
            }
            ImGui::Separator();
        }
        if (draw_icon_nav_item(UiIcon::ModPuzzle, mods_lbl, state.mods_manager_tab == 0, 30.0f, colors)) {
            state.mods_manager_tab = 0;
        }
        if (state.session == nullptr) {
            if (draw_icon_nav_item(UiIcon::World, local_lbl, state.mods_manager_tab == 1, 30.0f, colors)) {
                state.mods_manager_tab = 1;
            }
        }
        if (draw_icon_nav_item(UiIcon::ResourcePack, rp_lbl, state.mods_manager_tab == 2, 30.0f, colors)) {
            state.mods_manager_tab = 2;
        }
        if (draw_icon_nav_item(
                UiIcon::JavaJar,
                state.has_vanilla_client_loaded() ? "Клиент JAR (OK)" : "Клиент JAR (!)",
                state.mods_manager_tab == 3,
                30.0f,
                colors,
                state.has_vanilla_client_loaded() ? ImGui::ColorConvertFloat4ToU32(colors.status_ok)
                                                  : ImGui::ColorConvertFloat4ToU32(colors.status_warn))) {
            state.mods_manager_tab = 3;
        }
        if (draw_icon_nav_item(UiIcon::DownloadCloud, "Каталог Modrinth", state.mods_manager_tab == 4, 30.0f, colors)) {
            state.mods_manager_tab = 4;
        }
        if (draw_icon_nav_item(UiIcon::InstanceBox, inst_lbl, state.mods_manager_tab == 5, 30.0f, colors)) {
            state.mods_manager_tab = 5;
        }
        ImGui::Separator();
        if (draw_icon_nav_item(UiIcon::Layers, adapters_lbl, state.mods_manager_tab == 6, 30.0f, colors)) {
            state.mods_manager_tab = 6;
        }
        if (draw_icon_nav_item(UiIcon::ModPuzzle, lua_lbl, state.mods_manager_tab == 7, 30.0f, colors,
                               ImGui::ColorConvertFloat4ToU32(colors.accent_hover))) {
            state.mods_manager_tab = 7;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, 10.0f);

    // Основное содержимое выбранного раздела
    if (ImGui::BeginChild("##PrismMainBody", ImVec2(0.0f, body_h), ImGuiChildFlags_None)) {
        const float inner_h = std::max(180.0f, ImGui::GetContentRegionAvail().y);
        if (state.mods_manager_tab == 0) {
            draw_mods_tab_prism(window, state, colors, inner_h);
        } else if (state.mods_manager_tab == 1) {
            draw_local_world_assets_tab(window, state, colors, inner_h);
        } else if (state.mods_manager_tab == 2) {
            draw_resource_packs_tab_prism(window, state, colors, inner_h);
        } else if (state.mods_manager_tab == 3) {
            draw_client_jar_tab_prism(window, state, colors);
        } else if (state.mods_manager_tab == 4) {
            draw_modrinth_tab_prism(window, state, colors);
        } else if (state.mods_manager_tab == 5) {
            draw_instances_tab_prism(window, state, colors);
        } else if (state.mods_manager_tab == 6) {
            draw_mod_adapters_tab_prism(window, state, colors, inner_h);
        } else {
            draw_lua_plugins_tab_prism(window, state, colors, inner_h);
        }
    }
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Checkbox("Запоминать моды и паки при перезапуске", &state.settings.remember_mods_on_startup)) {
        state.save_settings();
    }
    ImGui::SameLine(0.0f, 16.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Файлов в VFS: %zu", state.vfs_indexed_files);

    const float right_btn_w = is_modal ? 110.0f : 190.0f;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 12.0f, ImGui::GetWindowWidth() - right_btn_w - 16.0f));
    if (is_modal) {
        if (ImGui::Button("Закрыть", ImVec2(right_btn_w, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
    } else {
        if (draw_icon_button(UiIcon::Cube3D, "Вернуться во вьюпорт", colors, true, ImVec2(right_btn_w, 0.0f))) {
            state.set_studio_workspace(StudioWorkspace::Editing);
        }
    }
}

} // namespace

void draw_mods_manager_modal(SDL_Window* window, AppState& state, const UiColors& colors) {
    if (state.show_mods_manager_modal) {
        ImGui::OpenPopup("Менеджер модов и ресурсов");
        state.show_mods_manager_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(1020.0f, 650.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(760.0f, 480.0f), ImVec2(1680.0f, 1080.0f));
    bool modal_open = true;
    if (!ImGui::BeginPopupModal("Менеджер модов и ресурсов", &modal_open, ImGuiWindowFlags_NoCollapse)) {
        return;
    }
    if (!modal_open) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    draw_mods_manager_inner(window, state, colors, true);
    ImGui::EndPopup();
}

void draw_mods_manager_workspace(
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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
    if (ImGui::Begin("##MMEP_ResourcesWorkspace", nullptr, flags)) {
        draw_mods_manager_inner(window, state, colors, false);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void draw_mod_adapters_tab_content(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h) {
    draw_mod_adapters_tab_prism(window, state, colors, body_h);
}

void draw_lua_plugins_tab_content(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    float body_h) {
    draw_lua_plugins_tab_prism(window, state, colors, body_h);
}

} // namespace mmep::desktop
