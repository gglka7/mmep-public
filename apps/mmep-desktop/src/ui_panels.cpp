// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_panels.hpp"

#include "ui_icons.hpp"
#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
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
    const auto cx0 = mmep::world::block_to_chunk(lo.x);
    const auto cx1 = mmep::world::block_to_chunk(hi.x);
    const auto cz0 = mmep::world::block_to_chunk(lo.z);
    const auto cz1 = mmep::world::block_to_chunk(hi.z);
    const auto c_cnt = static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);

    if (state.fonts.mono != nullptr) {
        ImGui::PushFont(state.fonts.mono);
    }
    ImGui::TextDisabled(
        "%lldx%lldx%lld (%lld бл. | %lld ч.)",
        static_cast<long long>(w),
        static_cast<long long>(h),
        static_cast<long long>(l),
        static_cast<long long>(w * h * l),
        static_cast<long long>(c_cnt));
    if (state.fonts.mono != nullptr) {
        ImGui::PopFont();
    }

    ImGui::BeginDisabled(state.session == nullptr || state.is_job_running());
    if (ImGui::SmallButton("Авто Y")) {
        state.autofit_selection_y_to_blocks();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Выставить высоту Y по самому низкому и самому высокому невоздушному блоку в области");
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Вокруг камеры")) {
        const double cx = (state.viewport_mode == ViewportMode::Map2D)
            ? state.map_2d_view.center_x
            : (state.camera.is_ortho() ? state.camera.iso_target().x : state.camera.position().x);
        const double cz = (state.viewport_mode == ViewportMode::Map2D)
            ? state.map_2d_view.center_z
            : (state.camera.is_ortho() ? state.camera.iso_target().z : state.camera.position().z);
        const auto bx = static_cast<std::int32_t>(std::floor(cx));
        const auto bz = static_cast<std::int32_t>(std::floor(cz));
        state.selection_min = mmep::world::BlockPos{bx - 32, state.world_bounds_min_y, bz - 32};
        state.selection_max = mmep::world::BlockPos{bx + 31, state.world_bounds_max_y, bz + 31};
        state.autofit_selection_y_to_blocks();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Выделить область 64×64 блоков вокруг камеры / центра карты и подобрать высоту Y");
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("+16")) {
        state.selection_min.x = lo.x - 16;
        state.selection_min.y = lo.y;
        state.selection_min.z = lo.z - 16;
        state.selection_max.x = hi.x + 16;
        state.selection_max.y = hi.y;
        state.selection_max.z = hi.z + 16;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Расширить область выделения на 16 блоков (1 чанк) по X и Z");
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("-16")) {
        const std::int32_t nx0 = (hi.x - lo.x > 32) ? (lo.x + 16) : lo.x;
        const std::int32_t nx1 = (hi.x - lo.x > 32) ? (hi.x - 16) : hi.x;
        const std::int32_t nz0 = (hi.z - lo.z > 32) ? (lo.z + 16) : lo.z;
        const std::int32_t nz1 = (hi.z - lo.z > 32) ? (hi.z - 16) : hi.z;
        state.selection_min = mmep::world::BlockPos{nx0, lo.y, nz0};
        state.selection_max = mmep::world::BlockPos{nx1, hi.y, nz1};
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Сузить область выделения на 16 блоков по X и Z");
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Фокус")) {
        if (state.viewport_mode == ViewportMode::Map2D) {
            state.focus_map_2d_on_selection();
        } else {
            state.focus_camera_on_selection();
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Навести камеру на выделенную область (F)");
    }
    ImGui::EndDisabled();
}

const char* editor_tool_hint(EditorTool tool) noexcept {
    switch (tool) {
        case EditorTool::SelectBox:
            return "ЛКМ по грани рамки: растянуть/сузить область | ЛКМ: курсор | Alt+ЛКМ: поставить блок | Del/X: сломать";
        case EditorTool::BrushCube:
            return "ЛКМ: рисовать кубом | Shift+ЛКМ: стирать (воздух) | [ / ]: радиус кисти";
        case EditorTool::BrushSphere:
            return "ЛКМ: рисовать сферой | Shift+ЛКМ: стирать (воздух) | [ / ]: радиус кисти";
        case EditorTool::BrushSmooth:
            return "ЛКМ: сглаживать рельеф (клеточное сглаживание 26 соседей) | [ / ]: радиус";
        case EditorTool::BrushBiome:
            return "ЛКМ: перекрасить биом (в сфере или на всю высоту столбца) | [ / ]: радиус";
        case EditorTool::Eyedropper:
            return "ЛКМ или I / Shift+СКМ: взять блок, его BlockState-свойства и биом под курсором";
        case EditorTool::PasteStamp:
            return "ЛКМ в 3D: вставить буфер/.schem на грань (+Shift: утопить на 1 блок) | R / Shift+R: поворот 90°";
    }
    return "";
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

    if (draw_icon_small_button(UiIcon::InstanceBox, "Установить локальный .mrpack...", colors)) {
        open_native_dialog(window, state, DialogAction::ImportMrpackFile);
    }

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
                if (state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }

                ImGui::BeginDisabled(busy);
                if (draw_icon_button(UiIcon::DownloadCloud, "Скачать и подключить", colors, true, ImVec2(-1.0f, 0.0f))) {
                    state.start_modrinth_download_and_mount(state.modrinth.selected_version_idx);
                }
                ImGui::EndDisabled();
            }
        } else if (state.modrinth.versions_project_id == pid) {
            ImGui::TextColored(colors.status_warn, "Нет версий под выбранные фильтры MC / загрузчика.");
        }
    }
}

