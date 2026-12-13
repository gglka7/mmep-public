// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_panels.hpp"

#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::desktop {

namespace {

int std_string_resize_callback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

bool input_text_string(
    const char* label,
    std::string& str,
    ImGuiInputTextFlags flags = 0) {
    flags |= ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(
        label,
        str.data(),
        str.capacity() + 1,
        flags,
        std_string_resize_callback,
        &str);
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    auto it = std::search(
        haystack.begin(),
        haystack.end(),
        needle.begin(),
        needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

void draw_selection_bounds_editor(AppState& state) {
    int min_arr[3] = {state.selection_min.x, state.selection_min.y, state.selection_min.z};
    int max_arr[3] = {state.selection_max.x, state.selection_max.y, state.selection_max.z};

    if (ImGui::DragInt3("Мин (X Y Z)##SelMin", min_arr, 1.0f)) {
        state.selection_min = mmep::world::BlockPos{min_arr[0], min_arr[1], min_arr[2]};
    }
    if (ImGui::DragInt3("Макс (X Y Z)##SelMax", max_arr, 1.0f)) {
        state.selection_max = mmep::world::BlockPos{max_arr[0], max_arr[1], max_arr[2]};
    }

    const auto [lo, hi] = state.normalized_selection();
    const auto w = static_cast<std::int64_t>(hi.x) - lo.x + 1;
    const auto h = static_cast<std::int64_t>(hi.y) - lo.y + 1;
    const auto l = static_cast<std::int64_t>(hi.z) - lo.z + 1;

    if (state.fonts.mono != nullptr) {
        ImGui::PushFont(state.fonts.mono);
    }
    ImGui::TextDisabled(
        "Размер: %lld x %lld x %lld (%lld блоков)",
        static_cast<long long>(w),
        static_cast<long long>(h),
        static_cast<long long>(l),
        static_cast<long long>(w * h * l));
    if (state.fonts.mono != nullptr) {
        ImGui::PopFont();
    }
}

void format_compact_count(char* buf, std::size_t buf_size, std::uint64_t count) {
    if (count >= 1'000'000ULL) {
        std::snprintf(buf, buf_size, "%.1fM", static_cast<double>(count) / 1'000'000.0);
    } else if (count >= 1'000ULL) {
        std::snprintf(buf, buf_size, "%.1fK", static_cast<double>(count) / 1'000.0);
    } else {
        std::snprintf(buf, buf_size, "%llu", static_cast<unsigned long long>(count));
    }
}

void draw_modrinth_browser_tab(SDL_Window* window, AppState& state, const UiColors& colors) {
    bool mr_busy = false;
    std::string mr_stage;
    std::uint64_t prog_now = 0;
    std::uint64_t prog_total = 0;
    {
        std::lock_guard lock(state.modrinth.mutex);
        mr_busy = state.modrinth.running;
        mr_stage = state.modrinth.stage;
        prog_now = state.modrinth.progress_now;
        prog_total = state.modrinth.progress_total;
    }
    const bool busy = mr_busy || state.is_job_running();

    ImGui::BeginDisabled(busy);

    // Строка поиска
    const float search_btn_w = 72.0f;
    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - search_btn_w - 6.0f));
    const bool enter_pressed = input_text_string(
        "##ModrinthQuery",
        state.modrinth.query,
        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Поиск##ModrinthSearchBtn", ImVec2(search_btn_w, 0.0f)) || enter_pressed) {
        state.start_modrinth_search();
    }

    // Фильтры: Тип, Загрузчик, Версия MC, Сортировка
    static constexpr const char* kTypeLabels[] = {
        "Все",
        "Моды",
        "Ресурспаки",
        "Модпаки (.mrpack)",
    };
    int type_idx = static_cast<int>(state.modrinth.project_type);
    const float half_w = std::max(70.0f, (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f);
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::Combo("##MrType", &type_idx, kTypeLabels, 4)) {
        state.modrinth.project_type = static_cast<mmep::net::ModrinthProjectType>(type_idx);
    }
    ImGui::SameLine();
    static constexpr const char* kLoaderLabels[] = {
        "Загрузчик: Любой",
        "fabric",
        "forge",
        "neoforge",
        "quilt",
    };
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::Combo("##MrLoader", &state.modrinth.loader_idx, kLoaderLabels, 5);

    ImGui::TextDisabled("MC:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(55.0f, half_w - 28.0f));
    input_text_string("##MrMcVer", state.modrinth.game_version);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Опциональный фильтр версии Minecraft (например, 1.20.1). Пусто = любая.");
    }
    ImGui::SameLine();
    static constexpr const char* kSortLabels[] = {
        "По релевантности",
        "По загрузкам",
        "По подпискам",
        "Сначала новые",
        "По обновлению",
    };
    int sort_idx = static_cast<int>(state.modrinth.sort);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##MrSort", &sort_idx, kSortLabels, 5)) {
        state.modrinth.sort = static_cast<mmep::net::ModrinthSortIndex>(sort_idx);
    }

    if (ImGui::SmallButton("Установить локальный .mrpack...")) {
        open_native_dialog(window, state, DialogAction::ImportMrpackFile);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("SHA-512 проверка");

    ImGui::EndDisabled();

    // Индикатор сетевой операции
    if (mr_busy) {
        ImGui::Spacing();
        ImGui::TextColored(colors.accent, "%s", mr_stage.c_str());
        if (prog_total > 0) {
            const float frac = std::clamp(
                static_cast<float>(prog_now) / static_cast<float>(prog_total),
                0.0f,
                1.0f);
            char ov[64];
            std::snprintf(
                ov,
                sizeof(ov),
                "%.1f / %.1f МиБ",
                static_cast<double>(prog_now) / (1024.0 * 1024.0),
                static_cast<double>(prog_total) / (1024.0 * 1024.0));
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), ov);
        }
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Результаты поиска");
    if (state.modrinth.hits.empty()) {
        ImGui::TextDisabled("Введите запрос (например, create, sodium, framedblocks) и нажмите «Поиск».");
        ImGui::TextDisabled("Запросы идут в публичный Modrinth API v2 без токенов.");
    } else {
        ImGui::TextDisabled(
            "Найдено: %u (показано: %zu)",
            state.modrinth.total_hits,
            state.modrinth.hits.size());

        const float list_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.44f, 110.0f, 240.0f);
        if (ImGui::BeginTable(
                "##ModrinthHitsTable",
                3,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_SizingStretchProp,
                ImVec2(0.0f, list_h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Проект", ImGuiTableColumnFlags_WidthStretch, 2.2f);
            ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthFixed, 68.0f);
            ImGui::TableSetupColumn("Загр.", ImGuiTableColumnFlags_WidthFixed, 54.0f);
            ImGui::TableHeadersRow();

            for (int i = 0; i < static_cast<int>(state.modrinth.hits.size()); ++i) {
                const auto& hit = state.modrinth.hits[static_cast<std::size_t>(i)];
                ImGui::TableNextRow();
                ImGui::PushID(i);

                ImGui::TableSetColumnIndex(0);
                const bool selected = (state.modrinth.selected_hit_idx == i);
                if (ImGui::Selectable(
                        hit.title.c_str(),
                        selected,
                        ImGuiSelectableFlags_SpanAllColumns)) {
                    state.modrinth.selected_hit_idx = i;
                    const std::string pid = hit.project_id.empty() ? hit.slug : hit.project_id;
                    if (!busy && state.modrinth.versions_project_id != pid) {
                        state.start_modrinth_fetch_versions(i);
                    }
                }
                if (ImGui::IsItemHovered() && !hit.description.empty()) {
                    ImGui::SetTooltip("%s\nАвтор: %s | slug: %s",
                                      hit.description.c_str(),
                                      hit.author.c_str(),
                                      hit.slug.c_str());
                }

                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("%s", hit.project_type.c_str());

                ImGui::TableSetColumnIndex(2);
                char dl_buf[24];
                format_compact_count(dl_buf, sizeof(dl_buf), hit.downloads);
                ImGui::TextDisabled("%s", dl_buf);

                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    // Блок версий выбранного проекта
    if (state.modrinth.selected_hit_idx >= 0 &&
        state.modrinth.selected_hit_idx < static_cast<int>(state.modrinth.hits.size())) {
        const auto& hit = state.modrinth.hits[static_cast<std::size_t>(state.modrinth.selected_hit_idx)];
        const std::string pid = hit.project_id.empty() ? hit.slug : hit.project_id;

        ImGui::Spacing();
        ImGui::SeparatorText("Выбранный проект и версии");
        ImGui::TextUnformatted(hit.title.c_str());
        if (!hit.description.empty()) {
            ImGui::TextDisabled("%s", hit.description.c_str());
        }

        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("Загрузить список версий")) {
            state.start_modrinth_fetch_versions(state.modrinth.selected_hit_idx);
        }
        ImGui::EndDisabled();

        if (state.modrinth.versions_project_id == pid && !state.modrinth.versions.empty()) {
            if (state.modrinth.selected_version_idx < 0 ||
                state.modrinth.selected_version_idx >= static_cast<int>(state.modrinth.versions.size())) {
                state.modrinth.selected_version_idx = 0;
            }

            const auto& cur_v =
                state.modrinth.versions[static_cast<std::size_t>(state.modrinth.selected_version_idx)];
            const std::string preview =
                cur_v.version_number + " (" +
                (cur_v.game_versions.empty() ? "?" : cur_v.game_versions.front()) + ")";

            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##MrVersionCombo", preview.c_str())) {
                const std::size_t max_show = std::min<std::size_t>(state.modrinth.versions.size(), 40);
                for (std::size_t vi = 0; vi < max_show; ++vi) {
                    const auto& v = state.modrinth.versions[vi];
                    std::string label = v.version_number;
                    if (!v.game_versions.empty()) {
                        label += " [MC " + v.game_versions.front() + "]";
                    }
                    if (!v.loaders.empty()) {
                        label += " (" + v.loaders.front() + ")";
                    }
                    label += "##mrver_" + std::to_string(vi);
                    const bool sel = (static_cast<int>(vi) == state.modrinth.selected_version_idx);
                    if (ImGui::Selectable(label.c_str(), sel)) {
                        state.modrinth.selected_version_idx = static_cast<int>(vi);
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }

            if (const auto* pf = cur_v.primary_file(); pf != nullptr) {
                const double kb = static_cast<double>(pf->size) / 1024.0;
                if (state.fonts.mono != nullptr) {
                    ImGui::PushFont(state.fonts.mono);
                }
                ImGui::TextDisabled("Файл: %s (%.1f КиБ)", pf->filename.c_str(), kb);
                if (!pf->sha512.empty()) {
                    ImGui::TextColored(
                        colors.status_ok,
                        "SHA-512: %.16s...",
                        pf->sha512.c_str());
                }
                if (state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }

                ImGui::BeginDisabled(busy);
                ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.06f, 0.07f, 0.08f, 1.0f));
                if (ImGui::Button("Скачать (SHA-512) и подключить в VFS", ImVec2(-1.0f, 0.0f))) {
                    state.start_modrinth_download_and_mount(state.modrinth.selected_version_idx);
                }
                ImGui::PopStyleColor(4);
                ImGui::EndDisabled();
            }
        } else if (state.modrinth.versions_project_id == pid) {
            ImGui::TextColored(colors.status_warn, "Нет версий под выбранные фильтры MC / загрузчика.");
        }
    }
}

void draw_inspector_world_and_mods(SDL_Window* window, AppState& state, const UiColors& colors) {
    if (!ImGui::BeginTabBar("##WorldAndModsInspectorTabs")) {
        return;
    }

    if (ImGui::BeginTabItem("Сводка и Профиль")) {
    ImGui::SeparatorText("Сводка мира");
    if (state.session != nullptr) {
        if (ImGui::BeginTable(
                "##WorldSummaryTable",
                2,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Ключ", ImGuiTableColumnFlags_WidthFixed, 128.0f);
            ImGui::TableSetupColumn("Значение", ImGuiTableColumnFlags_WidthStretch);

            auto row = [&](const char* k, const std::string& v, bool mono = false) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("%s", k);
                ImGui::TableSetColumnIndex(1);
                if (mono && state.fonts.mono != nullptr) {
                    ImGui::PushFont(state.fonts.mono);
                }
                ImGui::TextUnformatted(v.c_str());
                if (mono && state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }
            };

            row("Папка мира", mmep::io::path_to_utf8(state.current_world_dir.filename()));
            row("Измерение", state.session->dimension().id, true);
            row("DataVersion", std::to_string(state.session->world_data_version()), true);
            row("Режим", state.session->is_read_only() ? "Только чтение (RO)" : "Редактирование");
            row("Чанков в кэше", std::to_string(state.session->loaded_chunk_count()), true);
            row("Изменено чанков", std::to_string(state.session->dirty_chunk_count()), true);

            char mem_buf[48];
            const double mem_mb =
                static_cast<double>(state.session->cached_memory_bytes()) / (1024.0 * 1024.0);
            std::snprintf(mem_buf, sizeof(mem_buf), "%.2f МиБ", mem_mb);
            row("Память кэша", mem_buf, true);

            row(
                "История",
                "Undo: " + std::to_string(state.session->undo_count()) +
                    " | Redo: " + std::to_string(state.session->redo_count()),
                true);

            ImGui::EndTable();
        }
    } else {
        ImGui::TextDisabled("Мир не открыт. Выберите папку сохранения слева или из списка инстансов.");
        if (ImGui::Button("Открыть папку мира...##RightOpenWorld", ImVec2(-1.0f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
        }
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Сводка Asset VFS");

    std::size_t mods_enabled = 0;
    for (const auto& m : state.asset_profile.mods) {
        if (m.enabled) {
            ++mods_enabled;
        }
    }
    std::size_t rp_enabled = 0;
    for (const auto& rp : state.asset_profile.resource_packs) {
        if (rp.enabled) {
            ++rp_enabled;
        }
    }

    if (ImGui::BeginTable(
            "##VfsSummaryTable",
            2,
            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Ключ", ImGuiTableColumnFlags_WidthFixed, 128.0f);
        ImGui::TableSetupColumn("Значение", ImGuiTableColumnFlags_WidthStretch);

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Vanilla JAR");
        ImGui::TableSetColumnIndex(1);
        if (state.asset_profile.vanilla_client_jar.empty()) {
            ImGui::TextColored(colors.status_warn, "Не выбран");
        } else {
            ImGui::TextColored(
                colors.status_ok,
                "%s",
                mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar.filename()).c_str());
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Target Format");
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%d", state.asset_profile.target_pack_format);

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Моды (вкл/всего)");
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%zu / %zu", mods_enabled, state.asset_profile.mods.size());

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Ресурспаки");
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%zu / %zu", rp_enabled, state.asset_profile.resource_packs.size());

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Файлов в VFS");
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%zu", state.vfs_indexed_files);

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Блоков в индексе");
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%zu", state.vfs_block_ids.size());

        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Профиль ассетов (mmep_profile.json)");
    const bool busy = state.is_job_running();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Сохранить профиль...", ImVec2(-1.0f, 0.0f))) {
        open_native_dialog(window, state, DialogAction::SaveProfileJson);
    }
    if (ImGui::Button("Загрузить профиль...", ImVec2(-1.0f, 0.0f))) {
        open_native_dialog(window, state, DialogAction::LoadProfileJson);
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::SeparatorText("Быстрый переход");
    if (ImGui::Button("Перейти в 2. 3D-Редактор ->", ImVec2(-1.0f, 0.0f))) {
        state.mode = WorkspaceMode::Editor3D;
    }
    if (ImGui::Button("Перейти в 3. Экспорт ->", ImVec2(-1.0f, 0.0f))) {
        state.mode = WorkspaceMode::Export;
    }
    ImGui::EndTabItem();
    }

    ImGuiTabItemFlags mr_tab_flags = ImGuiTabItemFlags_None;
    if (state.modrinth.focus_tab_requested) {
        mr_tab_flags |= ImGuiTabItemFlags_SetSelected;
        state.modrinth.focus_tab_requested = false;
    }
    if (ImGui::BeginTabItem("Modrinth API v2", nullptr, mr_tab_flags)) {
        draw_modrinth_browser_tab(window, state, colors);
        ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
}

void draw_inspector_editor_3d(AppState& state, const UiColors& colors) {
    const bool busy = state.is_job_running();

    ImGui::SeparatorText("Инструменты и Кисти");
    constexpr EditorTool kTools[] = {
        EditorTool::SelectBox,
        EditorTool::BrushCube,
        EditorTool::BrushSphere,
        EditorTool::BrushSmooth,
        EditorTool::BrushBiome,
        EditorTool::Eyedropper,
    };

    if (ImGui::BeginTable("##ToolGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < 6; ++i) {
            if (i % 2 == 0) {
                ImGui::TableNextRow();
            }
            ImGui::TableSetColumnIndex(i % 2);
            const bool active = (state.editor_tool == kTools[i]);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
            }
            if (ImGui::Button(editor_tool_label(kTools[i]).data(), ImVec2(-1.0f, 0.0f))) {
                state.editor_tool = kTools[i];
            }
            if (active) {
                ImGui::PopStyleColor(3);
            }
        }
        ImGui::EndTable();
    }

    ImGui::SliderFloat("Скорость камеры", &state.camera_speed, 2.0f, 128.0f, "%.1f бл/с");
    ImGui::SliderInt("Радиус кисти", &state.brush_radius, 1, 32);
    if (state.editor_tool == EditorTool::BrushSmooth) {
        ImGui::SliderInt("Итерации сглаживания", &state.smooth_iterations, 1, 4);
    }

    if (ImGui::Checkbox("Маска: только воздух", &state.mask_only_air) && state.mask_only_air) {
        state.mask_only_non_air = false;
    }
    if (ImGui::Checkbox("Маска: только блоки (не воздух)", &state.mask_only_non_air) &&
        state.mask_only_non_air) {
        state.mask_only_air = false;
    }
    ImGui::Checkbox("Маска: ограничить выделением", &state.mask_clip_to_selection);
    ImGui::Checkbox("Маска: только блок From ID", &state.mask_use_target_block);

    if (state.editor_tool == EditorTool::BrushBiome) {
        ImGui::Spacing();
        ImGui::SeparatorText("Кисть биома");
        ImGui::SetNextItemWidth(-1.0f);
        input_text_string("##ActiveBiomeId", state.active_biome_id);

        static constexpr const char* kCommonBiomes[] = {
            "minecraft:plains",
            "minecraft:forest",
            "minecraft:birch_forest",
            "minecraft:taiga",
            "minecraft:cherry_grove",
            "minecraft:desert",
            "minecraft:savanna",
            "minecraft:jungle",
            "minecraft:swamp",
            "minecraft:snowy_plains",
            "minecraft:badlands",
            "minecraft:ocean",
            "minecraft:nether_wastes",
            "minecraft:the_end",
        };
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##CommonBiomesCombo", state.active_biome_id.c_str())) {
            for (const char* b : kCommonBiomes) {
                const bool sel = (state.active_biome_id == b);
                if (ImGui::Selectable(b, sel)) {
                    state.active_biome_id = b;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Checkbox("Биом на всю высоту столбца", &state.biome_full_column);
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Область выделения");
    draw_selection_bounds_editor(state);

    int cursor_arr[3] = {state.cursor_block.x, state.cursor_block.y, state.cursor_block.z};
    if (ImGui::DragInt3("Курсор (X Y Z)", cursor_arr, 1.0f)) {
        state.cursor_block = mmep::world::BlockPos{cursor_arr[0], cursor_arr[1], cursor_arr[2]};
    }
    if (ImGui::SmallButton("Центрировать выделение на курсоре")) {
        const auto [lo, hi] = state.normalized_selection();
        const int half_x = (hi.x - lo.x) / 2;
        const int half_y = (hi.y - lo.y) / 2;
        const int half_z = (hi.z - lo.z) / 2;
        state.selection_min = mmep::world::BlockPos{
            state.cursor_block.x - half_x,
            state.cursor_block.y - half_y,
            state.cursor_block.z - half_z};
        state.selection_max = mmep::world::BlockPos{
            state.selection_min.x + (hi.x - lo.x),
            state.selection_min.y + (hi.y - lo.y),
            state.selection_min.z + (hi.z - lo.z)};
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Палитра и Конструктор BlockState");

    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##ActiveBlockId", state.active_block_id);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Идентификатор блока (например: minecraft:oak_stairs или modid:block)");
    }

    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##BlockFilter", state.block_filter_query);
    if (state.block_filter_query.empty() && !ImGui::IsItemActive()) {
        const ImVec2 min_r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(min_r.x + 6.0f, min_r.y + 3.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Поиск блока в VFS...");
    }

    if (ImGui::BeginChild("##BlockPaletteList", ImVec2(0.0f, 118.0f), ImGuiChildFlags_Borders)) {
        std::size_t shown = 0;
        for (const auto& block_id : state.vfs_block_ids) {
            if (!contains_case_insensitive(block_id, state.block_filter_query)) {
                continue;
            }
            const bool selected = (state.active_block_id == block_id);
            if (ImGui::Selectable(block_id.c_str(), selected)) {
                state.active_block_id = block_id;
            }
            ++shown;
            if (shown >= 200) {
                ImGui::TextDisabled("...уточните поиск (показаны первые 200)");
                break;
            }
        }
    }
    ImGui::EndChild();

    // Конструктор свойств состояния (properties)
    ImGui::Spacing();
    ImGui::TextDisabled("Свойства состояния (properties):");
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Свойство")) {
        state.active_block_props.push_back(BlockPropertyDraft{"facing", "north"});
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("waterlogged")) {
        state.active_block_props.push_back(BlockPropertyDraft{"waterlogged", "true"});
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Очистить")) {
        state.active_block_props.clear();
    }

    int remove_prop_idx = -1;
    for (std::size_t i = 0; i < state.active_block_props.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.44f);
        input_text_string("##PropKey", state.active_block_props[i].key);
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::TextDisabled("=");
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28.0f);
        input_text_string("##PropVal", state.active_block_props[i].value);
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("x")) {
            remove_prop_idx = static_cast<int>(i);
        }
        ImGui::PopID();
    }
    if (remove_prop_idx >= 0) {
        state.active_block_props.erase(
            state.active_block_props.begin() + static_cast<std::ptrdiff_t>(remove_prop_idx));
    }

    const mmep::world::BlockState preview_state = state.build_active_block_state();
    const std::string canonical = preview_state.canonical_key();
    if (state.fonts.mono != nullptr) {
        ImGui::PushFont(state.fonts.mono);
    }
    ImGui::TextColored(colors.accent, "%s", canonical.c_str());
    if (state.fonts.mono != nullptr) {
        ImGui::PopFont();
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Операции над выделением (COW Undo/Redo)");

    const bool can_edit = (state.session != nullptr && !state.session->is_read_only() && !busy);
    ImGui::BeginDisabled(!can_edit);
    if (ImGui::Button("Заполнить выделение (Fill Box)", ImVec2(-1.0f, 0.0f))) {
        state.execute_fill_selection();
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Заменить блок (From ID):");
    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##ReplaceFromBlockId", state.replace_target_block_id);
    if (ImGui::Button("Заменить в выделении (Replace Box)", ImVec2(-1.0f, 0.0f))) {
        state.execute_replace_selection();
    }
    ImGui::EndDisabled();

    if (state.session == nullptr) {
        ImGui::TextDisabled("Откройте мир для применения операций редактирования.");
    } else if (state.session->is_read_only()) {
        ImGui::TextColored(colors.status_warn, "Мир открыт в режиме Read-Only.");
    }
}

void draw_inspector_export(SDL_Window* window, AppState& state, const UiColors& colors) {
    const bool busy = state.is_job_running();

    ImGui::SeparatorText("Пресет и Формат");
    ImGui::BeginDisabled(busy);

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##ExportPresetCombo", export_preset_label(state.export_preset).data())) {
        constexpr ExportPreset kPresets[] = {
            ExportPreset::BlenderGlb,
            ExportPreset::BlenderObj,
            ExportPreset::MineImatorSchem,
            ExportPreset::ModpackFullGlb,
        };
        for (const auto p : kPresets) {
            const bool selected = (state.export_preset == p);
            if (ImGui::Selectable(export_preset_label(p).data(), selected)) {
                state.apply_export_preset(p);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    int fmt_int = static_cast<int>(state.export_format);
    if (ImGui::RadioButton("GLB (glTF 2.0)", &fmt_int, static_cast<int>(ExportFormat::Glb))) {
        state.export_format = ExportFormat::Glb;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("OBJ + MTL", &fmt_int, static_cast<int>(ExportFormat::Obj))) {
        state.export_format = ExportFormat::Obj;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(".schem v2", &fmt_int, static_cast<int>(ExportFormat::SchemV2))) {
        state.export_format = ExportFormat::SchemV2;
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Область экспорта");
    draw_selection_bounds_editor(state);

    if (state.export_format != ExportFormat::SchemV2) {
        ImGui::Spacing();
        ImGui::SeparatorText("Параметры мешера (mmep-mesher)");
        ImGui::Checkbox("Отсекать скрытые грани (Face Culling)", &state.mesh_options.face_culling);
        ImGui::Checkbox("Вырезать изолированные пещеры (Cave Culling)", &state.mesh_options.cull_caves);
        ImGui::Checkbox("Центрировать XZ в (0, 0, 0)", &state.mesh_options.center_xz_origin);
        ImGui::Checkbox("Включать жидкости (вода / waterlogged / лава)", &state.mesh_options.include_fluids);
        ImGui::Checkbox("Прокси-кубы для неизвестных блоков", &state.mesh_options.emit_missing_cubes);
        ImGui::SliderInt("Сглаживание биомов", &state.mesh_options.biome_blend_radius, 0, 4);
    }

    ImGui::Spacing();
    if (state.export_format == ExportFormat::Glb) {
        ImGui::SeparatorText("Параметры glTF Binary (.glb)");
        ImGui::DragFloat("Масштаб (м/блок)", &state.glb_options.scale, 0.05f, 0.01f, 100.0f, "%.2f");
        ImGui::SliderInt("Отступ атласа (gutter px)", &state.glb_options.atlas_gutter_px, 0, 4);
        ImGui::Checkbox("Встроить текстуры внутрь .glb", &state.glb_options.embed_textures);
        ImGui::Checkbox("Двусторонние Cutout/Translucent", &state.glb_options.double_sided_transparent);
    } else if (state.export_format == ExportFormat::Obj) {
        ImGui::SeparatorText("Параметры Wavefront OBJ (.obj)");
        ImGui::DragFloat("Масштаб (м/блок)", &state.obj_options.scale, 0.05f, 0.01f, 100.0f, "%.2f");
        ImGui::Checkbox("Экспортировать PNG текстуры", &state.obj_options.export_textures);
        ImGui::Checkbox("Перевернуть V (Blender UV)", &state.obj_options.flip_v);
        ImGui::Checkbox("Разделять группы по материалам", &state.obj_options.split_groups_by_material);
    } else {
        ImGui::SeparatorText("Параметры Sponge Schematic v2 (.schem)");
        ImGui::Checkbox("Только ванильные блоки (Mine-imator)", &state.schem_options.vanilla_only);
        ImGui::Checkbox("Включать BlockEntities (сундуки/таблички)", &state.schem_options.include_block_entities);
        input_text_string("Имя схематики", state.schem_options.schematic_name);
    }

    ImGui::Spacing();
    const bool can_run = (state.session != nullptr && !busy);
    ImGui::BeginDisabled(!can_run);
    if (state.export_format != ExportFormat::SchemV2) {
        if (ImGui::Button("Рассчитать меш и статистику", ImVec2(-1.0f, 0.0f))) {
            state.start_mesh_preview_job();
        }
    }

    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
    if (ImGui::Button("Экспортировать в файл...", ImVec2(-1.0f, 0.0f))) {
        open_native_dialog(window, state, DialogAction::ExportOutputFile);
    }
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::SeparatorText("HD-скриншот 2.5D Indev / Орто (.png)");
    {
        struct ResPreset {
            const char* label;
            std::uint32_t w;
            std::uint32_t h;
        };
        static constexpr ResPreset kResPresets[] = {
            {"1920x1080 (Full HD)", 1920U, 1080U},
            {"2560x1440 (2K QHD)",  2560U, 1440U},
            {"3840x2160 (4K UHD)",  3840U, 2160U},
            {"4096x4096 (4K Квадрат)", 4096U, 4096U},
            {"7680x4320 (8K UHD)",  7680U, 4320U},
        };
        const char* cur_res_label = "Пользовательское";
        for (const auto& p : kResPresets) {
            if (state.hd_screenshot.width == p.w && state.hd_screenshot.height == p.h) {
                cur_res_label = p.label;
                break;
            }
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##HdResCombo", cur_res_label)) {
            for (const auto& p : kResPresets) {
                const bool sel = (state.hd_screenshot.width == p.w && state.hd_screenshot.height == p.h);
                if (ImGui::Selectable(p.label, sel)) {
                    state.hd_screenshot.width = p.w;
                    state.hd_screenshot.height = p.h;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        static constexpr const char* kCamLabels[] = {
            "2.5D Indev (авто-кадр)",
            "Орто Сверху (авто-кадр)",
            "Текущий ракурс 3D-камеры",
        };
        const int cam_idx = static_cast<int>(state.hd_screenshot.camera_mode);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##HdCamCombo", kCamLabels[std::clamp(cam_idx, 0, 2)])) {
            for (int i = 0; i < 3; ++i) {
                const bool sel = (cam_idx == i);
                if (ImGui::Selectable(kCamLabels[i], sel)) {
                    state.hd_screenshot.camera_mode = static_cast<HdScreenshotCameraMode>(i);
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        if (state.hd_screenshot.camera_mode == HdScreenshotCameraMode::IndevAutoFit) {
            ImGui::TextDisabled("Ракурс Indev:");
            static constexpr const char* kTurnLabels[4] = {"ЮВ", "ЮЗ", "СЗ", "СВ"};
            for (int t = 0; t < 4; ++t) {
                ImGui::SameLine(0.0f, 4.0f);
                const bool active = (state.hd_screenshot.ind_quarter_turn == t);
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                    ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
                }
                if (ImGui::SmallButton(kTurnLabels[t])) {
                    state.hd_screenshot.ind_quarter_turn = t;
                }
                if (active) {
                    ImGui::PopStyleColor(2);
                }
            }
        }

        ImGui::Checkbox("Прозрачный фон PNG (Alpha=0)", &state.hd_screenshot.transparent_bg);
        ImGui::BeginDisabled(!can_run);
        if (ImGui::Button("Сохранить HD-скриншот (.png)...", ImVec2(-1.0f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::ExportIndevPng);
        }
        ImGui::EndDisabled();
    }

    ImGui::EndDisabled(); // busy

    // Живая статистика меша и последнего экспорта
    bool has_stats = false;
    mmep::mesher::MeshStats stats_copy{};
    std::size_t tex_count = 0;
    std::string export_summary;
    {
        std::lock_guard lock(state.job.mutex);
        has_stats = state.job.has_mesh_stats;
        if (has_stats) {
            stats_copy = state.job.last_mesh_stats;
            tex_count = state.job.last_texture_count;
        }
        export_summary = state.job.last_export_summary;
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Статистика геометрии");
    if (has_stats) {
        if (ImGui::BeginTable(
                "##MeshStatsTable",
                2,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Метрика", ImGuiTableColumnFlags_WidthFixed, 145.0f);
            ImGui::TableSetupColumn("Значение", ImGuiTableColumnFlags_WidthStretch);

            auto stat_row = [&](const char* k, std::size_t v, bool warn = false) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("%s", k);
                ImGui::TableSetColumnIndex(1);
                if (state.fonts.mono != nullptr) {
                    ImGui::PushFont(state.fonts.mono);
                }
                if (warn && v > 0) {
                    ImGui::TextColored(colors.status_warn, "%zu", v);
                } else {
                    ImGui::Text("%zu", v);
                }
                if (state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }
            };

            stat_row("Проверено блоков", stats_copy.blocks_visited);
            stat_row("Непустых блоков", stats_copy.non_air_blocks);
            stat_row("Построено граней", stats_copy.faces_emitted);
            stat_row("Отсечено граней", stats_copy.faces_culled);
            stat_row("Треугольников", stats_copy.total_triangles);
            stat_row("Уникальных текстур", tex_count);
            stat_row("Нет модели (блоков)", stats_copy.missing_model_blocks, true);
            ImGui::EndTable();
        }

        if (!stats_copy.missing_block_counts.empty() &&
            ImGui::TreeNode("Отсутствующие модели блоков")) {
            std::size_t shown = 0;
            for (const auto& [block_id, cnt] : stats_copy.missing_block_counts) {
                ImGui::TextDisabled("%s: %zu", block_id.c_str(), cnt);
                if (++shown >= 20) {
                    ImGui::TextDisabled("...всего видов: %zu", stats_copy.missing_block_counts.size());
                    break;
                }
            }
            ImGui::TreePop();
        }
    } else {
        ImGui::TextDisabled("Нажмите \"Рассчитать меш и статистику\" или выполните экспорт.");
    }

    if (!export_summary.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(colors.status_ok, "Последний экспорт:");
        ImGui::TextWrapped("%s", export_summary.c_str());
    }
}

} // namespace

void draw_left_world_and_assets_panel(SDL_Window* window, AppState& state) {
    const UiColors colors = make_ui_colors(state.accent);
    const bool busy = state.is_job_running();

    if (ImGui::Begin("Мир и Ассеты###LeftDock", nullptr, ImGuiWindowFlags_NoCollapse)) {
        // 1. Мир и выбор измерения
        ImGui::SeparatorText("Мир и Измерение");
        ImGui::BeginDisabled(busy);
        ImGui::Checkbox("Открывать в режиме Read-Only", &state.open_read_only);

        if (ImGui::Button("Открыть мир...", ImVec2(ImGui::GetContentRegionAvail().x * 0.62f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(state.session == nullptr);
        if (ImGui::Button("Закрыть", ImVec2(-1.0f, 0.0f))) {
            state.close_world();
        }
        ImGui::EndDisabled();

        if (state.session != nullptr) {
            ImGui::TextWrapped("%s", mmep::io::path_to_utf8(state.current_world_dir).c_str());

            if (!state.dimensions.empty()) {
                ImGui::SetNextItemWidth(-1.0f);
                const std::string& current_dim =
                    state.dimensions[static_cast<std::size_t>(state.selected_dimension_idx)].id;
                if (ImGui::BeginCombo("##DimensionCombo", current_dim.c_str())) {
                    for (int i = 0; i < static_cast<int>(state.dimensions.size()); ++i) {
                        const bool selected = (i == state.selected_dimension_idx);
                        if (ImGui::Selectable(
                                state.dimensions[static_cast<std::size_t>(i)].id.c_str(),
                                selected)) {
                            state.switch_dimension(i);
                        }
                        if (selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
            }
        }
        ImGui::EndDisabled();

        // 2. Инстансы лаунчеров
        ImGui::Spacing();
        ImGui::SeparatorText("Инстансы лаунчеров");
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("Обновить")) {
            state.refresh_local_instances();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Сканировать папку...")) {
            open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu)", state.local_instances.size());

        if (ImGui::BeginChild("##InstancesChild", ImVec2(0.0f, 132.0f), ImGuiChildFlags_Borders)) {
            if (state.local_instances.empty()) {
                ImGui::TextDisabled("Локальные инстансы не обнаружены.");
                ImGui::TextDisabled("Используйте \"Сканировать папку...\" для кастомной сборки.");
            } else {
                for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
                    const auto& inst = state.local_instances[i];
                    ImGui::PushID(static_cast<int>(i));
                    const std::string node_label =
                        inst.name + " [" + std::string(mmep::assets::launcher_kind_name(inst.launcher)) + "]";
                    if (ImGui::TreeNode(node_label.c_str())) {
                        ImGui::TextDisabled(
                            "Модов: %zu | Паков: %zu | Миров: %zu",
                            inst.mods.size(),
                            inst.resource_packs.size(),
                            inst.worlds.size());
                        if (ImGui::SmallButton("Подключить ассеты в VFS")) {
                            state.selected_instance_idx = static_cast<int>(i);
                            state.apply_instance_assets(inst);
                        }
                        for (std::size_t w = 0; w < inst.worlds.size(); ++w) {
                            ImGui::PushID(static_cast<int>(w));
                            if (ImGui::Selectable(("  " + inst.worlds[w].name).c_str())) {
                                state.selected_instance_idx = static_cast<int>(i);
                                if (state.vfs_indexed_files == 0) {
                                    state.apply_instance_assets(inst);
                                }
                                state.open_world(inst.worlds[w].path);
                            }
                            ImGui::PopID();
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndDisabled();

        // 3. Стек Asset VFS
        ImGui::Spacing();
        ImGui::SeparatorText("Стек Asset VFS");
        ImGui::BeginDisabled(busy);

        // Слой VanillaBase (client.jar)
        ImGui::TextDisabled("1. Базовый client.jar:");
        if (state.asset_profile.vanilla_client_jar.empty()) {
            ImGui::TextColored(colors.status_warn, "Не выбран");
        } else {
            ImGui::TextColored(
                colors.status_ok,
                "%s",
                mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar.filename()).c_str());
        }
        if (ImGui::SmallButton("Выбрать client.jar...")) {
            open_native_dialog(window, state, DialogAction::SelectVanillaJar);
        }

        // Слой Mods
        ImGui::Spacing();
        ImGui::TextDisabled("2. Моды (%zu):", state.asset_profile.mods.size());
        if (ImGui::SmallButton("+ JAR")) {
            open_native_dialog(window, state, DialogAction::AddModFile);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("+ Папка")) {
            open_native_dialog(window, state, DialogAction::AddModsFolder);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("+ .mrpack")) {
            open_native_dialog(window, state, DialogAction::ImportMrpackFile);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("Modrinth")) {
            state.mode = WorkspaceMode::WorldAndMods;
            state.modrinth.focus_tab_requested = true;
        }

        int remove_mod_idx = -1;
        if (ImGui::BeginChild("##VfsModsList", ImVec2(0.0f, 130.0f), ImGuiChildFlags_Borders)) {
            if (state.asset_profile.mods.empty()) {
                ImGui::TextDisabled("Моды не подключены.");
            } else {
                for (std::size_t i = 0; i < state.asset_profile.mods.size(); ++i) {
                    const auto& mod = state.asset_profile.mods[i];
                    ImGui::PushID(static_cast<int>(i));
                    bool enabled = mod.enabled;
                    if (ImGui::Checkbox("##ModEn", &enabled)) {
                        state.set_mod_enabled(i, enabled);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("x")) {
                        remove_mod_idx = static_cast<int>(i);
                    }
                    ImGui::SameLine(0.0f, 6.0f);
                    if (!enabled) {
                        ImGui::TextDisabled("%s", mod.display_name.c_str());
                    } else {
                        ImGui::TextUnformatted(mod.display_name.c_str());
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        if (remove_mod_idx >= 0) {
            state.remove_mod(static_cast<std::size_t>(remove_mod_idx));
        }

        // Слой ResourcePacks (с приоритетом ^ / v)
        ImGui::Spacing();
        ImGui::TextDisabled("3. Ресурспаки (%zu, верхний главнее):", state.asset_profile.resource_packs.size());
        if (ImGui::SmallButton("+ ZIP##RP")) {
            open_native_dialog(window, state, DialogAction::AddResourcePackFile);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Папка##RP")) {
            open_native_dialog(window, state, DialogAction::AddResourcePackFolder);
        }

        int remove_rp_idx = -1;
        int move_rp_idx = -1;
        int move_rp_delta = 0;

        const float rp_list_h = std::max(100.0f, ImGui::GetContentRegionAvail().y);
        if (ImGui::BeginChild("##VfsResourcePacksList", ImVec2(0.0f, rp_list_h), ImGuiChildFlags_Borders)) {
            if (state.asset_profile.resource_packs.empty()) {
                ImGui::TextDisabled("Ресурспаки не подключены.");
            } else {
                const std::size_t count = state.asset_profile.resource_packs.size();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& rp = state.asset_profile.resource_packs[i];
                    ImGui::PushID(static_cast<int>(i));

                    bool enabled = rp.enabled;
                    if (ImGui::Checkbox("##RpEn", &enabled)) {
                        state.set_resource_pack_enabled(i, enabled);
                    }
                    ImGui::SameLine(0.0f, 4.0f);

                    ImGui::BeginDisabled(i == 0);
                    if (ImGui::SmallButton("^")) {
                        move_rp_idx = static_cast<int>(i);
                        move_rp_delta = -1;
                    }
                    ImGui::EndDisabled();

                    ImGui::SameLine(0.0f, 2.0f);
                    ImGui::BeginDisabled(i + 1 >= count);
                    if (ImGui::SmallButton("v")) {
                        move_rp_idx = static_cast<int>(i);
                        move_rp_delta = +1;
                    }
                    ImGui::EndDisabled();

                    ImGui::SameLine(0.0f, 2.0f);
                    if (ImGui::SmallButton("x")) {
                        remove_rp_idx = static_cast<int>(i);
                    }

                    ImGui::SameLine(0.0f, 6.0f);
                    if (!enabled) {
                        ImGui::TextDisabled("%s", rp.display_name.c_str());
                    } else {
                        ImGui::TextUnformatted(rp.display_name.c_str());
                    }

                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();

        if (remove_rp_idx >= 0) {
            state.remove_resource_pack(static_cast<std::size_t>(remove_rp_idx));
        } else if (move_rp_idx >= 0 && move_rp_delta != 0) {
            state.move_resource_pack(static_cast<std::size_t>(move_rp_idx), move_rp_delta);
        }

        ImGui::EndDisabled();
    }
    ImGui::End();
}

void draw_right_inspector_panel(SDL_Window* window, AppState& state) {
    const UiColors colors = make_ui_colors(state.accent);

    if (ImGui::Begin("Инструменты###RightDock", nullptr, ImGuiWindowFlags_NoCollapse)) {
        switch (state.mode) {
            case WorkspaceMode::WorldAndMods:
                draw_inspector_world_and_mods(window, state, colors);
                break;
            case WorkspaceMode::Editor3D:
                draw_inspector_editor_3d(state, colors);
                break;
            case WorkspaceMode::Export:
                draw_inspector_export(window, state, colors);
                break;
        }
    }
    ImGui::End();
}

} // namespace mmep::desktop
