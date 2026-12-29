// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_panels.hpp"

#include "ui_icons.hpp"
#include "ui_layout_internal.hpp"
#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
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
        state.mark_session_modified();
    }
    if (ImGui::DragInt3("Макс (X Y Z)##SelMax", max_arr, 1.0f)) {
        state.selection_max = mmep::world::BlockPos{max_arr[0], max_arr[1], max_arr[2]};
        state.mark_session_modified();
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
        state.mark_session_modified();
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
        state.mark_session_modified();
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
        state.mark_session_modified();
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
        state.mark_session_modified();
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
        ImGui::SetTooltip("Навести камеру на выделенную область (%s)",
                          key_display_name(state.settings.keys.focus_selection));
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
        if (draw_icon_button(UiIcon::Folder, "Импорт структ.", colors, false, ImVec2(-1.0f, 0.0f))) {
            open_native_dialog(window, state, DialogAction::ImportSchemFile);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Загрузить Sponge (.schem), Litematica (.litematic) или Structure (.nbt) в штамп");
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
        ImGui::SeparatorText("Буфер обмена и Штамп (.schem / .litematic / .nbt)");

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
        if (draw_icon_small_button(UiIcon::Folder, "Файл...", colors)) {
            open_native_dialog(window, state, DialogAction::ImportSchemFile);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Загрузить .schem, .litematic или .nbt структуру");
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
                const ImTextureID bicon = state.get_block_icon_ui(block_id);
                if (bicon != 0) {
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
                    if (pio.DrawCallback_SetSamplerNearest != nullptr) {
                        dl->AddCallback(pio.DrawCallback_SetSamplerNearest, nullptr);
                    }
                    ImGui::Image(bicon, ImVec2(16.0f, 16.0f));
                    if (pio.DrawCallback_SetSamplerLinear != nullptr) {
                        dl->AddCallback(pio.DrawCallback_SetSamplerLinear, nullptr);
                    }
                    ImGui::SameLine(0.0f, 5.0f);
                }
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
            if (state.session != nullptr && !state.is_job_running()) {
                if (auto b = state.session->get_block(state.cursor_block); b.ok()) {
                    state.replace_target_block_id = state.session->block_interner().get(b.value()).id;
                }
            }
        }
        ImGui::Checkbox("Любое состояние блока (повороты...)", &state.replace_match_any_state);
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
        const float min_s = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
        const float max_s = std::clamp(state.settings.camera_speed_max, std::max(min_s + 1.0f, 50.0f), 50000.0f);
        ImGui::SliderFloat(
            "Скорость полёта",
            &state.camera_speed,
            min_s,
            max_s,
            "%.0f бл/с",
            ImGuiSliderFlags_Logarithmic);
        if (ImGui::SmallButton("24"))   state.camera_speed = std::clamp(24.0f, min_s, max_s);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("150"))  state.camera_speed = std::clamp(150.0f, min_s, max_s);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("800"))  state.camera_speed = std::clamp(800.0f, min_s, max_s);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("3000")) state.camera_speed = std::clamp(3000.0f, min_s, max_s);
        if (ImGui::Checkbox("Физика ходьбы (гравитация и коллизия)", &state.camera_walk_physics)) {
            state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            state.camera_on_ground = false;
            state.camera_smooth_step_y = 0.0;
        }
        if (ImGui::Checkbox("Выделять жидкости лучом (вода/лава)", &state.settings.raycast_select_fluids)) {
            state.save_settings();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Выключено по умолчанию: луч проходит сквозь воду и выделяет гравий/блоки на дне");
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
            state.mark_session_modified();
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
        "Управляет тем, какие блоки строятся в 3D-вьюпорте и при 3D-экспорте (GLB / OBJ).");
    ImGui::Spacing();

    ImGui::BeginDisabled(non_stream_busy);

    // 1. Визуальные переключатели категорий (адаптивно: 2 колонки или 1 на узких экранах)
    ImGui::SeparatorText("Категории отображения");
    const float panel_avail_w = ImGui::GetContentRegionAvail().x;
    const bool compact_1col = (panel_avail_w < 238.0f);
    const float col1_w = compact_1col ? -1.0f : std::max(90.0f, (panel_avail_w - 6.0f) * 0.5f);
    const float col2_w = compact_1col ? -1.0f : col1_w;
    auto next_filter_col = [&]() {
        if (!compact_1col) {
            ImGui::SameLine(0.0f, 6.0f);
        }
    };

    const bool filter_surface_on =
        (state.surface_render_mode == SurfaceRenderMode::ForceSurface) ||
        (state.surface_render_mode == SurfaceRenderMode::Auto && state.active_scene_surface_only);
    const char* filter_surf_lbl =
        (state.surface_render_mode == SurfaceRenderMode::ForceFullCaves)
            ? "Пещеры: ВКЛ"
            : ((state.surface_render_mode == SurfaceRenderMode::Auto && state.active_scene_surface_only)
                   ? "Только верх (авто)"
                   : "Только верх");
    if (draw_icon_button(UiIcon::Layers, filter_surf_lbl, colors, filter_surface_on, ImVec2(col1_w, 28.0f))) {
        if (filter_surface_on) {
            state.surface_render_mode = SurfaceRenderMode::ForceFullCaves;
            state.mesh_options.surface_only = false;
        } else {
            state.surface_render_mode = SurfaceRenderMode::ForceSurface;
            state.mesh_options.surface_only = true;
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Переключить: «Только верх» <-> «Пещеры: ВКЛ» (полная подземная геометрия без авто-обрезки)");
    }
    next_filter_col();
    const bool hide_fluids = !state.mesh_options.include_fluids;
    if (draw_icon_button(UiIcon::DrainWater, "Скрыть воду", colors, hide_fluids, ImVec2(col2_w, 28.0f))) {
        state.mesh_options.include_fluids = !state.mesh_options.include_fluids;
    }

    if (draw_icon_button(UiIcon::LeafOff, "Без растений", colors, state.mesh_options.hide_plants, ImVec2(col1_w, 28.0f))) {
        state.mesh_options.hide_plants = !state.mesh_options.hide_plants;
    }
    if (ImGui::BeginPopupContextItem("##CtxHidePlants")) {
        ImGui::Checkbox("Скрывать растения/цветы/листву", &state.mesh_options.hide_plants);
        ImGui::Checkbox("Сплошная листва (быстрее)", &state.mesh_options.solid_leaves);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Скрыть траву, цветы, листву и кусты\nПКМ — доп. параметры");
    }
    next_filter_col();
    if (draw_icon_button(UiIcon::FilterFunnel, "X-Ray (руды)", colors, state.mesh_options.hide_stone_and_deepslate, ImVec2(col2_w, 28.0f))) {
        state.mesh_options.hide_stone_and_deepslate = !state.mesh_options.hide_stone_and_deepslate;
    }
    if (ImGui::BeginPopupContextItem("##CtxXRay")) {
        ImGui::Checkbox("Скрыть камень и сланец", &state.mesh_options.hide_stone_and_deepslate);
        ImGui::Checkbox("Скрыть пещеры", &state.mesh_options.cull_caves);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Скрыть камень, глубинный сланец, гранит, андезит и диорит\nПКМ — доп. параметры");
    }

    if (draw_icon_button(UiIcon::Stop, "Барьеры", colors, state.mesh_options.show_barrier_blocks, ImVec2(col1_w, 26.0f))) {
        state.mesh_options.show_barrier_blocks = !state.mesh_options.show_barrier_blocks;
        state.settings.show_barrier_blocks = state.mesh_options.show_barrier_blocks;
    }
    if (ImGui::BeginPopupContextItem("##CtxBarriers")) {
        if (ImGui::Checkbox("Показывать minecraft:barrier", &state.mesh_options.show_barrier_blocks)) {
            state.settings.show_barrier_blocks = state.mesh_options.show_barrier_blocks;
        }
        if (ImGui::Checkbox("Показывать отсутствующие блоки", &state.mesh_options.emit_missing_cubes)) {
            state.mesh_options.missing_block_mode = state.mesh_options.emit_missing_cubes
                ? mmep::mesher::MissingBlockMode::Include
                : mmep::mesher::MissingBlockMode::Exclude;
        }
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Отображать блоки барьеров (minecraft:barrier) красным знаком запрета\nПКМ — доп. параметры");
    }
    next_filter_col();
    if (draw_icon_button(UiIcon::Cube3D, "Дальний LOD", colors, state.settings.enable_distant_lod, ImVec2(col2_w, 26.0f))) {
        state.settings.enable_distant_lod = !state.settings.enable_distant_lod;
    }
    if (ImGui::BeginPopupContextItem("##CtxDistantLod")) {
        ImGui::Checkbox("Включить дальний 4×4 LOD", &state.settings.enable_distant_lod);
        ImGui::Checkbox("Только поверхность", &state.mesh_options.surface_only);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Оптимизация дальних чанков (4×4 супер-чанки LOD)\nПКМ — доп. параметры");
    }

    if (draw_icon_button(UiIcon::Check, "Сущности", colors, state.mesh_options.include_entities, ImVec2(col1_w, 26.0f))) {
        state.mesh_options.include_entities = !state.mesh_options.include_entities;
    }
    if (ImGui::BeginPopupContextItem("##CtxEntities")) {
        ImGui::Checkbox("Включать 3D-сущности (картины, рамки, лодки, кристаллы, шалкеры)", &state.mesh_options.include_entities);
        ImGui::BeginDisabled(!state.mesh_options.include_entities);
        ImGui::Checkbox("Показывать маркеры мобов (упрощённые)", &state.mesh_options.include_generic_mob_markers);
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Отображать сущности мира: картины, рамки, лодки, стойки, вагонетки, кристаллы\nПКМ — доп. параметры (включая маркеры мобов)");
    }
    next_filter_col();
    if (draw_icon_button(UiIcon::LeafOff, "Сплош. листва", colors, state.mesh_options.solid_leaves, ImVec2(col2_w, 26.0f))) {
        state.mesh_options.solid_leaves = !state.mesh_options.solid_leaves;
    }
    if (ImGui::BeginPopupContextItem("##CtxSolidLeaves")) {
        ImGui::Checkbox("Сплошная листва с отсечением граней", &state.mesh_options.solid_leaves);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Непрозрачная листва с отсечением внутренних граней\nПКМ — доп. параметры");
    }

    if (filter_surface_on) {
        ImGui::Spacing();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##SurfMargin", &state.mesh_options.surface_margin_below, 2, 256, "Глубина обрывов: %d бл.");
        state.mesh_options.surface_margin_below = std::clamp(state.mesh_options.surface_margin_below, 2, 384);
    }

    // Пользовательский горизонтальный срез по высоте Y (работает во всех измерениях: Незер, Обычный, Энд)
    ImGui::Spacing();
    if (ImGui::Checkbox("Срез по высоте (Макс. Y)", &state.mesh_options.custom_y_cut_enabled)) {
        if (state.mesh_options.custom_y_cut_enabled) {
            const bool is_nether = (state.session != nullptr && state.session->dimension().id == "minecraft:the_nether");
            state.mesh_options.custom_y_cut_max = is_nether
                ? 126
                : std::clamp(state.mesh_options.custom_y_cut_max, state.world_bounds_min_y, state.world_bounds_max_y);
        }
    }
    if (state.mesh_options.custom_y_cut_enabled) {
        const int y_lo = std::min(state.world_bounds_min_y, -64);
        const int y_hi = std::max(state.world_bounds_max_y, 320);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##CustomYCutMax", &state.mesh_options.custom_y_cut_max, y_lo, y_hi, "Срез выше Y = %d");
        if (state.session != nullptr && state.session->dimension().id == "minecraft:the_nether") {
            if (ImGui::SmallButton("Под бедроком (126)")) {
                state.mesh_options.custom_y_cut_max = 126;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("С крышей (255)")) {
                state.mesh_options.custom_y_cut_max = 255;
            }
        }
    }

    // 2. Показать только совпадающие (с быстрыми тегами-примерами)
    ImGui::Spacing();
    ImGui::SeparatorText("Показать ТОЛЬКО блоки по фильтру");
    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##OnlyBlockSubstr", state.mesh_options.only_block_substring);
    if (state.mesh_options.only_block_substring.empty() && !ImGui::IsItemActive()) {
        const ImVec2 min_r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(min_r.x + 8.0f, min_r.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Напр.: ore, chest, glass, oak_ (пусто = все)");
    }
    if (ImGui::SmallButton("Руды (ore)")) {
        state.mesh_options.only_block_substring = "ore";
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Сундуки")) {
        state.mesh_options.only_block_substring = "chest";
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Стекло")) {
        state.mesh_options.only_block_substring = "glass";
    }
    if (!state.mesh_options.only_block_substring.empty()) {
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("×##ClearSub")) {
            state.mesh_options.only_block_substring.clear();
        }
    }

    // 3. Визуальный GUI-выбор блоков для скрытия / изоляции (категории + поиск + чипы)
    ImGui::Spacing();
    ImGui::SeparatorText("Визуальный выбор блоков");

    // Активные скрытые блоки — компактные чипы с удалением по клику (ограниченная высота, чтобы не выталкивать кнопки ниже!)
    if (!state.mesh_options.excluded_block_ids.empty()) {
        ImGui::TextDisabled("Скрыто блоков (%zu):", state.mesh_options.excluded_block_ids.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Сбросить скрытые")) {
            state.mesh_options.excluded_block_ids.clear();
        }
        std::string to_remove;
        const float chips_h = std::min(
            58.0f,
            std::max(28.0f, static_cast<float>(state.mesh_options.excluded_block_ids.size()) * 21.0f + 10.0f));
        if (ImGui::BeginChild("##ExcludedChipsBox", ImVec2(0.0f, chips_h), ImGuiChildFlags_Borders)) {
            for (const auto& bid : state.mesh_options.excluded_block_ids) {
                ImGui::PushID(bid.c_str());
                if (ImGui::SmallButton("×")) {
                    to_remove = bid;
                }
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::TextColored(colors.status_warn, "%s", friendly_block_name(bid).c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", bid.c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        if (!to_remove.empty()) {
            state.mesh_options.excluded_block_ids.erase(to_remove);
        }
        ImGui::Spacing();
    }

    // Категория + область (Все / В карте / Модовые / Без мода) + поиск
    {
        const float scope_w = std::max(44.0f, (ImGui::GetContentRegionAvail().x - 9.0f) * 0.25f);
        static constexpr const char* kScopeLabels[4] = {"Все", "В карте", "Моды", "Без мода"};
        for (int si = 0; si < 4; ++si) {
            if (si > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool act = (state.filter_picker_scope == si);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char slbl[48];
            std::snprintf(slbl, sizeof(slbl), "%s##FiltScope_%d", kScopeLabels[si], si);
            if (ImGui::Button(slbl, ImVec2(scope_w, 21.0f))) {
                state.filter_picker_scope = si;
            }
            if (act) ImGui::PopStyleColor(3);
        }
    }
    if (ImGui::Checkbox("Показывать кубы блоков без мода (LOD-прокси)", &state.mesh_options.emit_missing_cubes)) {
        state.mesh_options.missing_block_mode = state.mesh_options.emit_missing_cubes
            ? mmep::mesher::MissingBlockMode::Include
            : mmep::mesher::MissingBlockMode::Exclude;
        if (state.session != nullptr && state.viewport_mode != ViewportMode::Map2D && !non_stream_busy) {
            state.start_viewport_mesh_around_camera(false);
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Если снять галочку, все блоки неустановленных модов будут скрыты (не мешают обзору и экспорту).");
    }
    if (state.mesh_options.emit_missing_cubes) {
        if (ImGui::Checkbox("Подсветить неизвестные блоки (яркая маджента)##FiltHlMissing", &state.mesh_options.highlight_missing_blocks)) {
            if (state.session != nullptr && state.viewport_mode != ViewportMode::Map2D && !non_stream_busy) {
                state.start_viewport_mesh_around_camera(false);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Выделяет блоки без загруженной модели ярким светящимся пурпурным цветом для быстрой проверки карты.");
        }
    }
    if (ImGui::Checkbox("Display Entities (block_display / item_display)##FiltDispEnt", &state.mesh_options.include_display_entities)) {
        if (state.session != nullptr && state.viewport_mode != ViewportMode::Map2D && !non_stream_busy) {
            state.start_viewport_mesh_around_camera(false);
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Отображать 3D-декорации и модели, построенные через ванильные сущности block_display / item_display.");
    }

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##FiltCatCombo", block_category_label(state.filter_picker_category).data())) {
        for (int ci = 0; ci < static_cast<int>(BlockCategory::Count); ++ci) {
            const auto cat = static_cast<BlockCategory>(ci);
            const bool sel = (state.filter_picker_category == cat);
            if (ImGui::Selectable(block_category_label(cat).data(), sel)) {
                state.filter_picker_category = cat;
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-1.0f);
    input_text_string("##FiltPickerQuery", state.filter_picker_query);
    if (state.filter_picker_query.empty() && !ImGui::IsItemActive()) {
        const ImVec2 min_r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(min_r.x + 8.0f, min_r.y + 4.0f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            "Поиск блока (напр. трава, stone, сундук, create:)...");
    }

    // Кешируем список кандидатов блоков, чтобы не перестраивать std::set<std::string> каждый кадр (60-180 FPS)
    struct FilterPickerCache {
        int scope = -1;
        std::uint64_t vfs_gen = 0;
        std::uint64_t doc_id = 0;
        const void* session_ptr = nullptr;
        std::size_t interner_size = 0;
        std::size_t missing_count_size = 0;
        std::uint64_t missing_hash = 0;
        std::map<std::string, std::size_t> missing_counts;
        std::vector<std::string> blocks;
    };
    static FilterPickerCache s_picker_cache;

    std::size_t missing_size = 0;
    std::uint64_t missing_hash = 14695981039346656037ULL;
    {
        std::lock_guard lock(state.job.mutex);
        if (state.job.has_mesh_stats) {
            missing_size = state.job.last_mesh_stats.missing_block_counts.size();
            for (const auto& [mid, cnt] : state.job.last_mesh_stats.missing_block_counts) {
                for (unsigned char ch : mid) {
                    missing_hash ^= static_cast<std::uint64_t>(ch);
                    missing_hash *= 1099511628211ULL;
                }
                missing_hash ^= static_cast<std::uint64_t>(cnt) + 0x9E3779B97F4A7C15ULL;
                missing_hash *= 1099511628211ULL;
            }
        }
    }
    const std::uint64_t cur_doc_id =
        (state.active_doc_idx >= 0 &&
         state.active_doc_idx < static_cast<int>(state.open_docs.size()) &&
         state.open_docs[static_cast<std::size_t>(state.active_doc_idx)] != nullptr)
            ? state.open_docs[static_cast<std::size_t>(state.active_doc_idx)]->id
            : 0ULL;
    const void* cur_session_ptr = static_cast<const void*>(state.session.get());
    const std::size_t cur_interner_size =
        (state.session != nullptr) ? state.session->block_interner().size() : 0;

    if (s_picker_cache.scope != state.filter_picker_scope ||
        s_picker_cache.vfs_gen != state.vfs_generation ||
        s_picker_cache.doc_id != cur_doc_id ||
        s_picker_cache.session_ptr != cur_session_ptr ||
        s_picker_cache.interner_size != cur_interner_size ||
        s_picker_cache.missing_count_size != missing_size ||
        s_picker_cache.missing_hash != missing_hash) {
        std::map<std::string, std::size_t> fresh_missing_counts;
        {
            std::lock_guard lock(state.job.mutex);
            if (state.job.has_mesh_stats) {
                fresh_missing_counts = state.job.last_mesh_stats.missing_block_counts;
            }
        }
        std::vector<std::string> rebuilt;
        if (state.filter_picker_scope == 0) {
            rebuilt = state.vfs_block_ids;
            if (!fresh_missing_counts.empty()) {
                std::set<std::string> existing(rebuilt.begin(), rebuilt.end());
                for (const auto& [mid, cnt] : fresh_missing_counts) {
                    (void)cnt;
                    if (existing.insert(mid).second) rebuilt.push_back(mid);
                }
            }
        } else if (state.filter_picker_scope == 1) {
            std::set<std::string> uniq;
            if (state.session != nullptr) {
                const auto& bi = state.session->block_interner();
                const std::size_t n = bi.size();
                for (std::size_t i = 0; i < n; ++i) {
                    const auto& st = bi.get(static_cast<mmep::world::RuntimeStateId>(i));
                    if (!st.is_air() && !st.id.empty()) uniq.insert(st.id);
                }
            }
            rebuilt.assign(uniq.begin(), uniq.end());
        } else if (state.filter_picker_scope == 2) {
            std::set<std::string> uniq;
            if (state.session != nullptr) {
                const auto& bi = state.session->block_interner();
                const std::size_t n = bi.size();
                for (std::size_t i = 0; i < n; ++i) {
                    const auto& st = bi.get(static_cast<mmep::world::RuntimeStateId>(i));
                    if (!st.is_air() && !st.id.empty() && !st.id.starts_with("minecraft:")) {
                        uniq.insert(st.id);
                    }
                }
            }
            for (const auto& vid : state.vfs_block_ids) {
                if (!vid.starts_with("minecraft:")) uniq.insert(vid);
            }
            for (const auto& [mid, cnt] : fresh_missing_counts) {
                (void)cnt;
                if (!mid.starts_with("minecraft:")) uniq.insert(mid);
            }
            rebuilt.assign(uniq.begin(), uniq.end());
        } else {
            rebuilt.reserve(fresh_missing_counts.size());
            for (const auto& [mid, cnt] : fresh_missing_counts) {
                (void)cnt;
                rebuilt.push_back(mid);
            }
        }
        s_picker_cache.scope = state.filter_picker_scope;
        s_picker_cache.vfs_gen = state.vfs_generation;
        s_picker_cache.doc_id = cur_doc_id;
        s_picker_cache.session_ptr = cur_session_ptr;
        s_picker_cache.interner_size = cur_interner_size;
        s_picker_cache.missing_count_size = missing_size;
        s_picker_cache.missing_hash = missing_hash;
        s_picker_cache.missing_counts = std::move(fresh_missing_counts);
        s_picker_cache.blocks = std::move(rebuilt);
    }
    const auto& missing_counts_copy = s_picker_cache.missing_counts;
    const auto& candidate_blocks = s_picker_cache.blocks;

    // Оставляем гарантированное место снизу (70 px) для кнопок «Применить фильтр к 3D» и «Сбросить все фильтры»,
    // чтобы появление блока скрытых чипов НИКОГДА не выталкивало кнопки за край панели!
    const float picker_h = std::clamp(ImGui::GetContentRegionAvail().y - 70.0f, 84.0f, 220.0f);
    if (ImGui::BeginChild("##VisualFilterBlockPicker", ImVec2(0.0f, picker_h), ImGuiChildFlags_Borders)) {
        std::size_t shown = 0;
        const float only_btn_w = 56.0f;
        for (const auto& bid : candidate_blocks) {
            if (state.filter_picker_scope == 0 &&
                state.filter_picker_category != BlockCategory::All &&
                classify_block_category(bid) != state.filter_picker_category) {
                continue;
            }
            const std::string ru_name = friendly_block_name(bid);
            if (!state.filter_picker_query.empty() &&
                !contains_case_insensitive(bid, state.filter_picker_query) &&
                !contains_case_insensitive(ru_name, state.filter_picker_query)) {
                continue;
            }
            ImGui::PushID(bid.c_str());
            const bool is_hidden = state.mesh_options.excluded_block_ids.contains(bid);
            bool hide_chk = is_hidden;
            if (ImGui::Checkbox("##HideBlkChk", &hide_chk)) {
                if (hide_chk) state.mesh_options.excluded_block_ids.insert(bid);
                else state.mesh_options.excluded_block_ids.erase(bid);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(is_hidden ? "Блок скрыт — нажмите, чтобы вернуть" : "Скрыть этот блок в 3D и экспорте");
            }
            ImGui::SameLine(0.0f, 5.0f);
            if (const ImTextureID bicon = state.get_block_icon_ui(bid); bicon != 0) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
                if (pio.DrawCallback_SetSamplerNearest != nullptr) {
                    dl->AddCallback(pio.DrawCallback_SetSamplerNearest, nullptr);
                }
                ImGui::Image(bicon, ImVec2(16.0f, 16.0f));
                if (pio.DrawCallback_SetSamplerLinear != nullptr) {
                    dl->AddCallback(pio.DrawCallback_SetSamplerLinear, nullptr);
                }
                ImGui::SameLine(0.0f, 5.0f);
            }
            const float btn_x = std::max(ImGui::GetCursorPosX() + 40.0f, ImGui::GetWindowContentRegionMax().x - only_btn_w);
            const ImVec2 clip_min = ImGui::GetCursorScreenPos();
            const ImVec2 clip_max(
                ImGui::GetWindowPos().x + btn_x - 4.0f,
                clip_min.y + ImGui::GetFrameHeight());
            ImGui::GetWindowDrawList()->PushClipRect(clip_min, clip_max, true);
            const auto miss_it = missing_counts_copy.find(bid);
            if (is_hidden) {
                ImGui::TextDisabled("%s", ru_name.c_str());
            } else if (miss_it != missing_counts_copy.end()) {
                ImGui::TextColored(colors.status_warn, "%s (%zu)", ru_name.c_str(), miss_it->second);
            } else {
                ImGui::TextUnformatted(ru_name.c_str());
            }
            ImGui::GetWindowDrawList()->PopClipRect();
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", bid.c_str());
            }
            ImGui::SameLine();
            ImGui::SetCursorPosX(btn_x);
            if (ImGui::SmallButton("Только")) {
                std::string short_id = bid;
                if (short_id.starts_with("minecraft:")) short_id.erase(0, 10);
                state.mesh_options.only_block_substring = std::move(short_id);
            }
            ImGui::PopID();
            if (++shown >= 200) {
                ImGui::TextDisabled("...уточните поиск (показаны первые 200)");
                break;
            }
        }
        if (shown == 0) {
            ImGui::TextDisabled(
                state.filter_picker_scope == 3
                    ? "Нет блоков без модели в загруженной 3D-сцене."
                    : "Нет блоков по выбранной категории/поиску.");
        }
    }
    ImGui::EndChild();

    ImGui::Spacing();
    const bool can_apply = (state.session != nullptr && !non_stream_busy);
    ImGui::BeginDisabled(!can_apply);
    if (draw_icon_button(UiIcon::Check, "Применить фильтр к 3D", colors, true, ImVec2(-1.0f, 28.0f))) {
        if (state.viewport_mode == ViewportMode::Map2D) {
            state.set_viewport_mode(ViewportMode::Perspective3D);
        }
        state.start_viewport_mesh_around_camera(false);
    }
    ImGui::EndDisabled();

    if (draw_icon_button(UiIcon::Refresh, "Сбросить все фильтры", colors, false, ImVec2(-1.0f, 26.0f))) {
        state.mesh_options.surface_only = false;
        state.surface_render_mode = SurfaceRenderMode::Auto;
        state.mesh_options.include_fluids = true;
        state.mesh_options.show_barrier_blocks = true;
        state.mesh_options.hide_plants = false;
        state.mesh_options.hide_stone_and_deepslate = false;
        state.mesh_options.highlight_missing_blocks = false;
        state.mesh_options.emit_missing_cubes = true;
        state.mesh_options.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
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

    if (draw_icon_button(UiIcon::ExportOut, "Открыть Студию экспорта (тайлы, оценка, превью)...", colors, true, ImVec2(-1.0f, 32.0f))) {
        state.set_studio_workspace(StudioWorkspace::Export);
    }
    ImGui::Spacing();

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
    if (state.export_format != ExportFormat::SchemV2) {
        ImGui::SeparatorText("Ресурспаки в экспорте (приоритет сверху вниз)");

        const bool show_global_rps = (state.session == nullptr || !state.session_isolate_global_assets);
        const std::size_t total_rps = state.local_resource_packs.size() +
            (show_global_rps ? state.asset_profile.resource_packs.size() : 0ULL);
        const float rp_box_h = std::clamp(
            static_cast<float>(total_rps + 1) * 24.0f + 10.0f,
            48.0f,
            122.0f);
        int mv_lrp_idx = -1, mv_lrp_delta = 0;
        int mv_grp_idx = -1, mv_grp_delta = 0;
        if (ImGui::BeginChild("##ExportTexStackList", ImVec2(0.0f, rp_box_h), ImGuiChildFlags_Borders)) {
            for (std::size_t i = 0; i < state.local_resource_packs.size(); ++i) {
                const auto& lrp = state.local_resource_packs[i];
                ImGui::PushID(static_cast<int>(i + 4000));
                bool en = lrp.enabled;
                if (ImGui::Checkbox("##en", &en)) {
                    state.set_local_resource_pack_enabled(i, en);
                }
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::BeginDisabled(i == 0);
                if (ImGui::SmallButton("^")) { mv_lrp_idx = static_cast<int>(i); mv_lrp_delta = -1; }
                ImGui::EndDisabled();
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::BeginDisabled(i + 1 >= state.local_resource_packs.size());
                if (ImGui::SmallButton("v")) { mv_lrp_idx = static_cast<int>(i); mv_lrp_delta = +1; }
                ImGui::EndDisabled();
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::TextColored(
                    en ? colors.accent_hover : colors.text_muted,
                    "[Карта] %s", lrp.display_name.c_str());
                ImGui::PopID();
            }
            if (show_global_rps) {
                for (std::size_t i = 0; i < state.asset_profile.resource_packs.size(); ++i) {
                    const auto& rp = state.asset_profile.resource_packs[i];
                    ImGui::PushID(static_cast<int>(i + 5000));
                    bool en = rp.enabled;
                    if (ImGui::Checkbox("##en", &en)) {
                        state.set_resource_pack_enabled(i, en);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    ImGui::BeginDisabled(i == 0);
                    if (ImGui::SmallButton("^")) { mv_grp_idx = static_cast<int>(i); mv_grp_delta = -1; }
                    ImGui::EndDisabled();
                    ImGui::SameLine(0.0f, 2.0f);
                    ImGui::BeginDisabled(i + 1 >= state.asset_profile.resource_packs.size());
                    if (ImGui::SmallButton("v")) { mv_grp_idx = static_cast<int>(i); mv_grp_delta = +1; }
                    ImGui::EndDisabled();
                    ImGui::SameLine(0.0f, 5.0f);
                    if (!en) {
                        ImGui::TextDisabled("%s", rp.display_name.c_str());
                    } else {
                        ImGui::TextUnformatted(rp.display_name.c_str());
                    }
                    ImGui::PopID();
                }
            }
            if (total_rps == 0) {
                ImGui::TextDisabled(show_global_rps
                    ? "Ресурспаки не подключены (база из client.jar)."
                    : "Изоляция карты активна: локальных ресурспаков нет.");
            }
        }
        ImGui::EndChild();
        if (mv_lrp_idx >= 0) {
            state.move_local_resource_pack(static_cast<std::size_t>(mv_lrp_idx), mv_lrp_delta);
        }
        if (mv_grp_idx >= 0) {
            state.move_resource_pack(static_cast<std::size_t>(mv_grp_idx), mv_grp_delta);
        }

        if (draw_icon_small_button(UiIcon::Plus, "+ Пак (общий)", colors)) {
            open_native_dialog(window, state, DialogAction::AddResourcePackFile);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (draw_icon_small_button(UiIcon::ResourcePack, "Ресурсы...", colors)) {
            state.mods_manager_tab = 2;
            state.set_studio_workspace(StudioWorkspace::Resources);
        }
        ImGui::Spacing();
    }

    ImGui::SeparatorText("Область экспорта");
    draw_selection_bounds_editor(state);

    if (state.export_format != ExportFormat::SchemV2) {
        ImGui::Spacing();
        ImGui::SeparatorText("Параметры мешера");
        ImGui::Checkbox("Отсекать скрытые грани", &state.mesh_options.face_culling);
        ImGui::Checkbox("Скрывать закрытые пещеры", &state.mesh_options.cull_caves);
        ImGui::Checkbox("Упростить листву (Solid Leaves)", &state.mesh_options.solid_leaves);
        ImGui::Checkbox("Включать сущности (картины/лодки/рамки)", &state.mesh_options.include_entities);
        ImGui::Checkbox("Центрировать XZ в (0, 0, 0)", &state.mesh_options.center_xz_origin);
        ImGui::Checkbox("Включать жидкости (вода/лава)", &state.mesh_options.include_fluids);
        if (ImGui::Checkbox("Прокси-кубы для неизвестных", &state.mesh_options.emit_missing_cubes)) {
            state.mesh_options.missing_block_mode = state.mesh_options.emit_missing_cubes
                ? mmep::mesher::MissingBlockMode::Include
                : mmep::mesher::MissingBlockMode::Exclude;
            state.mark_session_modified();
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##BiomeBlend", &state.mesh_options.biome_blend_radius, 0, 4, "Сглаживание биомов: %d");
    }

    ImGui::Spacing();
    if (state.export_format == ExportFormat::Glb) {
        ImGui::SeparatorText("Параметры glTF Binary (.glb)");
        static constexpr const char* kSplitLbls[] = {"Монолитный", "По материалам", "По типам блоков"};
        static constexpr const char* kTexLbls[] = {"Атлас", "Отдельные PNG", "Сплошные цвета"};
        int sm = static_cast<int>(state.glb_options.split_mode);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("Разбиение##GlbSplit", &sm, kSplitLbls, 3)) {
            state.glb_options.split_mode = static_cast<mmep::exporter::GeometrySplitMode>(sm);
            state.mark_session_modified();
        }
        int tm = static_cast<int>(state.glb_options.texture_mode);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("Текстуры##GlbTex", &tm, kTexLbls, 3)) {
            state.glb_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(tm);
            state.mark_session_modified();
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragFloat("##GlbScale", &state.glb_options.scale, 0.05f, 0.01f, 100.0f, "Масштаб: %.2f м/бл", ImGuiSliderFlags_AlwaysClamp)) {
            state.mark_session_modified();
        }
        if (ImGui::Checkbox("Ось Z-Up##GlbZup", &state.glb_options.up_axis_z)) {
            state.mark_session_modified();
        }
        ImGui::SameLine(0.0f, 8.0f);
        static constexpr const char* kRots[] = {"0°", "90°", "180°", "270°"};
        ImGui::SetNextItemWidth(76.0f);
        if (ImGui::Combo("Пов. Y##GlbRot", &state.glb_options.rotate_y_turns, kRots, 4)) {
            state.mark_session_modified();
        }
        if (state.glb_options.texture_mode == mmep::exporter::TextureExportMode::Atlas) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##GlbGutter", &state.glb_options.atlas_gutter_px, 0, 8, "Отступ атласа: %d px")) {
                state.mark_session_modified();
            }
        }
        if (state.glb_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors) {
            if (ImGui::Checkbox("Встроить текстуры в .glb", &state.glb_options.embed_textures)) {
                state.mark_session_modified();
            }
        }
        if (ImGui::Checkbox("Двусторонние прозрачные", &state.glb_options.double_sided_transparent)) {
            state.mark_session_modified();
        }
        if (state.glb_options.embed_textures &&
            state.glb_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors) {
            ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
            ImGui::TextWrapped(
                "Примечание: встроенные текстуры из client.jar/модов. "
                "Не распространяйте и не продавайте .glb с чужими текстурами без разрешения правообладателей.");
            ImGui::PopStyleColor();
        }
    } else if (state.export_format == ExportFormat::Obj) {
        ImGui::SeparatorText("Параметры Wavefront OBJ (.obj)");
        static constexpr const char* kSplitLbls[] = {"Монолитный", "По материалам", "По типам блоков"};
        static constexpr const char* kTexLbls[] = {"Атлас", "Отдельные PNG", "Сплошные цвета"};
        int sm = static_cast<int>(state.obj_options.split_mode);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("Разбиение##ObjSplit", &sm, kSplitLbls, 3)) {
            state.obj_options.split_mode = static_cast<mmep::exporter::GeometrySplitMode>(sm);
            state.obj_options.split_groups_by_material =
                (state.obj_options.split_mode == mmep::exporter::GeometrySplitMode::SplitByMaterial);
            state.mark_session_modified();
        }
        int tm = static_cast<int>(state.obj_options.texture_mode);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("Текстуры##ObjTex", &tm, kTexLbls, 3)) {
            state.obj_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(tm);
            state.obj_options.export_textures =
                (state.obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
            state.mark_session_modified();
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragFloat("##ObjScale", &state.obj_options.scale, 0.05f, 0.01f, 100.0f, "Масштаб: %.2f м/бл", ImGuiSliderFlags_AlwaysClamp)) {
            state.mark_session_modified();
        }
        if (ImGui::Checkbox("Ось Z-Up##ObjZup", &state.obj_options.up_axis_z)) {
            state.mark_session_modified();
        }
        ImGui::SameLine(0.0f, 8.0f);
        static constexpr const char* kRots[] = {"0°", "90°", "180°", "270°"};
        ImGui::SetNextItemWidth(76.0f);
        if (ImGui::Combo("Пов. Y##ObjRot", &state.obj_options.rotate_y_turns, kRots, 4)) {
            state.mark_session_modified();
        }
        if (state.obj_options.texture_mode == mmep::exporter::TextureExportMode::Atlas) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##ObjGutter", &state.obj_options.atlas_gutter_px, 0, 8, "Отступ атласа: %d px")) {
                state.mark_session_modified();
            }
        }
        if (state.obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors) {
            if (ImGui::Checkbox("Перевернуть V (UV)", &state.obj_options.flip_v)) {
                state.mark_session_modified();
            }
        }
    } else {
        ImGui::SeparatorText("Sponge Schematic v2 (.schem)");
        ImGui::Checkbox("Только ванильные блоки", &state.schem_options.vanilla_only);
        ImGui::Checkbox("Включать BlockEntities", &state.schem_options.include_block_entities);
        ImGui::SetNextItemWidth(-1.0f);
        input_text_string("##SchemName", state.schem_options.schematic_name);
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
    ImGui::SeparatorText("HD-скриншот (.png)");
    {
        struct ResPreset {
            const char* label;
            std::uint32_t w;
            std::uint32_t h;
        };
        static constexpr ResPreset kResPresets[] = {
            {"1920x1080 (Full HD 16:9)", 1920U, 1080U},
            {"2560x1440 (2K QHD 16:9)",  2560U, 1440U},
            {"3840x2160 (4K UHD 16:9)",  3840U, 2160U},
            {"4096x4096 (4K Квадрат 1:1)", 4096U, 4096U},
            {"7680x4320 (8K UHD 16:9)",  7680U, 4320U},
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

        static constexpr const char* kHdCamLabels[] = {
            "2.5D Indev (авто-кадр)",
            "Текущий ракурс камеры",
            "Вид сверху (Орто, авто-кадр)",
        };
        const int hd_cam_idx = std::clamp(static_cast<int>(state.hd_screenshot.camera_mode), 0, 2);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##HdCamCombo", kHdCamLabels[hd_cam_idx])) {
            for (int ci = 0; ci < 3; ++ci) {
                const bool sel = (hd_cam_idx == ci);
                if (ImGui::Selectable(kHdCamLabels[ci], sel)) {
                    state.hd_screenshot.camera_mode = static_cast<HdScreenshotCameraMode>(ci);
                    state.mark_session_modified();
                }
                if (sel) ImGui::SetItemDefaultFocus();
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
        ImGui::Checkbox("Рамка кадра во вьюпорте (WYSIWYG)", &state.hd_screenshot.show_frame_overlay);
        ImGui::BeginDisabled(!can_run);
        if (draw_icon_button(UiIcon::FrameCrop, "Предпросмотр кадра (WYSIWYG)", colors, state.hd_screenshot.show_frame_overlay, ImVec2(-1.0f, 0.0f))) {
            state.preview_hd_screenshot_camera(renderer);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Показать точные границы итогового PNG (%ux%u) поверх 3D-вьюпорта",
                              state.hd_screenshot.width, state.hd_screenshot.height);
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

        if (stats_copy.non_air_blocks > 0) {
            const double resolved_cnt = (stats_copy.non_air_blocks > stats_copy.missing_model_blocks)
                ? static_cast<double>(stats_copy.non_air_blocks - stats_copy.missing_model_blocks)
                : 0.0;
            const float cov = static_cast<float>(std::clamp(
                resolved_cnt / static_cast<double>(stats_copy.non_air_blocks), 0.0, 1.0));
            char cov_lbl[64];
            std::snprintf(cov_lbl, sizeof(cov_lbl), "Покрытие моделей: %.1f%%", cov * 100.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  cov >= 0.98f ? colors.status_ok : (cov >= 0.85f ? colors.status_warn : colors.status_err));
            ImGui::ProgressBar(cov, ImVec2(-1.0f, 16.0f), cov_lbl);
            ImGui::PopStyleColor();
        }

        if (!stats_copy.missing_block_counts.empty() &&
            ImGui::TreeNode("Отсутствующие модели блоков")) {
            if (ImGui::SmallButton("Копировать список##CopyMissingBlocks")) {
                std::string clip;
                for (const auto& [bid, cnt] : stats_copy.missing_block_counts) {
                    clip += bid + ": " + std::to_string(cnt) + "\n";
                }
                SDL_SetClipboardText(clip.c_str());
                state.show_toast("Список отсутствующих блоков скопирован в буфер");
            }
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
            // Вкладка 1: СВОДКА МИРА, НАВИГАЦИЯ И ИСТОРИЯ (.mmep)
            // =================================================================
            if (ImGui::BeginTabItem("Мир", nullptr, tab_flags(0))) {
                if (state.session != nullptr) {
                    // Бейдж режима защиты мира + быстрое сохранение копии
                    const bool is_ro = state.session->is_read_only();
                    const bool is_safe = state.session->is_safe_copy_mode();
                    if (is_ro) {
                        ImGui::TextColored(colors.accent_hover, "[Только чтение — Read-Only]");
                    } else if (is_safe) {
                        ImGui::TextColored(colors.status_ok, "[Безопасная копия — оригинал защищён]");
                    } else {
                        ImGui::TextColored(colors.status_warn, "[Прямая запись в мир (.mmep.bak)]");
                    }

                    ImGui::BeginDisabled(non_stream_busy);
                    if (draw_icon_small_button(UiIcon::ShieldCopy, "Копия мира...", colors, true)) {
                        open_native_dialog(window, state, DialogAction::SaveWorldCopyFolder);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::Folder, "Папка мира", colors)) {
                        (void)open_path_in_os(state.current_world_dir, &state);
                    }
                    ImGui::EndDisabled();

                    // Полная сводка карты
                    ImGui::Spacing();
                    ImGui::SeparatorText("Сводка карты");
                    const auto& sum = state.world_summary;
                    if (ImGui::BeginTable(
                            "##LeftWorldSummary",
                            2,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("K", ImGuiTableColumnFlags_WidthFixed, 94.0f);
                        ImGui::TableSetupColumn("V", ImGuiTableColumnFlags_WidthStretch);

                        auto row = [&](const char* k, const std::string& v, bool mono = false) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextDisabled("%s", k);
                            ImGui::TableSetColumnIndex(1);
                            if (mono && state.fonts.mono != nullptr) {
                                ImGui::PushFont(state.fonts.mono);
                            }
                            ImGui::TextWrapped("%s", v.c_str());
                            if (mono && state.fonts.mono != nullptr) {
                                ImGui::PopFont();
                            }
                        };

                        row("Название", sum.level_name.empty()
                                            ? mmep::io::path_to_utf8(state.current_world_dir.filename())
                                            : sum.level_name);
                        row("Версия MC",
                            sum.mc_version_label + " (DV " + std::to_string(state.session->world_data_version()) + ")",
                            true);
                        {
                            char sz_buf[48];
                            const double mb = static_cast<double>(sum.disk_size_bytes) / (1024.0 * 1024.0);
                            std::snprintf(sz_buf, sizeof(sz_buf), "%.1f МиБ", mb);
                            row("Размер", sz_buf, true);
                        }
                        row("Регионы/чанки",
                            std::to_string(sum.region_file_count) + " рег. / " +
                                std::to_string(state.world_existing_chunks.size()) + " ч.",
                            true);
                        if (!sum.game_type_label.empty()) {
                            row("Режим игры", sum.game_type_label);
                        }
                        row("Измерения", std::to_string(state.dimensions.size()), true);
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

                    // Быстрая навигация: К спавну / Перейти к координатам X Z / Консоль
                    ImGui::Spacing();
                    if (ImGui::CollapsingHeader("Навигация и Телепорт", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 84.0f));
                        ImGui::InputInt2("##GotoXZ", state.ui_goto_xz);
                        ImGui::SameLine();
                        if (ImGui::Button("Перейти##GotoBtn", ImVec2(-1.0f, 0.0f))) {
                            state.execute_console_command(
                                "/tp " + std::to_string(state.ui_goto_xz[0]) + " " + std::to_string(state.ui_goto_xz[1]));
                        }
                        if (state.world_spawn.has_value()) {
                            if (draw_icon_small_button(UiIcon::Home, "К спавну", colors)) {
                                state.ui_goto_xz[0] = state.world_spawn->x;
                                state.ui_goto_xz[1] = state.world_spawn->z;
                                state.execute_console_command("/tp spawn");
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                        }
                        if (draw_icon_small_button(UiIcon::LogTerminal, "Консоль /tp", colors, state.show_command_bar)) {
                            state.show_command_bar = !state.show_command_bar;
                            if (state.show_command_bar) {
                                state.focus_command_bar_input = true;
                                if (state.command_bar_input.empty()) {
                                    state.command_bar_input = "/";
                                }
                            }
                        }
                    }

                    if (ImGui::CollapsingHeader("Рамка выделения (редактирование)")) {
                        draw_selection_bounds_editor(state);
                        if (draw_icon_small_button(UiIcon::Cube3D, "Загрузить выделение в 3D", colors)) {
                            if (state.viewport_mode == ViewportMode::Map2D) {
                                state.focus_camera_on_selection();
                                state.set_viewport_mode(ViewportMode::Perspective3D);
                            }
                            state.start_viewport_mesh_job();
                        }
                    }

                    // Границы мира (World Border) и проверка 3 уровней координатных лимитов Minecraft
                    if (ImGui::CollapsingHeader("Границы мира (World Border)")) {
                        auto& wb = state.world_border;
                        if (ImGui::Checkbox("Показывать границу в 2D и 3D##WbShow", &state.show_world_border_overlay)) {
                            state.map_2d_view.show_world_border = state.show_world_border_overlay;
                        }

                        double cx_d = wb.center_x;
                        double cz_d = wb.center_z;
                        double sz_d = wb.size;
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::InputDouble("Центр X##WbCx", &cx_d, 16.0, 256.0, "%.1f")) {
                            wb.center_x = std::clamp(
                                cx_d,
                                static_cast<double>(-mmep::world::kMinecraftWorldBorderDefaultHalf),
                                static_cast<double>(mmep::world::kMinecraftWorldBorderDefaultHalf));
                            state.world_border_modified = true;
                        }
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::InputDouble("Центр Z##WbCz", &cz_d, 16.0, 256.0, "%.1f")) {
                            wb.center_z = std::clamp(
                                cz_d,
                                static_cast<double>(-mmep::world::kMinecraftWorldBorderDefaultHalf),
                                static_cast<double>(mmep::world::kMinecraftWorldBorderDefaultHalf));
                            state.world_border_modified = true;
                        }
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::InputDouble("Размер (диаметр)##WbSz", &sz_d, 64.0, 1024.0, "%.1f")) {
                            wb.size = std::clamp(sz_d, 1.0, mmep::world::kMinecraftWorldBorderDefaultSize);
                            state.world_border_modified = true;
                        }

                        if (ImGui::SmallButton("512")) { wb.size = 512.0; state.world_border_modified = true; }
                        ImGui::SameLine(0.0f, 3.0f);
                        if (ImGui::SmallButton("4096")) { wb.size = 4096.0; state.world_border_modified = true; }
                        ImGui::SameLine(0.0f, 3.0f);
                        if (ImGui::SmallButton("10000")) { wb.size = 10000.0; state.world_border_modified = true; }
                        ImGui::SameLine(0.0f, 3.0f);
                        if (ImGui::SmallButton("Ванила ±30M")) {
                            wb.center_x = 0.0;
                            wb.center_z = 0.0;
                            wb.size = mmep::world::kMinecraftWorldBorderDefaultSize;
                            state.world_border_modified = true;
                        }

                        // Статус текущей позиции камеры по 3 координатным уровням MC
                        const double cur_x = (state.viewport_mode == ViewportMode::Map2D)
                            ? state.map_2d_view.center_x
                            : (state.camera.is_ortho() ? state.camera.iso_target().x : state.camera.position().x);
                        const double cur_z = (state.viewport_mode == ViewportMode::Map2D)
                            ? state.map_2d_view.center_z
                            : (state.camera.is_ortho() ? state.camera.iso_target().z : state.camera.position().z);
                        const auto tier = mmep::world::classify_coordinate_xz(
                            cur_x, cur_z, wb.center_x, wb.center_z, wb.size);
                        if (tier == mmep::world::CoordinateTier::InsideWorldBorder) {
                            ImGui::TextColored(colors.status_ok, "Камера: внутри World Border");
                        } else if (tier == mmep::world::CoordinateTier::OutsideBorderWithinBuild) {
                            ImGui::TextColored(colors.status_warn, "Камера: за World Border (до ±30M)");
                        } else if (tier == mmep::world::CoordinateTier::BeyondHardBuildLimit) {
                            ImGui::TextColored(colors.status_err, "Камера: за пределом строительства (±30M)");
                        } else {
                            ImGui::TextColored(colors.status_err, "Камера: за пределом BlockPos (±33.5M)");
                        }
                        ImGui::TextDisabled("Пределы MC: ±29.99M (граница) / ±30M / ±33.55M");

                        ImGui::BeginDisabled(state.session->is_read_only() || non_stream_busy);
                        if (draw_icon_small_button(UiIcon::Save, "Сохранить границу в level.dat", colors, state.world_border_modified)) {
                            state.apply_world_border_to_disk();
                        }
                        ImGui::EndDisabled();
                    }

                    // Закладки камеры для текущего мира (сохраняются в settings.json)
                    if (ImGui::CollapsingHeader("Закладки камеры###CamBookmarksHdr", ImGuiTreeNodeFlags_DefaultOpen)) {
                        const float save_w = 92.0f;
                        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - save_w - 6.0f));
                        input_text_string("##NewBookmarkName", state.ui_bookmark_name_draft);
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::Button("Сохранить##SaveBmBtn", ImVec2(save_w, 0.0f))) {
                            WorldAssetBinding b{};
                            if (const auto* ex = state.find_world_asset_binding(state.current_world_dir)) {
                                b = *ex;
                            } else {
                                b.world_path = mmep::io::path_to_utf8(state.current_world_dir);
                            }
                            if (b.camera_bookmarks.size() < 32) {
                                WorldCameraBookmark cm{};
                                const glm::dvec3 rp = state.camera.reference_origin();
                                cm.name = state.ui_bookmark_name_draft.empty()
                                    ? ("Точка " + std::to_string(b.camera_bookmarks.size() + 1))
                                    : state.ui_bookmark_name_draft;
                                cm.dimension_id = state.session->dimension().id;
                                if (state.viewport_mode == ViewportMode::Map2D) {
                                    cm.x = state.map_2d_view.center_x;
                                    cm.y = rp.y;
                                    cm.z = state.map_2d_view.center_z;
                                } else {
                                    cm.x = rp.x;
                                    cm.y = rp.y;
                                    cm.z = rp.z;
                                }
                                cm.yaw_deg = state.camera.yaw_deg();
                                cm.pitch_deg = state.camera.pitch_deg();
                                cm.viewport_mode = static_cast<int>(state.viewport_mode);
                                b.camera_bookmarks.push_back(std::move(cm));
                                state.upsert_world_asset_binding(state.current_world_dir, b);
                                state.save_settings();
                                state.ui_bookmark_name_draft.clear();
                                state.show_toast("Закладка камеры сохранена");
                            }
                        }
                        if (const auto* b = state.find_world_asset_binding(state.current_world_dir);
                            b != nullptr && !b->camera_bookmarks.empty()) {
                            int del_idx = -1;
                            for (std::size_t bi = 0; bi < b->camera_bookmarks.size(); ++bi) {
                                const auto& bm = b->camera_bookmarks[bi];
                                ImGui::PushID(static_cast<int>(bi + 9000));
                                if (ImGui::SmallButton("×")) {
                                    del_idx = static_cast<int>(bi);
                                }
                                ImGui::SameLine(0.0f, 5.0f);
                                if (ImGui::Selectable(bm.name.c_str(), false, ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f))) {
                                    const auto target_vp = static_cast<ViewportMode>(std::clamp(bm.viewport_mode, 0, 3));
                                    state.set_viewport_mode(target_vp);
                                    const glm::dvec3 cur_p = state.camera.reference_origin();
                                    state.camera.translate_world(glm::dvec3(bm.x - cur_p.x, bm.y - cur_p.y, bm.z - cur_p.z));
                                    state.camera.set_yaw_pitch_deg(bm.yaw_deg, bm.pitch_deg);
                                    state.map_2d_view.center_x = bm.x;
                                    state.map_2d_view.center_z = bm.z;
                                    if (bm.dimension_id != state.session->dimension().id) {
                                        state.show_toast("Закладка из измерения: " + bm.dimension_id);
                                    }
                                }
                                if (ImGui::IsItemHovered()) {
                                    ImGui::SetTooltip("X:%.0f Y:%.0f Z:%.0f (%s)", bm.x, bm.y, bm.z, bm.dimension_id.c_str());
                                }
                                ImGui::PopID();
                            }
                            if (del_idx >= 0) {
                                WorldAssetBinding copy = *b;
                                copy.camera_bookmarks.erase(copy.camera_bookmarks.begin() + del_idx);
                                state.upsert_world_asset_binding(state.current_world_dir, copy);
                                state.save_settings();
                            }
                        } else {
                            ImGui::TextDisabled("Пока нет сохранённых точек для этого мира.");
                        }
                    }

                    // Игроки одиночного и серверного мира (playerdata/*.dat + 26.1+ players/data/*.dat + level.dat/Data/Player)
                    char players_hdr[64];
                    std::snprintf(players_hdr, sizeof(players_hdr),
                                  "Игроки мира (%zu)###WorldPlayersHdr",
                                  state.world_players.size());
                    if (ImGui::CollapsingHeader(players_hdr,
                                                state.world_players.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
                        if (ImGui::Checkbox("Показывать головы в 2D/3D##ShowPlayersChk", &state.show_world_players)) {
                            state.map_2d_view.show_players = state.show_world_players;
                        }
                        ImGui::SameLine();
                        if (draw_icon_small_button(UiIcon::Refresh, "Обн.##RefPlayers", colors)) {
                            state.refresh_world_players();
                        }

                        // Кешируем счётчики и отфильтрованный список игроков (избегаем O(N) прохода 2000+ игроков каждый кадр)
                        struct PlayersUiCache {
                            std::uint64_t doc_id = 0;
                            const void* session_ptr = nullptr;
                            const void* data_ptr = nullptr;
                            std::size_t count = 0;
                            int account_filter = -1;
                            std::string query;
                            bool was_busy = false;
                            double last_refresh_time = -10.0;
                            std::size_t cnt_online = 0;
                            std::size_t cnt_offline = 0;
                            std::size_t cnt_bedrock = 0;
                            std::size_t unresolved_online_cnt = 0;
                            std::vector<std::size_t> visible_indices;
                        };
                        static PlayersUiCache s_pl_cache;

                        const bool pl_busy = state.is_player_lookup_running();
                        const double now_pl_t = ImGui::GetTime();
                        const std::uint64_t pl_doc_id =
                            (state.active_doc_idx >= 0 &&
                             state.active_doc_idx < static_cast<int>(state.open_docs.size()) &&
                             state.open_docs[static_cast<std::size_t>(state.active_doc_idx)] != nullptr)
                                ? state.open_docs[static_cast<std::size_t>(state.active_doc_idx)]->id
                                : 0ULL;
                        const void* pl_sess = static_cast<const void*>(state.session.get());
                        const void* pl_data = static_cast<const void*>(state.world_players.data());
                        const bool need_counts_rebuild =
                            (s_pl_cache.doc_id != pl_doc_id) ||
                            (s_pl_cache.session_ptr != pl_sess) ||
                            (s_pl_cache.data_ptr != pl_data) ||
                            (s_pl_cache.count != state.world_players.size()) ||
                            (s_pl_cache.was_busy != pl_busy) ||
                            (pl_busy && (now_pl_t - s_pl_cache.last_refresh_time) >= 0.5);
                        if (need_counts_rebuild) {
                            s_pl_cache.cnt_online = 0;
                            s_pl_cache.cnt_offline = 0;
                            s_pl_cache.cnt_bedrock = 0;
                            s_pl_cache.unresolved_online_cnt = 0;
                            for (const auto& p : state.world_players) {
                                if (p.is_bedrock_floodgate()) {
                                    ++s_pl_cache.cnt_bedrock;
                                } else if (p.is_offline_pirate()) {
                                    ++s_pl_cache.cnt_offline;
                                } else if (p.is_online_license()) {
                                    ++s_pl_cache.cnt_online;
                                    if (!p.name_resolved) {
                                        ++s_pl_cache.unresolved_online_cnt;
                                    }
                                }
                            }
                            s_pl_cache.account_filter = -1; // force visible_indices refresh below
                            s_pl_cache.doc_id = pl_doc_id;
                            s_pl_cache.session_ptr = pl_sess;
                            s_pl_cache.data_ptr = pl_data;
                            s_pl_cache.count = state.world_players.size();
                            s_pl_cache.was_busy = pl_busy;
                            s_pl_cache.last_refresh_time = now_pl_t;
                        }
                        const std::size_t cnt_online = s_pl_cache.cnt_online;
                        const std::size_t cnt_offline = s_pl_cache.cnt_offline;
                        const std::size_t cnt_bedrock = s_pl_cache.cnt_bedrock;
                        const std::size_t unresolved_online_cnt = s_pl_cache.unresolved_online_cnt;

                        if (pl_busy) {
                            std::string pl_stage;
                            {
                                std::lock_guard lock(state.player_lookup.mutex);
                                pl_stage = state.player_lookup.stage;
                            }
                            if (!pl_stage.empty()) {
                                ImGui::TextColored(colors.accent, "%s", pl_stage.c_str());
                            }
                        } else if (unresolved_online_cnt > 0) {
                            char mj_lbl[72];
                            std::snprintf(mj_lbl, sizeof(mj_lbl), "Найти ники Mojang (%zu)##ResolveMojang", unresolved_online_cnt);
                            if (draw_icon_small_button(UiIcon::DownloadCloud, mj_lbl, colors)) {
                                state.start_resolve_player_names_online();
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(
                                    "Запрос ников лицензионных аккаунтов через официальный Mojang API\n"
                                    "(PlayerDB используется только как запаска при сбое/лимите Mojang; кэш 14 дн.).\n"
                                    "Пиратские/offline и Bedrock аккаунты определяются только локально (usercache, scoreboard, Essentials, SkinsRestorer).");
                            }
                        }

                        if (state.world_players.empty()) {
                            ImGui::TextDisabled(pl_busy
                                ? "Сканирование файлов игроков..."
                                : "Игроки не найдены (нет Data/Player и playerdata/*.dat).");
                        } else {
                            // Понятные вкладки фильтрации: Все / Лицензия / Пиратка / Bedrock
                            {
                                char b_all[32], b_lic[32], b_pir[32], b_bed[32];
                                std::snprintf(b_all, sizeof(b_all), "Все (%zu)##PlF0", state.world_players.size());
                                std::snprintf(b_lic, sizeof(b_lic), "Лиц. (%zu)##PlF1", cnt_online);
                                std::snprintf(b_pir, sizeof(b_pir), "Пират. (%zu)##PlF2", cnt_offline);
                                std::snprintf(b_bed, sizeof(b_bed), "Bedrock (%zu)##PlF3", cnt_bedrock);
                                auto fpill = [&](const char* lbl, int id) {
                                    const bool act = (state.player_account_filter == id);
                                    if (act) {
                                        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                                    }
                                    if (ImGui::SmallButton(lbl)) {
                                        state.player_account_filter = id;
                                    }
                                    if (act) ImGui::PopStyleColor(2);
                                };
                                fpill(b_all, 0);
                                ImGui::SameLine(0.0f, 3.0f);
                                fpill(b_lic, 1);
                                ImGui::SameLine(0.0f, 3.0f);
                                fpill(b_pir, 2);
                                if (cnt_bedrock > 0) {
                                    ImGui::SameLine(0.0f, 3.0f);
                                    fpill(b_bed, 3);
                                }
                            }
                            if (state.world_players.size() > 8) {
                                ImGui::SetNextItemWidth(-1.0f);
                                input_text_string("##PlayerSearchInput", state.player_search_query);
                                if (state.player_search_query.empty() && !ImGui::IsItemActive()) {
                                    const ImVec2 mr = ImGui::GetItemRectMin();
                                    ImGui::GetWindowDrawList()->AddText(
                                        ImVec2(mr.x + 8.0f, mr.y + 3.0f),
                                        ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                                        "Поиск игрока по нику или UUID...");
                                }
                            }

                            if (s_pl_cache.account_filter != state.player_account_filter ||
                                s_pl_cache.query != state.player_search_query) {
                                s_pl_cache.visible_indices.clear();
                                s_pl_cache.visible_indices.reserve(state.world_players.size());
                                for (std::size_t pi = 0; pi < state.world_players.size(); ++pi) {
                                    const auto& p = state.world_players[pi];
                                    if (state.player_account_filter == 1 && !p.is_online_license()) continue;
                                    if (state.player_account_filter == 2 && !p.is_offline_pirate()) continue;
                                    if (state.player_account_filter == 3 && !p.is_bedrock_floodgate()) continue;
                                    if (!state.player_search_query.empty() &&
                                        !contains_case_insensitive(p.display_name(), state.player_search_query) &&
                                        !contains_case_insensitive(p.original_name, state.player_search_query) &&
                                        !contains_case_insensitive(p.uuid, state.player_search_query)) {
                                        continue;
                                    }
                                    s_pl_cache.visible_indices.push_back(pi);
                                }
                                s_pl_cache.account_filter = state.player_account_filter;
                                s_pl_cache.query = state.player_search_query;
                            }
                            const auto& visible_indices = s_pl_cache.visible_indices;

                            // Высота адаптируется под DPI-масштаб; ImGuiListClipper гарантирует 180 FPS на 5000+ игроках!
                            const float row_h = ImGui::GetFrameHeightWithSpacing();
                            const float pad_h = ImGui::GetStyle().WindowPadding.y * 2.0f + 4.0f;
                            const float max_list_h = row_h * 7.5f + pad_h;
                            const float plist_h = std::min(
                                max_list_h,
                                std::max(1.0f, static_cast<float>(visible_indices.size())) * row_h + pad_h);
                            int tp_idx = -1;
                            static int s_alias_edit_player_idx = -1;
                            bool open_alias_popup = false;
                            if (ImGui::BeginChild("##WorldPlayersList", ImVec2(0.0f, plist_h), ImGuiChildFlags_Borders)) {
                                if (visible_indices.empty()) {
                                    ImGui::TextDisabled("Нет игроков по выбранному фильтру.");
                                } else {
                                    ImGuiListClipper clipper;
                                    clipper.Begin(static_cast<int>(visible_indices.size()), row_h);
                                    while (clipper.Step()) {
                                        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                                            const std::size_t pi = visible_indices[static_cast<std::size_t>(row)];
                                            auto& p = state.world_players[pi];
                                            ImGui::PushID(static_cast<int>(pi + 9000));
                                            if (ImGui::SmallButton("ТП")) {
                                                tp_idx = static_cast<int>(pi);
                                            }
                                            ImGui::SameLine(0.0f, 4.0f);
                                            if (ImGui::SmallButton("Метка")) {
                                                s_alias_edit_player_idx = static_cast<int>(pi);
                                                open_alias_popup = true;
                                            }
                                            if (ImGui::IsItemHovered()) {
                                                ImGui::SetTooltip("Задать локальную UI-метку игрока (оригинал и сохран мира НЕ изменяются!)");
                                            }
                                            ImGui::SameLine(0.0f, 5.0f);
                                            // Понятные цветные бейджи: для одиночного хоста с лицензионным/пиратским UUID
                                            // показываем и [Один.], и тип аккаунта, чтобы бейджи всегда совпадали со счётчиком вкладок!
                                            if (p.is_singleplayer) {
                                                ImGui::TextColored(colors.status_warn, "[Один.]");
                                                if (p.is_online_license()) {
                                                    ImGui::SameLine(0.0f, 3.0f);
                                                    ImGui::TextColored(colors.status_ok, "[Лиц.]");
                                                } else if (p.is_offline_pirate()) {
                                                    ImGui::SameLine(0.0f, 3.0f);
                                                    ImGui::TextColored(colors.status_warn, "[Пират.]");
                                                } else if (p.is_bedrock_floodgate()) {
                                                    ImGui::SameLine(0.0f, 3.0f);
                                                    ImGui::TextColored(ImVec4(0.32f, 0.84f, 0.96f, 1.0f), "[Bedrock]");
                                                }
                                            } else if (p.is_bedrock_floodgate()) {
                                                ImGui::TextColored(ImVec4(0.32f, 0.84f, 0.96f, 1.0f), "[Bedrock]");
                                            } else if (p.is_online_license()) {
                                                ImGui::TextColored(colors.status_ok, "[Лиц.]");
                                            } else if (p.is_offline_pirate()) {
                                                ImGui::TextColored(colors.status_warn, "[Пират.]");
                                            }
                                            ImGui::SameLine(0.0f, 4.0f);
                                            const ImVec4 pcol = p.is_singleplayer
                                                ? colors.status_warn
                                                : (p.name_resolved ? colors.text_primary : colors.text_muted);
                                            const std::string& shown_p = p.display_name();
                                            ImGui::TextColored(pcol, "%s", shown_p.c_str());
                                            if (ImGui::IsItemHovered()) {
                                                const std::string& orig = p.original_name.empty() ? p.name : p.original_name;
                                                const char* acct_desc = p.is_singleplayer
                                                    ? "Одиночный мир (level.dat)"
                                                    : (p.is_bedrock_floodgate()
                                                           ? "Bedrock / Floodgate"
                                                           : (p.is_online_license()
                                                                  ? "Лицензия Mojang / Microsoft (UUID v4)"
                                                                  : (p.is_offline_pirate()
                                                                         ? "Пиратка / Offline-режим (UUID v3)"
                                                                         : "Неизвестный тип UUID")));
                                                ImGui::SetTooltip(
                                                    "Игрок: %s\nОригинальное имя: %s\nАккаунт: %s\nКоординаты: %.1f, %.1f, %.1f\nИзмерение: %s\nUUID: %s",
                                                    shown_p.c_str(), orig.c_str(), acct_desc, p.x, p.y, p.z, p.dimension.c_str(), p.uuid.c_str());
                                            }
                                            ImGui::SameLine();
                                            ImGui::TextDisabled("(%.0f, %.0f, %.0f)", p.x, p.y, p.z);
                                            ImGui::PopID();
                                        }
                                    }
                                }
                            }
                            ImGui::EndChild();
                            if (open_alias_popup) {
                                ImGui::OpenPopup("##AliasPlayerPop");
                            }
                            if (s_alias_edit_player_idx >= 0 &&
                                static_cast<std::size_t>(s_alias_edit_player_idx) < state.world_players.size()) {
                                if (ImGui::BeginPopup("##AliasPlayerPop")) {
                                    auto& ep = state.world_players[static_cast<std::size_t>(s_alias_edit_player_idx)];
                                    const std::string& orig = ep.original_name.empty() ? ep.name : ep.original_name;
                                    ImGui::TextDisabled("Оригинальное имя (только чтение): %s", orig.c_str());
                                    ImGui::TextDisabled("Локальная метка в MMEP (не меняет сохран):");
                                    ImGui::SetNextItemWidth(190.0f);
                                    input_text_string("##PlayerCustomAlias", ep.custom_alias);
                                    if (ImGui::SmallButton("Сбросить")) {
                                        ep.custom_alias.clear();
                                    }
                                    ImGui::SameLine();
                                    if (ImGui::SmallButton("Готово")) {
                                        ImGui::CloseCurrentPopup();
                                    }
                                    ImGui::EndPopup();
                                }
                            } else {
                                s_alias_edit_player_idx = -1;
                            }
                            if (tp_idx >= 0) {
                                state.teleport_to_player(static_cast<std::size_t>(tp_idx));
                            }
                        }
                    }

                    // Метаданные .mmep и журнал истории изменений мира
                    ImGui::Spacing();
                    ImGui::SeparatorText("История мира (.mmep)");
                    if (draw_icon_small_button(UiIcon::Save, "Сохранить .mmep...", colors)) {
                        open_native_dialog(window, state, DialogAction::SaveMmepProjectFile);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::Folder, "Открыть .mmep...", colors)) {
                        open_native_dialog(window, state, DialogAction::LoadMmepProjectFile);
                    }

                    const float hist_h = std::max(100.0f, ImGui::GetContentRegionAvail().y);
                    if (ImGui::BeginChild("##MmepHistoryList", ImVec2(0.0f, hist_h), ImGuiChildFlags_Borders)) {
                        if (state.mmep_metadata.history.empty()) {
                            ImGui::TextDisabled("История правок пока пуста.");
                        } else {
                            for (auto it = state.mmep_metadata.history.rbegin();
                                 it != state.mmep_metadata.history.rend();
                                 ++it) {
                                ImGui::TextColored(colors.accent, "%s", it->action.c_str());
                                if (!it->detail.empty()) {
                                    ImGui::TextDisabled("  %s", it->detail.c_str());
                                }
                                if (it->blocks_changed > 0 || it->chunks_touched > 0) {
                                    ImGui::TextDisabled("  блоков: %zu | чанков: %zu",
                                                        it->blocks_changed,
                                                        it->chunks_touched);
                                }
                            }
                        }
                    }
                    ImGui::EndChild();
                } else {
                    ImGui::Spacing();
                    ImGui::TextDisabled("Откройте мир через «Файл → Открыть мир...» или Стартовый экран.");
                }
                ImGui::EndTabItem();
            }

            // =================================================================
            // Вкладка 2: СЛОИ ПРАВОК (компактный Outliner-стек в стиле Blender/Photoshop)
            // =================================================================
            char layers_tab_lbl[48];
            std::snprintf(layers_tab_lbl, sizeof(layers_tab_lbl), "Слои (%zu)###LeftLayersTab",
                          state.edit_layers.layers().size());
            if (ImGui::BeginTabItem(layers_tab_lbl, nullptr, tab_flags(1))) {
                const bool can_layers = (state.session != nullptr && !state.session->is_read_only() && !non_stream_busy);
                ImGui::BeginDisabled(!can_layers);

                const std::uint64_t active_lid = state.edit_layers.active_layer_id();
                const auto& layers_vec = state.edit_layers.layers();
                std::size_t active_idx = layers_vec.size();
                for (std::size_t i = 0; i < layers_vec.size(); ++i) {
                    if (layers_vec[i].id == active_lid) {
                        active_idx = i;
                        break;
                    }
                }
                const bool has_active_layer = (active_idx < layers_vec.size());

                // 1. Компактная верхняя панель инструментов стека слоёв
                if (draw_icon_small_button(UiIcon::Plus, "Слой", colors, true)) {
                    const std::string auto_name =
                        "Слой " + std::to_string(layers_vec.size() + 1);
                    state.create_edit_layer(auto_name);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Создать новый неразрушающий слой правок поверх текущего стека");
                }
                ImGui::SameLine(0.0f, 3.0f);
                ImGui::BeginDisabled(!has_active_layer || active_idx + 1 >= layers_vec.size());
                if (draw_icon_small_button(UiIcon::ArrowUp, "##LayUp", colors)) {
                    state.move_edit_layer(active_lid, +1);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Поднять слой выше (повысить приоритет)");
                ImGui::EndDisabled();
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::BeginDisabled(!has_active_layer || active_idx == 0);
                if (draw_icon_small_button(UiIcon::ArrowDown, "##LayDn", colors)) {
                    state.move_edit_layer(active_lid, -1);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Опустить слой ниже");
                ImGui::EndDisabled();
                ImGui::SameLine(0.0f, 3.0f);
                ImGui::BeginDisabled(!has_active_layer);
                if (draw_icon_small_button(UiIcon::Search, "##LayFoc", colors)) {
                    state.focus_edit_layer(active_lid);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Переместить камеру к правкам активного слоя");
                ImGui::SameLine(0.0f, 2.0f);
                if (draw_icon_small_button(UiIcon::Layers, "##LayMrg", colors)) {
                    state.merge_down_edit_layer(active_lid);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Объединить активный слой с нижним слоем (или базовым миром)");
                ImGui::SameLine(0.0f, 2.0f);
                if (draw_icon_small_button(UiIcon::Trash, "##LayDel", colors)) {
                    state.delete_edit_layer(active_lid);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Удалить активный слой и отменить все его правки");
                ImGui::EndDisabled();

                ImGui::Spacing();

                // 2. Единый компактный Outliner-список слоёв (динамическая высота без пустой дыры)
                std::uint64_t toggle_vis_id = 0;
                const float footer_h = has_active_layer ? 116.0f : 56.0f;
                const float max_list_h = std::max(84.0f, ImGui::GetContentRegionAvail().y - footer_h - 10.0f);
                const float desired_list_h = static_cast<float>(layers_vec.size() + 1) * 30.0f + 16.0f;
                const float list_h = std::clamp(desired_list_h, 68.0f, max_list_h);

                auto format_delta_badge = [](std::size_t n) -> std::string {
                    char buf[24];
                    if (n == 0) return "пуст";
                    if (n >= 1'000'000ULL) {
                        std::snprintf(buf, sizeof(buf), "%.1fM", static_cast<double>(n) / 1'000'000.0);
                    } else if (n >= 1'000ULL) {
                        std::snprintf(buf, sizeof(buf), "%.1fk", static_cast<double>(n) / 1'000.0);
                    } else {
                        std::snprintf(buf, sizeof(buf), "%zu", n);
                    }
                    return buf;
                };

                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));
                if (ImGui::BeginChild("##EditLayersStackList", ImVec2(0.0f, list_h), ImGuiChildFlags_Borders)) {
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const auto& layers = state.edit_layers.layers();
                    for (auto rit = layers.rbegin(); rit != layers.rend(); ++rit) {
                        const std::uint64_t lid = rit->id;
                        const bool is_active = (state.edit_layers.active_layer_id() == lid);
                        ImGui::PushID(static_cast<int>(lid));

                        const ImVec2 row_p0 = ImGui::GetCursorScreenPos();
                        const float row_w = ImGui::GetContentRegionAvail().x;
                        constexpr float kRowH = 26.0f;
                        const ImVec2 row_p1(row_p0.x + row_w, row_p0.y + kRowH);
                        if (is_active) {
                            dl->AddRectFilled(row_p0, row_p1, ImGui::ColorConvertFloat4ToU32(colors.accent_subtle), 3.0f);
                            dl->AddRectFilled(
                                row_p0,
                                ImVec2(row_p0.x + 3.0f, row_p1.y),
                                ImGui::ColorConvertFloat4ToU32(colors.accent),
                                1.0f);
                        }

                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 5.0f);
                        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
                        if (draw_icon_small_button(
                                rit->visible ? UiIcon::EyeOpen : UiIcon::EyeClosed,
                                "##Vis",
                                colors,
                                rit->visible)) {
                            toggle_vis_id = lid;
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip(rit->visible ? "Скрыть слой" : "Показать слой");
                        }
                        ImGui::SameLine(0.0f, 2.0f);
                        if (auto* ml = state.edit_layers.find_layer(lid)) {
                            if (draw_icon_small_button(
                                    ml->locked ? UiIcon::Lock : UiIcon::Unlock,
                                    "##Lock",
                                    colors,
                                    ml->locked)) {
                                ml->locked = !ml->locked;
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(ml->locked ? "Разблокировать" : "Заблокировать от правок");
                            }
                        }

                        ImGui::SameLine(0.0f, 5.0f);
                        const std::string badge =
                            (rit->has_clip_box ? std::string("[M] ") : std::string{}) +
                            format_delta_badge(rit->delta_count());
                        const float badge_w = ImGui::CalcTextSize(badge.c_str()).x + 8.0f;
                        const float name_w = std::max(54.0f, ImGui::GetContentRegionAvail().x - badge_w);

                        if (state.renaming_layer_id == lid) {
                            ImGui::SetNextItemWidth(name_w);
                            if (input_text_string(
                                    "##RenameLayerInline",
                                    state.renaming_layer_draft,
                                    ImGuiInputTextFlags_EnterReturnsTrue)) {
                                state.rename_edit_layer(lid, state.renaming_layer_draft);
                                state.renaming_layer_id = 0;
                            }
                            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                                state.renaming_layer_id = 0;
                            }
                        } else {
                            if (!rit->visible) {
                                ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                            }
                            if (ImGui::Selectable(
                                    (rit->name + "##SelLayer").c_str(),
                                    is_active,
                                    ImGuiSelectableFlags_AllowDoubleClick,
                                    ImVec2(name_w, kRowH - 4.0f))) {
                                state.edit_layers.set_active_layer(lid);
                                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                    state.renaming_layer_id = lid;
                                    state.renaming_layer_draft = rit->name;
                                }
                            }
                            if (!rit->visible) {
                                ImGui::PopStyleColor();
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("%s (двойной клик — переименовать)", rit->name.c_str());
                            }
                        }

                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", badge.c_str());
                        ImGui::SetCursorScreenPos(ImVec2(row_p0.x, row_p1.y + 2.0f));
                        ImGui::PopID();
                    }

                    // Базовый слой мира (всегда закреплён снизу стека)
                    if (!layers.empty()) {
                        ImGui::Separator();
                    }
                    const bool base_active = (state.edit_layers.active_layer_id() == 0);
                    const ImVec2 bp0 = ImGui::GetCursorScreenPos();
                    const float bw = ImGui::GetContentRegionAvail().x;
                    constexpr float kBaseH = 26.0f;
                    const ImVec2 bp1(bp0.x + bw, bp0.y + kBaseH);
                    if (base_active) {
                        dl->AddRectFilled(bp0, bp1, ImGui::ColorConvertFloat4ToU32(colors.accent_subtle), 3.0f);
                        dl->AddRectFilled(
                            bp0,
                            ImVec2(bp0.x + 3.0f, bp1.y),
                            ImGui::ColorConvertFloat4ToU32(colors.accent),
                            1.0f);
                    }
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.0f);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
                    draw_ui_icon(
                        dl,
                        ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + 2.0f),
                        14.0f,
                        UiIcon::World,
                        ImGui::ColorConvertFloat4ToU32(base_active ? colors.accent : colors.text_muted));
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 20.0f);
                    if (ImGui::Selectable("Базовый мир (напрямую)##BaseWorldSel", base_active, 0, ImVec2(0.0f, kBaseH - 4.0f))) {
                        state.edit_layers.set_active_layer(0);
                        state.renaming_layer_id = 0;
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar(2);

                if (toggle_vis_id != 0) {
                    state.toggle_edit_layer_visible(toggle_vis_id);
                }

                // 3. Компактный инспектор свойств выбранного слоя (сразу под списком, без пустой области)
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
                if (ImGui::BeginChild("##ActiveLayerInspector", ImVec2(0.0f, 0.0f),
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    if (auto* al = state.edit_layers.active_layer()) {
                        ImGui::TextDisabled("Слой: %s (%zu бл., %zu ч.)",
                                            al->name.c_str(),
                                            al->delta_count(),
                                            al->chunk_count());
                        const float half_b = std::max(80.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
                        if (ImGui::Button(al->has_clip_box ? "Снять маску" : "Маска выделения", ImVec2(half_b, 0.0f))) {
                            if (al->has_clip_box) {
                                al->has_clip_box = false;
                            } else {
                                const auto [lo, hi] = state.normalized_selection();
                                al->clip_min = lo;
                                al->clip_max = hi;
                                al->has_clip_box = true;
                            }
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::Button("Выделить слой", ImVec2(-1.0f, 0.0f))) {
                            state.select_edit_layer_bounds(al->id);
                        }
                        if (ImGui::Button("Очистить блоки", ImVec2(half_b, 0.0f))) {
                            state.clear_edit_layer(al->id);
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::Button("Свести в мир", ImVec2(-1.0f, 0.0f))) {
                            state.flatten_edit_layer(al->id);
                        }
                    } else {
                        ImGui::TextDisabled("Активен Базовый мир: правки идут напрямую (Ctrl+Z). Нажмите «+ Слой» для неразрушающих правок.");
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();

                ImGui::EndDisabled();
                ImGui::EndTabItem();
            }

            // =================================================================
            // Вкладка 3: РЕСУРСЫ (чистый компактный вид: шапка + поиск/фильтры + 1 список)
            // =================================================================
            const auto& missing_mods = state.cached_missing_mods_report();
            const std::size_t active_mods_cnt =
                state.local_mods.size() + (state.session_isolate_global_assets ? 0 : state.asset_profile.mods.size());
            const std::size_t active_rps_cnt =
                state.local_resource_packs.size() + (state.session_isolate_global_assets ? 0 : state.asset_profile.resource_packs.size());

            char res_tab_label[64];
            std::snprintf(
                res_tab_label,
                sizeof(res_tab_label),
                "Ресурсы (%zu)###LeftResTab",
                active_mods_cnt + active_rps_cnt);
            if (ImGui::BeginTabItem(res_tab_label, nullptr, tab_flags(2))) {
                ImGui::BeginDisabled(non_stream_busy);

                // -------------------------------------------------------------
                // 1. Компактная шапка: Карта/Стек + Сборка + Client JAR + Warning
                // -------------------------------------------------------------
                ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f, 6.0f));
                if (ImGui::BeginChild(
                        "##LeftResHeaderCard",
                        ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    const float inner_w = ImGui::GetContentRegionAvail().x;

                    // Строка 1: имя карты (+ сброс) и отдельной строкой чёткий тумблер [Общие | Только карта] (без обрезки!)
                    if (state.session != nullptr) {
                        const std::string wname = mmep::io::path_to_utf8(state.current_world_dir.filename());
                        const bool has_session_custom =
                            !state.local_mods.empty() || !state.local_resource_packs.empty() ||
                            state.session_isolate_global_assets || !state.session_client_jar.empty() ||
                            state.session_use_programmer_art.has_value();

                        const float reset_w = has_session_custom ? 24.0f : 0.0f;
                        const float title_w = std::max(40.0f, inner_w - reset_w - 4.0f);
                        const ImVec2 tp0 = ImGui::GetCursorScreenPos();
                        ImGui::PushClipRect(
                            ImVec2(tp0.x - 1.0f, tp0.y),
                            ImVec2(tp0.x + title_w, tp0.y + ImGui::GetFrameHeight()),
                            true);
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextColored(colors.accent_hover, "%s", wname.c_str());
                        ImGui::PopClipRect();
                        if (has_session_custom) {
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 4.0f, ImGui::GetWindowContentRegionMax().x - 20.0f));
                            if (draw_icon_tool_button(
                                    UiIcon::Trash,
                                    "ClearSessResCompact",
                                    "Сбросить локальные ресурсы карты",
                                    20.0f,
                                    false,
                                    colors)) {
                                state.clear_session_assets();
                            }
                        }

                        const bool iso = state.session_isolate_global_assets;
                        const float half_scope_w = std::max(54.0f, (ImGui::GetContentRegionAvail().x - 3.0f) * 0.5f);
                        auto draw_scope_pill = [&](const char* lbl, bool active, float w) -> bool {
                            if (active) {
                                ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                                ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                            }
                            const bool clicked = ImGui::Button(lbl, ImVec2(w, 21.0f));
                            if (active) {
                                ImGui::PopStyleColor(4);
                            }
                            return clicked;
                        };
                        if (draw_scope_pill("Общие##ResScopeAll", !iso, half_scope_w)) {
                            state.set_session_isolate_global_assets(false);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Общий стек + локальные ресурсы карты");
                        }
                        ImGui::SameLine(0.0f, 3.0f);
                        if (draw_scope_pill("Только карта##ResScopeMap", iso, half_scope_w)) {
                            state.set_session_isolate_global_assets(true);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Только моды, паки и client.jar этой карты");
                        }
                    }

                    // Строка 2: быстрый выбор сборки лаунчера (если найдены)
                    if (!state.local_instances.empty()) {
                        ImGui::SetNextItemWidth(-1.0f);
                        const char* combo_preview = (state.session != nullptr)
                            ? "Сборка лаунчера в карту..."
                            : "Сборка лаунчера...";
                        if (ImGui::BeginCombo("##LeftResInstanceCombo", combo_preview)) {
                            for (std::size_t ii = 0; ii < state.local_instances.size(); ++ii) {
                                const auto& inst = state.local_instances[ii];
                                char ilbl[180];
                                std::snprintf(
                                    ilbl,
                                    sizeof(ilbl),
                                    "%s  (м:%zu, п:%zu)##LeftInst_%zu",
                                    inst.name.c_str(),
                                    inst.mods.size(),
                                    inst.resource_packs.size(),
                                    ii);
                                if (ImGui::Selectable(ilbl)) {
                                    if (state.session != nullptr) {
                                        state.apply_instance_assets_to_session(inst, true);
                                    } else {
                                        state.apply_instance_assets(inst);
                                    }
                                }
                            }
                            ImGui::EndCombo();
                        }
                    }

                    // Строка 3: client.jar в ОДНУ строку + векторные кнопки [JAR] [↓] [ProgrammerArt] (без обрезки!)
                    {
                        const auto& eff_jar = state.effective_vanilla_jar();
                        const bool is_sess_jar = (state.session != nullptr && !state.session_client_jar.empty());
                        const bool eff_pa = state.effective_use_programmer_art();
                        constexpr float kBtnSz = 21.0f;
                        const int btn_cnt = is_sess_jar ? 4 : 3;
                        const float btns_w = static_cast<float>(btn_cnt) * kBtnSz + static_cast<float>(btn_cnt - 1) * 2.0f;
                        const float row_right = ImGui::GetWindowContentRegionMax().x;
                        const float jar_text_w = std::max(44.0f, ImGui::GetContentRegionAvail().x - btns_w - 6.0f);

                        const ImVec2 jar_pos = ImGui::GetCursorScreenPos();
                        ImGui::PushClipRect(
                            ImVec2(jar_pos.x - 1.0f, jar_pos.y),
                            ImVec2(jar_pos.x + jar_text_w, jar_pos.y + kBtnSz + 2.0f),
                            true);
                        ImGui::AlignTextToFramePadding();
                        if (eff_jar.empty()) {
                            ImGui::TextColored(colors.status_warn, "JAR: не выбран");
                        } else {
                            const std::string jar_lbl = format_client_jar_label(eff_jar);
                            ImGui::TextColored(
                                is_sess_jar ? colors.accent_hover : colors.status_ok,
                                "%s%s",
                                is_sess_jar ? "[Карта] " : "JAR: ",
                                jar_lbl.c_str());
                        }
                        ImGui::PopClipRect();
                        if (ImGui::IsItemHovered() && !eff_jar.empty()) {
                            ImGui::SetTooltip("%s\nVFS: %zu файлов",
                                              mmep::io::path_to_utf8(eff_jar).c_str(),
                                              state.vfs_indexed_files);
                        }

                        ImGui::SameLine();
                        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 4.0f, row_right - btns_w));
                        if (draw_icon_tool_button(
                                UiIcon::JavaJar,
                                "LeftPickJar",
                                (state.session != nullptr) ? "Выбрать client.jar карты" : "Выбрать client.jar",
                                kBtnSz,
                                false,
                                colors)) {
                            open_native_dialog(
                                window,
                                state,
                                (state.session != nullptr) ? DialogAction::SelectSessionVanillaJar : DialogAction::SelectVanillaJar);
                        }
                        if (is_sess_jar) {
                            ImGui::SameLine(0.0f, 2.0f);
                            if (draw_icon_tool_button(
                                    UiIcon::Undo,
                                    "LeftResetSessJar",
                                    "Вернуть общий client.jar",
                                    kBtnSz,
                                    false,
                                    colors)) {
                                state.set_session_vanilla_jar({});
                            }
                        }
                        ImGui::SameLine(0.0f, 2.0f);
                        if (draw_icon_tool_button(
                                UiIcon::DownloadCloud,
                                "LeftDlMojang",
                                "Скачать client.jar (Mojang)",
                                kBtnSz,
                                !state.has_vanilla_client_loaded(),
                                colors)) {
                            state.open_mojang_downloader();
                        }
                        ImGui::SameLine(0.0f, 2.0f);
                        if (draw_icon_tool_button(
                                UiIcon::ProgrammerArt,
                                "LeftTogglePA",
                                eff_pa ? "Programmer Art (вкл) — вернуть современную Ваниллу"
                                       : "Включить Programmer Art (классические текстуры)",
                                kBtnSz,
                                eff_pa,
                                colors)) {
                            if (state.session != nullptr) state.set_session_programmer_art(!eff_pa);
                            else state.toggle_programmer_art(!eff_pa);
                        }
                    }

                    // Строка 4 (условно): баннер ТОЛЬКО реально недостающих клиентских модов (с блоками в чанках)
                    std::size_t real_missing_count = 0;
                    for (const auto& rep : missing_mods) {
                        if (!rep.is_datapack_or_server_only()) {
                            ++real_missing_count;
                        }
                    }
                    if (real_missing_count > 0) {
                        ImGui::Separator();
                        const ImVec2 icon_pos = ImGui::GetCursorScreenPos();
                        draw_ui_icon(
                            ImGui::GetWindowDrawList(),
                            ImVec2(icon_pos.x, icon_pos.y + 3.0f),
                            13.0f,
                            UiIcon::Warning,
                            ImGui::ColorConvertFloat4ToU32(colors.status_warn));
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 17.0f);
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextColored(colors.status_warn, "Не хватает модов: %zu", real_missing_count);
                        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 4.0f, inner_w - 64.0f + ImGui::GetStyle().WindowPadding.x));
                        if (ImGui::SmallButton("Показать##ShowMissingLeft")) {
                            state.left_res_subtab = 2;
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();

                ImGui::Spacing();

                // -------------------------------------------------------------
                // 2. Поиск + кнопка Фильтров
                // -------------------------------------------------------------
                const bool has_active_filters =
                    (state.left_res_status_filter != 0) ||
                    (state.left_res_subtab == 0 && state.left_res_loader_filter != 0);
                const float filter_btn_w = 26.0f;
                const float clear_search_w = state.left_res_search.empty() ? 0.0f : 22.0f;
                const float search_w = std::max(60.0f, ImGui::GetContentRegionAvail().x - filter_btn_w - clear_search_w - (clear_search_w > 0.0f ? 6.0f : 4.0f));
                ImGui::SetNextItemWidth(search_w);
                {
                    char sbuf[128];
                    std::snprintf(sbuf, sizeof(sbuf), "%s", state.left_res_search.c_str());
                    if (ImGui::InputTextWithHint("##LeftResSearch", "Поиск модов и паков...", sbuf, sizeof(sbuf))) {
                        state.left_res_search = sbuf;
                    }
                }
                if (!state.left_res_search.empty()) {
                    ImGui::SameLine(0.0f, 2.0f);
                    if (ImGui::Button("×##ClearLeftResSearch", ImVec2(20.0f, 0.0f))) {
                        state.left_res_search.clear();
                    }
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (draw_icon_tool_button(
                        UiIcon::FilterFunnel,
                        "LeftResFilterBtn",
                        has_active_filters ? "Фильтры списка (активны)" : "Фильтры списка",
                        ImGui::GetFrameHeight(),
                        has_active_filters,
                        colors)) {
                    ImGui::OpenPopup("##LeftResFilterPopup");
                }
                if (ImGui::BeginPopup("##LeftResFilterPopup")) {
                    ImGui::TextDisabled("Статус");
                    const char* st_labels[] = {"Все", "Включённые", "Выключенные", "Только этой карты", "С моделями/текстурами"};
                    for (int i = 0; i < 5; ++i) {
                        if (ImGui::RadioButton(st_labels[i], state.left_res_status_filter == i)) {
                            state.left_res_status_filter = i;
                        }
                    }
                    if (state.left_res_subtab == 0) {
                        ImGui::Separator();
                        ImGui::TextDisabled("Загрузчик (моды)");
                        const char* ld_labels[] = {"Все загрузчики", "Fabric", "Forge", "NeoForge", "Quilt"};
                        for (int i = 0; i < 5; ++i) {
                            if (ImGui::RadioButton(ld_labels[i], state.left_res_loader_filter == i)) {
                                state.left_res_loader_filter = i;
                            }
                        }
                    }
                    if (has_active_filters) {
                        ImGui::Separator();
                        if (ImGui::Button("Сбросить фильтры", ImVec2(-1.0f, 0.0f))) {
                            state.left_res_status_filter = 0;
                            state.left_res_loader_filter = 0;
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndPopup();
                }

                ImGui::Spacing();

                // -------------------------------------------------------------
                // 3. Три сегментные подвкладки: Моды | Паки | Нет
                // -------------------------------------------------------------
                {
                    const float avail_w = ImGui::GetContentRegionAvail().x;
                    const float tab_w = std::max(44.0f, (avail_w - 4.0f) / 3.0f);
                    auto draw_subtab_btn = [&](int idx, const char* label, bool warn_badge) {
                        const bool active = (state.left_res_subtab == idx);
                        if (active) {
                            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                            ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                        } else if (warn_badge) {
                            ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_control);
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_control_hover);
                            ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.bg_header);
                            ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                        }
                        if (ImGui::Button(label, ImVec2(tab_w, 24.0f))) {
                            state.left_res_subtab = idx;
                        }
                        if (active || warn_badge) {
                            ImGui::PopStyleColor(4);
                        }
                    };
                    std::size_t real_missing_tab_cnt = 0;
                    for (const auto& rep : missing_mods) {
                        if (!rep.is_datapack_or_server_only()) ++real_missing_tab_cnt;
                    }
                    char t0[48], t1[48], t2[48];
                    std::snprintf(t0, sizeof(t0), "Моды (%zu)##LResT0", active_mods_cnt);
                    std::snprintf(t1, sizeof(t1), "Паки (%zu)##LResT1", active_rps_cnt);
                    std::snprintf(t2, sizeof(t2), "Нет (%zu)##LResT2", real_missing_tab_cnt);
                    draw_subtab_btn(0, t0, false);
                    ImGui::SameLine(0.0f, 2.0f);
                    draw_subtab_btn(1, t1, false);
                    ImGui::SameLine(0.0f, 2.0f);
                    draw_subtab_btn(2, t2, real_missing_tab_cnt > 0);
                }

                // -------------------------------------------------------------
                // 4. ОДИН просторный прокручиваемый список
                // -------------------------------------------------------------
                auto passes_loader_filter = [&](std::string_view loader) -> bool {
                    switch (state.left_res_loader_filter) {
                        case 1: return contains_case_insensitive(loader, "fabric");
                        case 2: return contains_case_insensitive(loader, "forge") && !contains_case_insensitive(loader, "neoforge");
                        case 3: return contains_case_insensitive(loader, "neoforge");
                        case 4: return contains_case_insensitive(loader, "quilt");
                        default: return true;
                    }
                };
                auto passes_item_filters = [&](
                    const mmep::assets::SourceDescriptor& src,
                    const ModFileMetadata& meta,
                    bool is_local,
                    bool is_mod) -> bool {
                    if (state.left_res_status_filter == 1 && !src.enabled) return false;
                    if (state.left_res_status_filter == 2 && src.enabled) return false;
                    if (state.left_res_status_filter == 3 && !is_local) return false;
                    if (state.left_res_status_filter == 4 && meta.model_count == 0 && meta.texture_count == 0) return false;
                    if (is_mod && !passes_loader_filter(meta.loader)) return false;
                    if (!state.left_res_search.empty()) {
                        const bool hit =
                            contains_case_insensitive(src.display_name, state.left_res_search) ||
                            contains_case_insensitive(meta.display_name, state.left_res_search) ||
                            contains_case_insensitive(meta.mod_id, state.left_res_search) ||
                            contains_case_insensitive(meta.loader, state.left_res_search);
                        if (!hit) return false;
                    }
                    return true;
                };

                const float list_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - 58.0f);
                int rm_lmod = -1, rm_gmod = -1;
                int mv_lrp = -1, mv_lrp_d = 0, rm_lrp = -1;
                int mv_grp = -1, mv_grp_d = 0, rm_grp = -1;
                std::string search_missing_on_modrinth;

                ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
                if (ImGui::BeginChild("##LeftResUnifiedList", ImVec2(0.0f, list_h), ImGuiChildFlags_Borders)) {
                    const float row_max_x = ImGui::GetWindowContentRegionMax().x;

                    if (state.left_res_subtab == 0) {
                        // ===== ПОДВКЛАДКА: МОДЫ =====
                        int shown = 0;
                        auto draw_mod_row = [&](std::size_t idx, const mmep::assets::SourceDescriptor& mod, bool is_local) {
                            const ModFileMetadata& meta = state.mod_meta_cache.get(mod.path);
                            if (!passes_item_filters(mod, meta, is_local, true)) {
                                return;
                            }
                            ++shown;
                            ImGui::PushID(is_local ? static_cast<int>(idx + 10000) : static_cast<int>(idx + 20000));
                            bool en = mod.enabled;
                            if (ImGui::Checkbox("##m_en", &en)) {
                                if (is_local) state.set_local_mod_enabled(idx, en);
                                else state.set_mod_enabled(idx, en);
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            const std::string& label = meta.display_name.empty() ? mod.display_name : meta.display_name;
                            const float text_clip_x = ImGui::GetWindowPos().x + row_max_x - 24.0f;
                            const ImVec2 tpos = ImGui::GetCursorScreenPos();
                            ImGui::PushClipRect(tpos, ImVec2(text_clip_x, tpos.y + ImGui::GetFrameHeight()), true);
                            if (is_local) {
                                ImGui::TextColored(en ? colors.accent_hover : colors.text_muted, "[К] %s", label.c_str());
                            } else if (!en) {
                                ImGui::TextDisabled("%s", label.c_str());
                            } else {
                                ImGui::TextUnformatted(label.c_str());
                            }
                            ImGui::PopClipRect();
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(
                                    "%s%s\nID: %s | Загрузчик: %s | Версия: %s\nАссеты: %zu мод. / %zu текс.\n%s",
                                    is_local ? "[Локальный мод карты] " : "[Общий стек] ",
                                    label.c_str(),
                                    meta.mod_id.empty() ? "—" : meta.mod_id.c_str(),
                                    meta.loader.empty() ? "—" : meta.loader.c_str(),
                                    meta.version.empty() ? "—" : meta.version.c_str(),
                                    meta.model_count,
                                    meta.texture_count,
                                    mmep::io::path_to_utf8(mod.path).c_str());
                            }
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 2.0f, row_max_x - 20.0f));
                            if (ImGui::SmallButton("×")) {
                                if (is_local) rm_lmod = static_cast<int>(idx);
                                else rm_gmod = static_cast<int>(idx);
                            }
                            ImGui::PopID();
                        };

                        for (std::size_t i = 0; i < state.local_mods.size(); ++i) {
                            draw_mod_row(i, state.local_mods[i], true);
                        }
                        if (!state.session_isolate_global_assets) {
                            for (std::size_t i = 0; i < state.asset_profile.mods.size(); ++i) {
                                draw_mod_row(i, state.asset_profile.mods[i], false);
                            }
                        } else if (!state.asset_profile.mods.empty() && state.left_res_status_filter != 3) {
                            ImGui::Spacing();
                            ImGui::TextDisabled("Общие моды (%zu) скрыты режимом «Карта».", state.asset_profile.mods.size());
                        }
                        if (shown == 0) {
                            ImGui::TextDisabled(
                                (state.left_res_search.empty() && !has_active_filters)
                                    ? "Моды не подключены.\nДобавьте файлы .jar / папку или скачайте с Modrinth."
                                    : "По текущему поиску/фильтру моды не найдены.");
                        }
                    } else if (state.left_res_subtab == 1) {
                        // ===== ПОДВКЛАДКА: РЕСУРСПАКИ (приоритет сверху вниз) =====
                        int shown = 0;
                        auto draw_rp_row = [&](std::size_t idx, std::size_t total_in_group, const mmep::assets::SourceDescriptor& rp, bool is_local) {
                            const ModFileMetadata& meta = state.mod_meta_cache.get(rp.path);
                            if (!passes_item_filters(rp, meta, is_local, false)) {
                                return;
                            }
                            ++shown;
                            ImGui::PushID(is_local ? static_cast<int>(idx + 30000) : static_cast<int>(idx + 40000));
                            bool en = rp.enabled;
                            if (ImGui::Checkbox("##rp_en", &en)) {
                                if (is_local) state.set_local_resource_pack_enabled(idx, en);
                                else state.set_resource_pack_enabled(idx, en);
                            }
                            ImGui::SameLine(0.0f, 2.0f);
                            ImGui::BeginDisabled(idx == 0);
                            if (ImGui::SmallButton("^")) {
                                if (is_local) { mv_lrp = static_cast<int>(idx); mv_lrp_d = -1; }
                                else { mv_grp = static_cast<int>(idx); mv_grp_d = -1; }
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 2.0f);
                            ImGui::BeginDisabled(idx + 1 >= total_in_group);
                            if (ImGui::SmallButton("v")) {
                                if (is_local) { mv_lrp = static_cast<int>(idx); mv_lrp_d = +1; }
                                else { mv_grp = static_cast<int>(idx); mv_grp_d = +1; }
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 4.0f);

                            const float text_clip_x = ImGui::GetWindowPos().x + row_max_x - 24.0f;
                            const ImVec2 tpos = ImGui::GetCursorScreenPos();
                            ImGui::PushClipRect(tpos, ImVec2(text_clip_x, tpos.y + ImGui::GetFrameHeight()), true);
                            if (is_local) {
                                ImGui::TextColored(en ? colors.accent_hover : colors.text_muted, "[К] %s", rp.display_name.c_str());
                            } else if (!en) {
                                ImGui::TextDisabled("%s", rp.display_name.c_str());
                            } else {
                                ImGui::TextUnformatted(rp.display_name.c_str());
                            }
                            ImGui::PopClipRect();
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(
                                    "%s%s\nПриоритет: верхний пак перекрывает нижние\nАссеты: %zu мод. / %zu текс.\n%s",
                                    is_local ? "[Ресурспак карты] " : "[Общий ресурспак] ",
                                    rp.display_name.c_str(),
                                    meta.model_count,
                                    meta.texture_count,
                                    mmep::io::path_to_utf8(rp.path).c_str());
                            }
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 2.0f, row_max_x - 20.0f));
                            if (ImGui::SmallButton("×")) {
                                if (is_local) rm_lrp = static_cast<int>(idx);
                                else rm_grp = static_cast<int>(idx);
                            }
                            ImGui::PopID();
                        };

                        // Render all local resource packs strictly in true priority order [0..N-1]
                        // so ^ / v buttons always match visual order (embedded packs tagged inline with [Встр.])!
                        auto is_embedded_rp = [](const mmep::assets::SourceDescriptor& rp) -> bool {
                            return rp.id.starts_with("embedded_rp") || rp.id.starts_with("world_rp");
                        };
                        for (std::size_t i = 0; i < state.local_resource_packs.size(); ++i) {
                            auto rp_view = state.local_resource_packs[i];
                            if (is_embedded_rp(rp_view)) {
                                rp_view.display_name = "[Встр.] " + rp_view.display_name;
                            }
                            draw_rp_row(i, state.local_resource_packs.size(), rp_view, true);
                        }
                        if (!state.session_isolate_global_assets) {
                            for (std::size_t i = 0; i < state.asset_profile.resource_packs.size(); ++i) {
                                draw_rp_row(i, state.asset_profile.resource_packs.size(), state.asset_profile.resource_packs[i], false);
                            }
                        } else if (!state.asset_profile.resource_packs.empty() && state.left_res_status_filter != 3) {
                            ImGui::Spacing();
                            ImGui::TextDisabled("Общие паки (%zu) скрыты режимом «Карта».", state.asset_profile.resource_packs.size());
                        }
                        if (shown == 0) {
                            ImGui::TextDisabled(
                                (state.left_res_search.empty() && !has_active_filters)
                                    ? "Ресурспаки не добавлены (верхний = высший приоритет)."
                                    : "По текущему поиску/фильтру ресурспаки не найдены.");
                            if (state.left_res_search.empty() && !has_active_filters) {
                                ImGui::Spacing();
                                if (draw_icon_small_button(UiIcon::DownloadCloud, "Найти паки на Modrinth", colors, true)) {
                                    state.open_modrinth_for_resource_packs(state.session != nullptr);
                                }
                            }
                        }
                    } else {
                        // ===== ПОДВКЛАДКА: НЕ ХВАТАЕТ МОДОВ ДЛЯ КАРТЫ =====
                        std::vector<const MissingModReport*> real_missing;
                        std::vector<const MissingModReport*> datapack_only;
                        for (const auto& rep : missing_mods) {
                            if (rep.is_datapack_or_server_only()) {
                                datapack_only.push_back(&rep);
                            } else {
                                real_missing.push_back(&rep);
                            }
                        }

                        if (state.session == nullptr) {
                            ImGui::TextDisabled("Откройте мир, чтобы проверить недостающие моды.");
                        } else if (real_missing.empty() && datapack_only.empty()) {
                            const ImVec2 ipos = ImGui::GetCursorScreenPos();
                            draw_ui_icon(
                                ImGui::GetWindowDrawList(),
                                ImVec2(ipos.x, ipos.y + 2.0f),
                                14.0f,
                                UiIcon::Check,
                                ImGui::ColorConvertFloat4ToU32(colors.status_ok));
                            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 18.0f);
                            ImGui::TextColored(colors.status_ok, "Недостающих модов не найдено");
                            ImGui::Spacing();
                            ImGui::TextWrapped(
                                "Проверены палитры блоков загруженных чанков и модели текущей 3D-сцены.");
                        } else {
                            if (real_missing.empty()) {
                                ImGui::TextColored(colors.status_ok, "Клиентских модов с отсутствующими блоками нет");
                            } else {
                                // Панель пакетного скачивания выбранных модов с Modrinth
                                std::vector<std::string> selected_to_download;
                                for (const auto* rep : real_missing) {
                                    if (state.modrinth.selected_missing_mods.contains(rep->mod_namespace)) {
                                        selected_to_download.push_back(rep->mod_namespace);
                                    }
                                }
                                if (ImGui::SmallButton("Все##SelAllMiss")) {
                                    for (const auto* rep : real_missing) {
                                        state.modrinth.selected_missing_mods.insert(rep->mod_namespace);
                                    }
                                }
                                ImGui::SameLine(0.0f, 3.0f);
                                if (ImGui::SmallButton("Снять##ClrAllMiss")) {
                                    state.modrinth.selected_missing_mods.clear();
                                }
                                ImGui::SameLine(0.0f, 4.0f);
                                ImGui::BeginDisabled(selected_to_download.empty() || state.is_modrinth_job_running());
                                char dl_lbl[64];
                                std::snprintf(dl_lbl, sizeof(dl_lbl), "Скачать (%zu)##BatchDlMiss", selected_to_download.size());
                                if (draw_icon_small_button(UiIcon::DownloadCloud, dl_lbl, colors, !selected_to_download.empty())) {
                                    state.start_modrinth_batch_download_missing(selected_to_download);
                                }
                                ImGui::EndDisabled();
                                ImGui::Separator();

                                int shown = 0;
                                for (std::size_t i = 0; i < real_missing.size(); ++i) {
                                    const auto& rep = *real_missing[i];
                                    if (!state.left_res_search.empty() &&
                                        !contains_case_insensitive(rep.mod_namespace, state.left_res_search)) {
                                        continue;
                                    }
                                    ++shown;
                                    ImGui::PushID(static_cast<int>(i + 50000));
                                    bool checked = state.modrinth.selected_missing_mods.contains(rep.mod_namespace);
                                    if (ImGui::Checkbox("##MissChk", &checked)) {
                                        if (checked) state.modrinth.selected_missing_mods.insert(rep.mod_namespace);
                                        else state.modrinth.selected_missing_mods.erase(rep.mod_namespace);
                                    }
                                    ImGui::SameLine(0.0f, 4.0f);
                                    const float btn_w = 66.0f;
                                    const float text_clip_x = ImGui::GetWindowPos().x + row_max_x - btn_w - 6.0f;
                                    const ImVec2 tpos = ImGui::GetCursorScreenPos();
                                    ImGui::PushClipRect(tpos, ImVec2(text_clip_x, tpos.y + ImGui::GetFrameHeight()), true);
                                    const ImVec4 badge_col = (rep.missing_blocks > 0) ? colors.status_warn : colors.text_primary;
                                    if (rep.missing_blocks > 0) {
                                        ImGui::TextColored(badge_col, "%s (%zu бл.)", rep.mod_namespace.c_str(), rep.missing_blocks);
                                    } else {
                                        ImGui::TextColored(badge_col, "%s (%zu ID)", rep.mod_namespace.c_str(), rep.unique_ids);
                                    }
                                    ImGui::PopClipRect();
                                    if (ImGui::IsItemHovered()) {
                                        std::string tip = "Пространство имён: " + rep.mod_namespace;
                                        if (rep.mounted_in_vfs) {
                                            tip += "\nСтатус: смонтирован в VFS, но часть моделей блоков отсутствует (другая версия или аддон).";
                                        } else {
                                            tip += "\nСтатус: не найден в подключённых ресурсах VFS.";
                                        }
                                        if (rep.missing_blocks > 0) {
                                            tip += "\nБлоков без модели в 3D: " + std::to_string(rep.missing_blocks);
                                        }
                                        if (rep.unique_ids > 0) {
                                            tip += "\nУникальных ID в чанках: " + std::to_string(rep.unique_ids);
                                        }
                                        if (!rep.sample_blocks.empty()) {
                                            tip += "\nПримеры блоков:";
                                            for (const auto& sb : rep.sample_blocks) {
                                                tip += "\n  • " + sb;
                                            }
                                        }
                                        ImGui::SetTooltip("%s", tip.c_str());
                                    }
                                    ImGui::SameLine();
                                    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 2.0f, row_max_x - btn_w));
                                    if (ImGui::SmallButton("Modrinth")) {
                                        search_missing_on_modrinth = rep.mod_namespace;
                                    }
                                    ImGui::PopID();
                                }
                                if (shown == 0) {
                                    ImGui::TextDisabled("Нет совпадений по фильтру.");
                                }
                            }

                            if (!datapack_only.empty()) {
                                ImGui::Spacing();
                                char dp_hdr[96];
                                std::snprintf(
                                    dp_hdr,
                                    sizeof(dp_hdr),
                                    "Датапаки / серверные плагины (0 бл., %zu)###DpOnlyNode",
                                    datapack_only.size());
                                if (ImGui::TreeNode(dp_hdr)) {
                                    ImGui::TextDisabled("Записаны в level.dat, но не добавляют модовых блоков в чанки:");
                                    for (std::size_t di = 0; di < datapack_only.size(); ++di) {
                                        const auto& rep = *datapack_only[di];
                                        ImGui::PushID(static_cast<int>(di + 58000));
                                        ImGui::BulletText("%s", rep.mod_namespace.c_str());
                                        ImGui::SameLine();
                                        if (ImGui::SmallButton("Modrinth")) {
                                            search_missing_on_modrinth = rep.mod_namespace;
                                        }
                                        ImGui::PopID();
                                    }
                                    ImGui::TreePop();
                                }
                            }
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();

                if (rm_lmod >= 0) state.remove_local_mod(static_cast<std::size_t>(rm_lmod));
                if (rm_gmod >= 0) state.remove_mod(static_cast<std::size_t>(rm_gmod));
                if (mv_lrp >= 0) state.move_local_resource_pack(static_cast<std::size_t>(mv_lrp), mv_lrp_d);
                if (rm_lrp >= 0) state.remove_local_resource_pack(static_cast<std::size_t>(rm_lrp));
                if (mv_grp >= 0) state.move_resource_pack(static_cast<std::size_t>(mv_grp), mv_grp_d);
                if (rm_grp >= 0) state.remove_resource_pack(static_cast<std::size_t>(rm_grp));
                if (!search_missing_on_modrinth.empty()) {
                    state.open_modrinth_for_missing_mod(search_missing_on_modrinth, true);
                }

                // -------------------------------------------------------------
                // 5. Контекстная нижняя панель действий + ссылка в менеджер
                // -------------------------------------------------------------
                ImGui::Spacing();
                if (state.left_res_subtab == 0) {
                    if (draw_icon_small_button(UiIcon::Plus, "+ Мод", colors, true)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalModFile : DialogAction::AddModFile);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::Folder, "Папка", colors)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalModsFolder : DialogAction::AddModsFolder);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth", colors)) {
                        state.modrinth.project_type = mmep::net::ModrinthProjectType::Mod;
                        state.modrinth.category_idx = 0;
                        state.modrinth.offset = 0;
                        state.modrinth.append_next_results = false;
                        state.modrinth.mount_into_session = (state.session != nullptr);
                        if (state.modrinth.game_version.empty() && state.session != nullptr) {
                            state.modrinth.game_version = state.infer_world_mc_version_id();
                        }
                        state.set_studio_workspace(StudioWorkspace::Resources, 4);
                        if (state.modrinth.hits.empty()) {
                            state.start_modrinth_search();
                        }
                    }
                } else if (state.left_res_subtab == 1) {
                    if (draw_icon_small_button(UiIcon::Plus, "+ Пак", colors, true)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalResourcePackFile : DialogAction::AddResourcePackFile);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::Folder, "Папка", colors)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalResourcePackFolder : DialogAction::AddResourcePackFolder);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth", colors)) {
                        state.open_modrinth_for_resource_packs(state.session != nullptr);
                    }
                } else {
                    if (draw_icon_small_button(UiIcon::Plus, "+ Мод", colors, true)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalModFile : DialogAction::AddModFile);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::Folder, "Папка", colors)) {
                        open_native_dialog(window, state, (state.session != nullptr) ? DialogAction::AddLocalModsFolder : DialogAction::AddModsFolder);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_small_button(UiIcon::Refresh, "Обновить", colors)) {
                        state.rebuild_vfs();
                    }
                }

                // Нижняя строка: Менеджер «Ресурсы» + компактные иконки сохранения/загрузки профиля
                {
                    const float footer_avail = ImGui::GetContentRegionAvail().x;
                    const float mgr_w = std::max(80.0f, footer_avail - 50.0f);
                    if (draw_icon_button(UiIcon::ModPuzzle, "Менеджер «Ресурсы»", colors, false, ImVec2(mgr_w, 24.0f))) {
                        if (state.left_res_subtab == 1) {
                            state.mods_manager_tab = 2;
                        } else {
                            state.mods_manager_tab = (state.session != nullptr) ? 1 : 0;
                        }
                        state.set_studio_workspace(StudioWorkspace::Resources);
                    }
                    ImGui::SameLine(0.0f, 3.0f);
                    if (draw_icon_tool_button(UiIcon::Save, "LeftSaveProf", "Сохранить профиль ресурсов (.json)...", 24.0f, false, colors)) {
                        open_native_dialog(window, state, DialogAction::SaveProfileJson);
                    }
                    ImGui::SameLine(0.0f, 2.0f);
                    if (draw_icon_tool_button(UiIcon::Folder, "LeftLoadProf", "Загрузить профиль ресурсов (.json)...", 24.0f, false, colors)) {
                        open_native_dialog(window, state, DialogAction::LoadProfileJson);
                    }
                }

                ImGui::EndDisabled();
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
    const bool is_overview = (state.active_workspace == StudioWorkspace::Overview);
    const char* dock_title = is_overview ? "Фильтры и Обзор###RightDock" : "Свойства###RightDock";

    if (ImGui::Begin(dock_title, &state.show_right_panel, ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::BeginTabBar("##RightToolsTabs")) {
            auto tab_flags = [&](int idx) -> ImGuiTabItemFlags {
                if (state.right_panel_tab_request == idx) {
                    state.right_panel_tab_request = -1;
                    return ImGuiTabItemFlags_SetSelected;
                }
                return ImGuiTabItemFlags_None;
            };

            const int filter_count =
                (state.mesh_options.hide_plants ? 1 : 0) +
                (state.mesh_options.hide_stone_and_deepslate ? 1 : 0) +
                (!state.mesh_options.include_fluids ? 1 : 0) +
                (!state.mesh_options.include_entities ? 1 : 0) +
                (state.mesh_options.solid_leaves ? 1 : 0) +
                (!state.mesh_options.only_block_substring.empty() ? 1 : 0) +
                static_cast<int>(state.mesh_options.excluded_block_ids.size());
            char filt_tab[48];
            if (filter_count > 0) {
                std::snprintf(filt_tab, sizeof(filt_tab), "Фильтр (%d)###RightFilterTab", filter_count);
            } else {
                std::snprintf(filt_tab, sizeof(filt_tab), "Фильтр###RightFilterTab");
            }

            if (is_overview) {
                // В «Обзоре» на первом месте Фильтр видимости (GUI-выбор блоков, X-Ray, сущности, LOD), без инструментов кистей!
                if (ImGui::BeginTabItem(filt_tab, nullptr, tab_flags(1))) {
                    draw_inspector_block_filter(state, colors);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Экспорт", nullptr, tab_flags(2))) {
                    draw_inspector_export(window, state, renderer, colors);
                    ImGui::EndTabItem();
                }
            } else {
                if (ImGui::BeginTabItem("Редактор", nullptr, tab_flags(0))) {
                    draw_inspector_editor_3d(window, state, colors);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem(filt_tab, nullptr, tab_flags(1))) {
                    draw_inspector_block_filter(state, colors);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Экспорт", nullptr, tab_flags(2))) {
                    draw_inspector_export(window, state, renderer, colors);
                    ImGui::EndTabItem();
                }
            }

            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

} // namespace mmep::desktop