void draw_inspector_editor_3d(SDL_Window* window, AppState& state, const UiColors& colors) {
    const bool busy = state.is_job_running();

    if (state.session == nullptr) {
        ImGui::TextDisabled("Откройте мир слева (вкладка «Мир»), чтобы редактировать блоки.");
        ImGui::Separator();
    } else if (state.session->is_read_only()) {
        ImGui::TextColored(colors.status_warn, "Режим только чтения (Read-Only) — правки отключены.");
        ImGui::Separator();
    }

    // 1. Выбор инструмента с векторными иконками + понятная подсказка
    ImGui::SeparatorText("Инструмент (также слева во вьюпорте)");
    struct ToolDef {
        EditorTool tool;
        UiIcon icon;
        const char* label;
    };
    static constexpr ToolDef kTools[] = {
        {EditorTool::SelectBox,   UiIcon::SelectBox,   "Выделение"},
        {EditorTool::Eyedropper,  UiIcon::Eyedropper,  "Пипетка"},
        {EditorTool::BrushCube,   UiIcon::BrushCube,   "Кисть: Куб"},
        {EditorTool::BrushSphere, UiIcon::BrushSphere, "Кисть: Сфера"},
        {EditorTool::BrushSmooth, UiIcon::BrushSmooth, "Сглаживание"},
        {EditorTool::BrushBiome,  UiIcon::BrushBiome,  "Кисть: Биом"},
        {EditorTool::PasteStamp,  UiIcon::PasteStamp,  "Штамп"},
    };

    if (ImGui::BeginTable("##ToolGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < 7; ++i) {
            if (i % 2 == 0) {
                ImGui::TableNextRow();
            }
            ImGui::TableSetColumnIndex(i % 2);
            const bool active = (state.editor_tool == kTools[i].tool);
            if (draw_icon_button(kTools[i].icon, kTools[i].label, colors, active, ImVec2(-1.0f, 0.0f))) {
                state.editor_tool = kTools[i].tool;
            }
        }
        ImGui::TableSetColumnIndex(1);
        const bool non_stream_busy_btn = busy && !state.is_streaming_3d_running();
        ImGui::BeginDisabled(non_stream_busy_btn);
        if (draw_icon_button(UiIcon::Folder, "Импорт .schem", colors, false, ImVec2(-1.0f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::ImportSchemFile);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Загрузить Sponge Schematic (.schem v1/v2/v3) в штамп вставки");
        }
        ImGui::EndDisabled();
        ImGui::EndTable();
    }

    // Контекстная подсказка управления прямо под выбранным инструментом
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
    if (ImGui::BeginChild(
            "##ToolHintBox",
            ImVec2(-1.0f, 0.0f),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
            ImGuiWindowFlags_NoScrollbar)) {
        ImGui::TextWrapped("%s", editor_tool_hint(state.editor_tool));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // 2a. Буфер обмена и Штамп (.schem v1/v2/v3)
    const bool show_clipboard_panel =
        (state.editor_tool == EditorTool::PasteStamp || state.clipboard.has_value());
    if (show_clipboard_panel) {
        ImGui::Spacing();
        ImGui::SeparatorText("Буфер обмена и Штамп (.schem)");

        const bool non_stream_busy_cb = busy && !state.is_streaming_3d_running();
        const bool has_w = (state.session != nullptr && !non_stream_busy_cb);
        const bool can_ed = (has_w && !state.session->is_read_only());

        ImGui::BeginDisabled(!has_w);
        if (draw_icon_small_button(UiIcon::Copy, "Копир. (Ctrl+C)", colors)) {
            state.copy_selection_to_clipboard();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::BeginDisabled(!can_ed);
        if (draw_icon_small_button(UiIcon::Cut, "Вырез.", colors)) {
            state.cut_selection_to_clipboard();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::BeginDisabled(non_stream_busy_cb);
        if (draw_icon_small_button(UiIcon::Folder, ".schem...", colors)) {
            open_native_dialog(window, state, DialogAction::ImportSchemFile);
        }
        ImGui::EndDisabled();

        if (state.clipboard.has_value() && !state.clipboard->empty()) {
            const auto& clip = *state.clipboard;
            ImGui::Spacing();
            ImGui::TextColored(colors.accent, "%s", clip.name.c_str());
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::TextDisabled(
                "%dx%dx%d | Блоков: %zu | BE: %zu | Поворот: %d°",
                clip.width,
                clip.height,
                clip.length,
                clip.non_air_count(),
                clip.block_entities.size(),
                state.clipboard_rotation_turns * 90);
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }

            if (draw_icon_small_button(UiIcon::RotateCw, "+90° (R)", colors)) {
                state.rotate_clipboard_90(+1);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("-90°##ClipRotCCW")) {
                state.rotate_clipboard_90(-1);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Зерк. X")) {
                state.flip_clipboard(true, false);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Зерк. Z")) {
                state.flip_clipboard(false, true);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Обрезать воздух")) {
                if (state.clipboard->trim_empty_bounds()) {
                    state.log_status(
                        StatusSeverity::Info,
                        "Штамп обрезан по непустым блокам: " +
                            std::to_string(state.clipboard->width) + "x" +
                            std::to_string(state.clipboard->height) + "x" +
                            std::to_string(state.clipboard->length));
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Удалить пустые воздушные слои по краям штампа (не трогая воздух внутри)");
            }

            ImGui::Checkbox("Пропускать воздух (skip_air)", &state.paste_skip_air);
            ImGui::Checkbox("Центрировать по XZ на курсоре", &state.paste_center_xz);
            ImGui::Checkbox("Переносить BlockEntities (сундуки/таблички)", &state.paste_include_block_entities);
            if (!clip.biomes.empty()) {
                ImGui::Checkbox("Переносить биомы из штампа", &state.paste_biomes);
            }

            const float half_w = std::max(80.0f, (ImGui::GetContentRegionAvail().x - 6.0f) * 0.55f);
            ImGui::BeginDisabled(!can_ed);
            if (draw_icon_button(UiIcon::PasteStamp, "Вставить в курсор", colors, true, ImVec2(half_w, 0.0f))) {
                state.paste_clipboard_at(state.cursor_block);
            }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::Trash, "Очистить", colors, false, ImVec2(-1.0f, 0.0f))) {
                state.clear_clipboard();
            }
        } else {
            ImGui::TextDisabled("Буфер пуст. Выделите постройку и нажмите Ctrl+C или загрузите .schem.");
        }
    }

    // 2. Контекстные параметры кисти (показываются ТОЛЬКО когда активна кисть!)
    const bool is_brush =
        (state.editor_tool == EditorTool::BrushCube ||
         state.editor_tool == EditorTool::BrushSphere ||
         state.editor_tool == EditorTool::BrushSmooth ||
         state.editor_tool == EditorTool::BrushBiome);
    if (is_brush) {
        ImGui::Spacing();
        ImGui::SeparatorText("Параметры кисти");
        ImGui::SliderInt("Радиус ([ / ])", &state.brush_radius, 1, 64);
        if (state.editor_tool == EditorTool::BrushCube || state.editor_tool == EditorTool::BrushSphere) {
            if (draw_icon_button(
                    UiIcon::Eraser,
                    state.brush_eraser_mode ? "Режим: ЛАСТИК (стирает в воздух)" : "Режим: Рисование (нажми для ластика)",
                    colors,
                    state.brush_eraser_mode,
                    ImVec2(-1.0f, 0.0f))) {
                state.brush_eraser_mode = !state.brush_eraser_mode;
            }
        }
        if (state.editor_tool == EditorTool::BrushSmooth) {
            ImGui::SliderInt("Проходы сглаж.", &state.smooth_iterations, 1, 4);
        }

        if (state.editor_tool == EditorTool::BrushBiome) {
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
            ImGui::Checkbox("На всю высоту столбца Y", &state.biome_full_column);
        }

        const int active_masks =
            (state.mask_only_air ? 1 : 0) +
            (state.mask_only_non_air ? 1 : 0) +
            (state.mask_clip_to_selection ? 1 : 0) +
            (state.mask_use_target_block ? 1 : 0);
        char mask_hdr[48];
        std::snprintf(mask_hdr, sizeof(mask_hdr), "Маски кисти (%d)##BrushMasksHdr", active_masks);
        if (ImGui::CollapsingHeader(mask_hdr, active_masks > 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            if (ImGui::Checkbox("Только воздух", &state.mask_only_air) && state.mask_only_air) {
                state.mask_only_non_air = false;
            }
            if (ImGui::Checkbox("Только не-воздух", &state.mask_only_non_air) && state.mask_only_non_air) {
                state.mask_only_air = false;
            }
            ImGui::Checkbox("Внутри области выделения", &state.mask_clip_to_selection);
            ImGui::Checkbox("Только поверх блока From ID", &state.mask_use_target_block);
            if (state.mask_use_target_block) {
                ImGui::SetNextItemWidth(-1.0f);
                input_text_string("##MaskTargetBlock", state.replace_target_block_id);
            }
        }
    }

    // 3. Активный блок и умный категоризированный каталог блоков (как в Mine-imator / Creative)
    if (state.editor_tool != EditorTool::BrushBiome &&
        state.editor_tool != EditorTool::BrushSmooth &&
        state.editor_tool != EditorTool::PasteStamp) {
        ImGui::Spacing();
        ImGui::SeparatorText("Палитра блоков");

        ImGui::SetNextItemWidth(-1.0f);
        input_text_string("##ActiveBlockId", state.active_block_id);
        {
            const auto built_st = state.build_active_block_state();
            const auto valid_res = mmep::world::normalize_and_validate_resource_id(built_st.id);
            if (!valid_res) {
                ImGui::TextColored(
                    colors.status_err,
                    "Некорректный ID блока (только a-z, 0-9, _, -, ., /)");
            } else {
                const std::string cur_friendly = friendly_block_name(valid_res.value());
                ImGui::TextDisabled("Выбран: %s (%s)", cur_friendly.c_str(),
                                    block_category_label(classify_block_category(valid_res.value())).data());
                if (state.has_vanilla_client_loaded() &&
                    !state.vfs_block_ids.empty() &&
                    valid_res.value() != "minecraft:air" &&
                    !std::binary_search(state.vfs_block_ids.begin(), state.vfs_block_ids.end(), valid_res.value())) {
                    ImGui::TextColored(
                        colors.status_warn,
                        "Не найден в загруженных ассетах (возможна опечатка или не подключён мод)");
                }
            }
        }

        // Выбор осмысленной категории блоков (Природа, Дерево, Стройка, Стекло и Цвет, Освещение, Растения, Декор, Жидкости, Моды)
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##BlockCategoryCombo", block_category_label(state.palette_category).data())) {
            for (int ci = 0; ci < static_cast<int>(BlockCategory::Count); ++ci) {
                const auto cat = static_cast<BlockCategory>(ci);
                const bool sel = (state.palette_category == cat);
                if (ImGui::Selectable(block_category_label(cat).data(), sel)) {
                    state.palette_category = cat;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        // Фильтр по названию (русскому или ID блока, включая моды)
        ImGui::SetNextItemWidth(-1.0f);
        input_text_string("##BlockFilter", state.block_filter_query);
        if (state.block_filter_query.empty() && !ImGui::IsItemActive()) {
            const ImVec2 min_r = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(min_r.x + 8.0f, min_r.y + 4.0f),
                ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                "Фильтр по названию или ID (напр. фонарь, stone, create:)...");
        }

        if (ImGui::BeginChild("##BlockPaletteList", ImVec2(0.0f, 168.0f), ImGuiChildFlags_Borders)) {
            std::size_t shown = 0;
            for (const auto& block_id : state.vfs_block_ids) {
                if (state.palette_category != BlockCategory::All &&
                    classify_block_category(block_id) != state.palette_category) {
                    continue;
                }
                const std::string label_ru = friendly_block_name(block_id);
                if (!state.block_filter_query.empty() &&
                    !contains_case_insensitive(block_id, state.block_filter_query) &&
                    !contains_case_insensitive(label_ru, state.block_filter_query)) {
                    continue;
                }
                const bool selected = (state.active_block_id == block_id);
                const std::string row_text = label_ru + "  [" + block_id + "]##blk_" + block_id;
                if (ImGui::Selectable(row_text.c_str(), selected)) {
                    state.active_block_id = block_id;
                    state.active_block_props.clear();
                }
                if (++shown >= 250) {
                    ImGui::TextDisabled("...уточните фильтр (показаны первые 250)");
                    break;
                }
            }
            if (shown == 0) {
                ImGui::TextDisabled("Нет блоков по выбранной категории и фильтру.");
            }
        }
        ImGui::EndChild();

        char prop_hdr[64];
        std::snprintf(
            prop_hdr,
            sizeof(prop_hdr),
            "Свойства BlockState (%zu)##BlockPropsHdr",
            state.active_block_props.size());
        if (ImGui::CollapsingHeader(prop_hdr)) {
            if (ImGui::SmallButton("+ facing")) {
                state.active_block_props.push_back(BlockPropertyDraft{"facing", "north"});
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("+ waterlogged")) {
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
            const std::string canonical = state.build_active_block_state().canonical_key();
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::TextColored(colors.accent, "%s", canonical.c_str());
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }
        }
    }

    // 4. Многопоточные массовые операции с выделением (БЕЗ лимита 16M блоков!)
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Массовые операции с выделением (Многопоток)", ImGuiTreeNodeFlags_DefaultOpen)) {
        const auto [lo, hi] = state.normalized_selection();
        const auto sw = static_cast<std::int64_t>(hi.x) - lo.x + 1;
        const auto sh = static_cast<std::int64_t>(hi.y) - lo.y + 1;
        const auto sl = static_cast<std::int64_t>(hi.z) - lo.z + 1;
        ImGui::TextDisabled("Область: %lld×%lld×%lld (%lld бл.) | Потоков: %u",
                            static_cast<long long>(sw),
                            static_cast<long long>(sh),
                            static_cast<long long>(sl),
                            static_cast<long long>(sw * sh * sl),
                            state.resolved_worker_thread_count());

        const bool bulk_running = state.is_bulk_edit_running();
        if (bulk_running) {
            std::size_t p_done = 0;
            std::size_t p_tot = 0;
            std::string p_stage;
            {
                std::lock_guard lock(state.job.mutex);
                p_done = state.job.progress_done;
                p_tot = state.job.progress_total;
                p_stage = state.job.stage;
            }
            ImGui::TextColored(colors.accent, "%s", p_stage.c_str());
            const float frac = (p_tot > 0) ? (static_cast<float>(p_done) / static_cast<float>(p_tot)) : 0.0f;
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f));
            if (draw_icon_button(UiIcon::Stop, "Отменить операцию (Esc)", colors, true, ImVec2(-1.0f, 0.0f))) {
                state.cancel_background_job();
            }
            ImGui::Spacing();
        }

        const bool non_stream_busy = busy && !state.is_streaming_3d_running();
        const bool can_edit = (state.session != nullptr && !state.session->is_read_only() && !non_stream_busy);
        ImGui::BeginDisabled(!can_edit);

        const float half_btn = std::max(80.0f, (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f);
        if (draw_icon_button(UiIcon::FillBucket, "Заполнить", colors, true, ImVec2(half_btn, 0.0f))) {
            state.execute_fill_selection();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Заполнить всю выделенную область выбранным блоком в многопоточном режиме (без лимита размера)");
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (draw_icon_button(UiIcon::Eraser, "Очистить (Air)", colors, false, ImVec2(-1.0f, 0.0f))) {
            state.execute_clear_selection();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Удалить все блоки в выделении (заполнить воздухом) в многопоточном режиме — работает на любых объёмах");
        }

        ImGui::Spacing();
        ImGui::TextDisabled("Заменить блок (что → выбранный выше):");
        const float pick_w = 96.0f;
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - pick_w - 6.0f));
        input_text_string("##ReplaceFromBlockId", state.replace_target_block_id);
        ImGui::SameLine();
        if (draw_icon_button(UiIcon::Eyedropper, "Курсор", colors, false, ImVec2(pick_w, 0.0f))) {
            if (state.session != nullptr) {
                if (auto b = state.session->get_block(state.cursor_block); b.ok()) {
                    state.replace_target_block_id = state.session->block_interner().get(b.value()).id;
                }
            }
        }
        ImGui::Checkbox("Игнорировать BlockState-свойства (повороты, snowy...)", &state.replace_match_any_state);
        if (draw_icon_button(UiIcon::ReplaceSwap, "Заменить в выделении", colors, false, ImVec2(-1.0f, 0.0f))) {
            state.execute_replace_selection();
        }

        ImGui::Spacing();
        if (draw_icon_button(UiIcon::BrushBiome, "Задать биом всей области", colors, false, ImVec2(-1.0f, 0.0f))) {
            state.execute_set_biome_selection();
        }

        ImGui::Spacing();
        ImGui::TextDisabled("Быстрая очистка области (1 клик):");
        if (draw_icon_small_button(UiIcon::DrainWater, "Осушить", colors)) {
            state.execute_quick_clean_selection(0);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::LeafOff, "Убрать траву/листву", colors)) {
            state.execute_quick_clean_selection(1);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::Eraser, "Снег", colors)) {
            state.execute_quick_clean_selection(2);
        }

        ImGui::EndDisabled();
    }

    // 5. Скорость камеры и курсор (свёрнуто, чтобы не захламлять)
    if (ImGui::CollapsingHeader("Камера и Курсор")) {
        ImGui::SliderFloat(
            "Скорость полёта",
            &state.camera_speed,
            1.0f,
            2000.0f,
            "%.0f бл/с",
            ImGuiSliderFlags_Logarithmic);
        if (ImGui::Checkbox("Физика ходьбы (гравитация и коллизия, G)", &state.camera_walk_physics)) {
            state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            state.camera_on_ground = false;
            state.camera_smooth_step_y = 0.0;
        }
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
        if (ImGui::SmallButton("Настройки камеры и клавиш (Ctrl+,)")) {
            state.preferences_tab = 1;
            state.show_preferences_modal = true;
        }
    }
}

void draw_inspector_block_filter(AppState& state, const UiColors& colors) {
    const bool streaming = state.is_streaming_3d_running();
    const bool non_stream_busy = state.is_job_running() && !streaming;

    ImGui::TextWrapped(
        "Фильтр видимости блоков влияет на построение 3D-сцены и 3D-экспорт (GLB / OBJ). "
        "Удобно для скрытия растительности, воды или камня при осмотре построек и руд.");
    ImGui::Spacing();

    ImGui::BeginDisabled(non_stream_busy);

    ImGui::SeparatorText("Быстрые переключатели");
    ImGui::Checkbox("Только поверхность (для больших областей)", &state.mesh_options.surface_only);
    if (state.mesh_options.surface_only) {
        ImGui::SliderInt("Глубина обрывов (блоков)", &state.mesh_options.surface_margin_below, 2, 24);
    }
    ImGui::Checkbox("Показывать жидкости (вода / лава)", &state.mesh_options.include_fluids);
    ImGui::Checkbox("Скрыть растения, цветы и листву", &state.mesh_options.hide_plants);
    ImGui::Checkbox("Скрыть камень, сланец и породу (X-Ray)", &state.mesh_options.hide_stone_and_deepslate);
    if (ImGui::Checkbox("Цветные блоки без client.jar (вместо эмокубов)", &state.mesh_options.colorize_missing_blocks)) {
        state.save_settings();
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Показать только совпадающие (подстрока)");
    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##OnlyBlockSubstr", state.mesh_options.only_block_substring);
    if (state.mesh_options.only_block_substring.empty() && !ImGui::IsItemActive()) {
        const ImVec2 min_r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(min_r.x + 8.0f, min_r.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Пусто = все блоки (напр. ore, chest, create:)");
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Исключённые блоки (скрыть по ID)");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 86.0f);
    input_text_string("##ExcludeBlockInput", state.scene_filter_exclude_input);
    ImGui::SameLine();
    if (ImGui::Button("Скрыть##AddExclBtn", ImVec2(-1.0f, 0.0f))) {
        if (!state.scene_filter_exclude_input.empty()) {
            std::string id = state.scene_filter_exclude_input;
            if (id.find(':') == std::string::npos) {
                id = "minecraft:" + id;
            }
            state.mesh_options.excluded_block_ids.insert(std::move(id));
            state.scene_filter_exclude_input.clear();
        }
    }
    if (ImGui::SmallButton("+ Скрыть активный блок из палитры")) {
        if (!state.active_block_id.empty()) {
            state.mesh_options.excluded_block_ids.insert(state.active_block_id);
        }
    }
    if (!state.mesh_options.excluded_block_ids.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Очистить список")) {
            state.mesh_options.excluded_block_ids.clear();
        }
    }

    if (ImGui::BeginChild("##ExcludedBlocksList", ImVec2(0.0f, 130.0f), ImGuiChildFlags_Borders)) {
        if (state.mesh_options.excluded_block_ids.empty()) {
            ImGui::TextDisabled("Список исключений пуст.");
        } else {
            std::string to_remove;
            for (const auto& bid : state.mesh_options.excluded_block_ids) {
                ImGui::PushID(bid.c_str());
                if (ImGui::SmallButton("x")) {
                    to_remove = bid;
                }
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::Text("%s  (%s)", friendly_block_name(bid).c_str(), bid.c_str());
                ImGui::PopID();
            }
            if (!to_remove.empty()) {
                state.mesh_options.excluded_block_ids.erase(to_remove);
            }
        }
    }
    ImGui::EndChild();

    ImGui::Spacing();
    const bool can_apply = (state.session != nullptr && !non_stream_busy);
    ImGui::BeginDisabled(!can_apply);
    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 1.0f));
    if (ImGui::Button("Применить фильтр к 3D-сцене", ImVec2(-1.0f, 0.0f))) {
        if (state.viewport_mode == ViewportMode::Map2D) {
            state.set_viewport_mode(ViewportMode::Perspective3D);
        }
        state.start_viewport_mesh_around_camera(false);
    }
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();

    if (ImGui::Button("Сбросить все фильтры", ImVec2(-1.0f, 0.0f))) {
        state.mesh_options.surface_only = false;
        state.stream_surface_only_override = false;
        state.mesh_options.include_fluids = true;
        state.mesh_options.hide_plants = false;
        state.mesh_options.hide_stone_and_deepslate = false;
        state.mesh_options.only_block_substring.clear();
        state.mesh_options.excluded_block_ids.clear();
        if (state.session != nullptr && state.viewport_mode != ViewportMode::Map2D) {
            state.start_viewport_mesh_around_camera(false);
        }
    }

    ImGui::EndDisabled();
}

void draw_inspector_export(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors) {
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
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 1.0f));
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

        if (state.hd_screenshot.camera_mode != HdScreenshotCameraMode::CurrentView) {
            static constexpr const char* kBoundsLabels[] = {
                "Кадрировать: Вся загруженная 3D-сцена",
                "Кадрировать: Область выделения (Box)",
            };
            const int bnd_idx = static_cast<int>(state.hd_screenshot.target_bounds);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##HdBoundsCombo", kBoundsLabels[std::clamp(bnd_idx, 0, 1)])) {
                for (int i = 0; i < 2; ++i) {
                    const bool sel = (bnd_idx == i);
                    if (ImGui::Selectable(kBoundsLabels[i], sel)) {
                        state.hd_screenshot.target_bounds = static_cast<HdScreenshotTargetBounds>(i);
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }

            const auto [shot_lo, shot_hi] = state.resolve_hd_screenshot_bounds(renderer);
            const auto sw = static_cast<std::int64_t>(shot_hi.x) - shot_lo.x + 1;
            const auto sh = static_cast<std::int64_t>(shot_hi.y) - shot_lo.y + 1;
            const auto sl = static_cast<std::int64_t>(shot_hi.z) - shot_lo.z + 1;
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::TextDisabled(
                "Охват: %lldx%lldx%lld бл. (Y:%d..%d)",
                static_cast<long long>(sw),
                static_cast<long long>(sh),
                static_cast<long long>(sl),
                shot_lo.y,
                shot_hi.y);
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }

            ImGui::TextDisabled("Поворот:");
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
        if (state.hd_screenshot.camera_mode != HdScreenshotCameraMode::CurrentView) {
            if (draw_icon_button(UiIcon::Camera, "Показать ракурс во вьюпорте", colors, false, ImVec2(-1.0f, 0.0f))) {
                state.preview_hd_screenshot_camera(renderer);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Навести 3D-вьюпорт точно так же, как будет откадрирован HD-скриншот");
            }
        }
        if (draw_icon_button(UiIcon::ExportOut, "Сохранить HD-скриншот (.png)...", colors, true, ImVec2(-1.0f, 0.0f))) {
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
    const UiColors colors = make_ui_colors(state.theme, state.accent);
    const bool busy = state.is_job_running();
    const bool non_stream_busy = busy && !state.is_streaming_3d_running();

    if (ImGui::Begin("Проект и Ресурсы###LeftDock", &state.show_left_panel, ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::BeginTabBar("##LeftProjectTabs")) {
            auto tab_flags = [&](int idx) -> ImGuiTabItemFlags {
                if (state.left_panel_tab_request == idx) {
                    state.left_panel_tab_request = -1;
                    return ImGuiTabItemFlags_SetSelected;
                }
                return ImGuiTabItemFlags_None;
            };

            // =================================================================
            // Вкладка 1: МИР, НАВИГАЦИЯ И ИНСТАНСЫ
            // =================================================================
            if (ImGui::BeginTabItem("Мир", nullptr, tab_flags(0))) {
                ImGui::BeginDisabled(non_stream_busy);
                ImGui::Checkbox("Открывать в режиме Read-Only", &state.open_read_only);

                if (ImGui::Button("Открыть мир...", ImVec2(ImGui::GetContentRegionAvail().x * 0.64f, 0.0f))) {
                    open_native_dialog(window, state, DialogAction::OpenWorldFolder);
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(state.session == nullptr);
                if (ImGui::Button("Закрыть", ImVec2(-1.0f, 0.0f))) {
                    state.close_world();
                }
                ImGui::EndDisabled();
                ImGui::EndDisabled();

                if (state.session != nullptr) {
                    ImGui::Spacing();
                    if (ImGui::BeginTable(
                            "##LeftWorldMeta",
                            2,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("K", ImGuiTableColumnFlags_WidthFixed, 92.0f);
                        ImGui::TableSetupColumn("V", ImGuiTableColumnFlags_WidthStretch);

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

                        row("Мир", mmep::io::path_to_utf8(state.current_world_dir.filename()));
                        row("DataVersion", std::to_string(state.session->world_data_version()), true);
                        row("Чанков", std::to_string(state.world_existing_chunks.size()), true);
                        row("Высоты Y",
                            std::to_string(state.world_bounds_min_y) + " .. " +
                                std::to_string(state.world_bounds_max_y),
                            true);
                        if (state.world_spawn.has_value()) {
                            row("Спавн",
                                std::to_string(state.world_spawn->x) + ", " +
                                    std::to_string(state.world_spawn->y) + ", " +
                                    std::to_string(state.world_spawn->z),
                                true);
                        }
                        ImGui::EndTable();
                    }

                    // Быстрая навигация: К спавну / Перейти к координатам X Z
                    ImGui::Spacing();
                    if (ImGui::CollapsingHeader("Навигация по координатам", ImGuiTreeNodeFlags_DefaultOpen)) {
                        static int goto_xz[2] = {0, 0};
                        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.62f);
                        ImGui::InputInt2("##GotoXZ", goto_xz);
                        ImGui::SameLine();
                        if (ImGui::Button("Перейти##GotoBtn", ImVec2(-1.0f, 0.0f))) {
                            const int target_y = state.probe_surface_y_at(goto_xz[0], goto_xz[1]).value_or(
                                std::clamp(
                                    (state.world_bounds_min_y + state.world_bounds_max_y) / 2,
                                    state.world_bounds_min_y,
                                    state.world_bounds_max_y));
                            state.map_2d_view.center_x = static_cast<double>(goto_xz[0]);
                            state.map_2d_view.center_z = static_cast<double>(goto_xz[1]);
                            state.cursor_block = mmep::world::BlockPos{goto_xz[0], target_y, goto_xz[1]};
                            const mmep::world::BlockPos lo{
                                goto_xz[0] - 24,
                                std::max(state.world_bounds_min_y, target_y - 32),
                                goto_xz[1] - 24};
                            const mmep::world::BlockPos hi{goto_xz[0] + 24, target_y + 4, goto_xz[1] + 24};
                            state.camera.focus_box(lo, hi);
                            if (state.viewport_mode != ViewportMode::Map2D) {
                                state.start_viewport_mesh_around_camera(false);
                            }
                        }
                        if (state.world_spawn.has_value()) {
                            if (ImGui::SmallButton("Перейти к спавну")) {
                                goto_xz[0] = state.world_spawn->x;
                                goto_xz[1] = state.world_spawn->z;
                                const int sp_y = state.probe_surface_y_at(goto_xz[0], goto_xz[1])
                                    .value_or(state.world_spawn->y);
                                state.map_2d_view.center_x = static_cast<double>(state.world_spawn->x);
                                state.map_2d_view.center_z = static_cast<double>(state.world_spawn->z);
                                const mmep::world::BlockPos lo{
                                    state.world_spawn->x - 24,
                                    std::max(state.world_bounds_min_y, sp_y - 32),
                                    state.world_spawn->z - 24};
                                const mmep::world::BlockPos hi{
                                    state.world_spawn->x + 24,
                                    sp_y + 4,
                                    state.world_spawn->z + 24};
                                state.camera.focus_box(lo, hi);
                                if (state.viewport_mode != ViewportMode::Map2D) {
                                    state.start_viewport_mesh_around_camera(false);
                                }
                            }
                        }
                    }

                    if (ImGui::CollapsingHeader("Область выделения (Box)")) {
                        draw_selection_bounds_editor(state);
                        if (ImGui::SmallButton("Загрузить выделение в 3D")) {
                            if (state.viewport_mode == ViewportMode::Map2D) {
                                state.focus_camera_on_selection();
                                state.set_viewport_mode(ViewportMode::Perspective3D);
                            }
                            state.start_viewport_mesh_job();
                        }
                    }
                } else {
                    ImGui::Spacing();
                    ImGui::TextDisabled("Выберите папку сохранения или кликните по миру из инстанса ниже.");
                }

                // Локальные инстансы лаунчеров
                ImGui::Spacing();
                ImGui::SeparatorText("Инстансы лаунчеров");
                ImGui::BeginDisabled(non_stream_busy);
                if (ImGui::SmallButton("Обновить")) {
                    state.refresh_local_instances();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Сканировать папку...")) {
                    open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(%zu)", state.local_instances.size());

                const float inst_h = std::max(120.0f, ImGui::GetContentRegionAvail().y);
                if (ImGui::BeginChild("##InstancesChild", ImVec2(0.0f, inst_h), ImGuiChildFlags_Borders)) {
                    if (state.local_instances.empty()) {
                        ImGui::TextDisabled("Инстансы не найдены.");
                        ImGui::TextDisabled("Нажмите «Сканировать папку...» для Prism / MultiMC / .minecraft.");
                    } else {
                        for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
                            const auto& inst = state.local_instances[i];
                            ImGui::PushID(static_cast<int>(i));
                            const std::string node_label =
                                inst.name + " [" + std::string(mmep::assets::launcher_kind_name(inst.launcher)) + "]";
                            if (ImGui::TreeNodeEx(node_label.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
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
                ImGui::EndTabItem();
            }

            // =================================================================
            // Вкладка 2: РЕСУРСЫ (стек Asset VFS: client.jar -> Моды -> Ресурспаки)
            // =================================================================
            char res_tab_label[64];
            std::snprintf(
                res_tab_label,
                sizeof(res_tab_label),
                "Ресурсы (%zu)##LeftResTab",
                state.asset_profile.mods.size() + state.asset_profile.resource_packs.size());
            if (ImGui::BeginTabItem(res_tab_label, nullptr, tab_flags(1))) {
                ImGui::BeginDisabled(non_stream_busy);

                // Крупная кнопка полного Менеджера модов в стиле Prism Launcher
                if (draw_icon_button(UiIcon::ModPuzzle, "Менеджер модов и ресурсов...", colors, true, ImVec2(-1.0f, 30.0f))) {
                    state.mods_manager_tab = 0;
                    state.show_mods_manager_modal = true;
                }
                ImGui::Spacing();

                // 1. Vanilla client.jar
                ImGui::SeparatorText("1. Текстуры Minecraft (client.jar)");
                if (state.asset_profile.vanilla_client_jar.empty()) {
                    ImGui::TextColored(colors.status_warn, "Не выбран (цветной 3D-режим)");
                } else {
                    ImGui::TextColored(
                        colors.status_ok,
                        "%s",
                        mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar.filename()).c_str());
                }
                if (draw_icon_button(UiIcon::JavaJar, "Выбрать client.jar...", colors, false, ImVec2(-1.0f, 0.0f))) {
                    open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                }
                ImGui::TextDisabled("В VFS файлов: %zu | Блоков: %zu",
                                    state.vfs_indexed_files,
                                    state.vfs_block_ids.size());

                // 2. Моды (свободная локальная загрузка, без проверок хэшей!)
                ImGui::Spacing();
                ImGui::SeparatorText("2. Моды (локально и Modrinth)");
                if (draw_icon_small_button(UiIcon::Plus, "Файлы", colors)) {
                    open_native_dialog(window, state, DialogAction::AddModFile);
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (draw_icon_small_button(UiIcon::Folder, "Папка", colors)) {
                    open_native_dialog(window, state, DialogAction::AddModsFolder);
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth", colors)) {
                    state.mods_manager_tab = 3;
                    state.show_mods_manager_modal = true;
                }

                int remove_mod_idx = -1;
                if (ImGui::BeginChild("##VfsModsList", ImVec2(0.0f, 175.0f), ImGuiChildFlags_Borders)) {
                    if (state.asset_profile.mods.empty()) {
                        ImGui::TextDisabled("Моды не добавлены.");
                        ImGui::TextDisabled("Нажмите «+ Файлы» или «Менеджер модов» выше.");
                    } else {
                        for (std::size_t i = 0; i < state.asset_profile.mods.size(); ++i) {
                            const auto& mod = state.asset_profile.mods[i];
                            const ModFileMetadata& meta = state.mod_meta_cache.get(mod.path);
                            ImGui::PushID(static_cast<int>(i));
                            bool enabled = mod.enabled;
                            if (ImGui::Checkbox("##ModEn", &enabled)) {
                                state.set_mod_enabled(i, enabled);
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            const ImVec2 ip = ImGui::GetCursorScreenPos();
                            draw_ui_icon(
                                ImGui::GetWindowDrawList(),
                                ImVec2(ip.x, ip.y + 3.0f),
                                13.0f,
                                UiIcon::ModPuzzle,
                                enabled ? ImGui::ColorConvertFloat4ToU32(colors.accent)
                                        : ImGui::ColorConvertFloat4ToU32(colors.text_muted));
                            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 17.0f);
                            const std::string& label = meta.display_name.empty() ? mod.display_name : meta.display_name;
                            if (!enabled) {
                                ImGui::TextDisabled("%s", label.c_str());
                            } else {
                                ImGui::TextUnformatted(label.c_str());
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("%s (%s %s)\nФайл: %s",
                                                  label.c_str(),
                                                  meta.loader.c_str(),
                                                  meta.version.c_str(),
                                                  mod.display_name.c_str());
                            }
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 4.0f, ImGui::GetWindowContentRegionMax().x - 22.0f));
                            if (ImGui::SmallButton("x")) {
                                remove_mod_idx = static_cast<int>(i);
                            }
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndChild();
                if (remove_mod_idx >= 0) {
                    state.remove_mod(static_cast<std::size_t>(remove_mod_idx));
                }

                // 3. Ресурспаки
                ImGui::Spacing();
                ImGui::SeparatorText("3. Ресурспаки (верхний главнее)");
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

                const float rp_list_h = std::max(95.0f, ImGui::GetContentRegionAvail().y - 54.0f);
                if (ImGui::BeginChild("##VfsResourcePacksList", ImVec2(0.0f, rp_list_h), ImGuiChildFlags_Borders)) {
                    if (state.asset_profile.resource_packs.empty()) {
                        ImGui::TextDisabled("Ресурспаки не добавлены.");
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

                ImGui::Spacing();
                if (ImGui::Button("Сохранить профиль", ImVec2(ImGui::GetContentRegionAvail().x * 0.5f - 3.0f, 0.0f))) {
                    open_native_dialog(window, state, DialogAction::SaveProfileJson);
                }
                ImGui::SameLine();
                if (ImGui::Button("Загрузить профиль", ImVec2(-1.0f, 0.0f))) {
                    open_native_dialog(window, state, DialogAction::LoadProfileJson);
                }

                ImGui::EndDisabled();
                ImGui::EndTabItem();
            }

            // =================================================================
            // Вкладка 3: MODRINTH API v2 (поиск, загрузка SHA-512, .mrpack)
            // =================================================================
            ImGuiTabItemFlags mr_flags = tab_flags(2);
            if (state.modrinth.focus_tab_requested) {
                mr_flags |= ImGuiTabItemFlags_SetSelected;
                state.modrinth.focus_tab_requested = false;
            }
            if (ImGui::BeginTabItem("Modrinth", nullptr, mr_flags)) {
                draw_modrinth_browser_tab(window, state, colors);
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void draw_right_inspector_panel(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer) {
    const UiColors colors = make_ui_colors(state.theme, state.accent);

    if (ImGui::Begin("Свойства###RightDock", &state.show_right_panel, ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::BeginTabBar("##RightToolsTabs")) {
            auto tab_flags = [&](int idx) -> ImGuiTabItemFlags {
                if (state.right_panel_tab_request == idx) {
                    state.right_panel_tab_request = -1;
                    return ImGuiTabItemFlags_SetSelected;
                }
                return ImGuiTabItemFlags_None;
            };

            if (ImGui::BeginTabItem("Редактор", nullptr, tab_flags(0))) {
                draw_inspector_editor_3d(window, state, colors);
                ImGui::EndTabItem();
            }
            const int filter_count =
                (state.mesh_options.hide_plants ? 1 : 0) +
                (state.mesh_options.hide_stone_and_deepslate ? 1 : 0) +
                (!state.mesh_options.include_fluids ? 1 : 0) +
                (!state.mesh_options.only_block_substring.empty() ? 1 : 0) +
                static_cast<int>(state.mesh_options.excluded_block_ids.size());
            char filt_tab[48];
            if (filter_count > 0) {
                std::snprintf(filt_tab, sizeof(filt_tab), "Фильтр (%d)##RightFilterTab", filter_count);
            } else {
                std::snprintf(filt_tab, sizeof(filt_tab), "Фильтр##RightFilterTab");
            }
            if (ImGui::BeginTabItem(filt_tab, nullptr, tab_flags(1))) {
                draw_inspector_block_filter(state, colors);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Экспорт", nullptr, tab_flags(2))) {
                draw_inspector_export(window, state, renderer, colors);
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

} // namespace mmep::desktop
