// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_export_studio.hpp"

#include "ui_icons.hpp"
#include "ui_layout.hpp"
#include "ui_panels.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace mmep::desktop {
namespace {

int exp_str_resize_cb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

bool input_text_exp(const char* label, std::string& str) {
    return ImGui::InputText(
        label,
        str.data(),
        str.capacity() + 1,
        ImGuiInputTextFlags_CallbackResize,
        exp_str_resize_cb,
        &str);
}

std::string format_bytes_ru(std::uint64_t bytes) {
    char buf[48];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f ГиБ", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f МиБ", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.0f КиБ", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu Б", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string format_tris_ru(std::uint64_t tris) {
    char buf[48];
    if (tris >= 1'000'000ULL) {
        std::snprintf(buf, sizeof(buf), "~%.2fM треуг.", static_cast<double>(tris) / 1'000'000.0);
    } else if (tris >= 1'000ULL) {
        std::snprintf(buf, sizeof(buf), "~%.1fk треуг.", static_cast<double>(tris) / 1'000.0);
    } else {
        std::snprintf(buf, sizeof(buf), "~%llu треуг.", static_cast<unsigned long long>(tris));
    }
    return buf;
}

void draw_export_2d_preview(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ExportEstimate& est,
    float preview_h) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = std::max(140.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p1(p0.x + w, p0.y + preview_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(colors.bg_canvas), 4.0f);
    dl->PushClipRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), true);

    const auto [lo, hi] = state.normalized_selection();
    const double sel_cx = (static_cast<double>(lo.x) + static_cast<double>(hi.x + 1)) * 0.5;
    const double sel_cz = (static_cast<double>(lo.z) + static_cast<double>(hi.z + 1)) * 0.5;
    const double sel_w = std::max(16.0, static_cast<double>(hi.x - lo.x + 1));
    const double sel_l = std::max(16.0, static_cast<double>(hi.z - lo.z + 1));

    const double pad_w = sel_w * 1.45;
    const double pad_l = sel_l * 1.45;
    const double ppb = std::min(
        static_cast<double>(w - 20.0f) / pad_w,
        static_cast<double>(preview_h - 20.0f) / pad_l);

    const double mid_x = static_cast<double>(p0.x + p1.x) * 0.5;
    const double mid_y = static_cast<double>(p0.y + p1.y) * 0.5;

    auto w2s = [&](double wx, double wz) -> ImVec2 {
        return ImVec2(
            static_cast<float>(mid_x + (wx - sel_cx) * ppb),
            static_cast<float>(mid_y + (wz - sel_cz) * ppb));
    };

    if (SDL_GPUTexture* map_tex = renderer.map_2d_texture();
        map_tex != nullptr && state.map_2d_meta.valid &&
        state.map_2d_meta.width > 0 && state.map_2d_meta.height > 0) {
        const double bpp = static_cast<double>(std::max(1, state.map_2d_meta.blocks_per_pixel));
        const double mx0 = static_cast<double>(state.map_2d_meta.origin_block_x());
        const double mz0 = static_cast<double>(state.map_2d_meta.origin_block_z());
        const double mx1 = mx0 + static_cast<double>(state.map_2d_meta.width) * bpp;
        const double mz1 = mz0 + static_cast<double>(state.map_2d_meta.height) * bpp;
        const ImVec2 mp0 = w2s(mx0, mz0);
        const ImVec2 mp1 = w2s(mx1, mz1);
        const ImTextureID tid = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(map_tex));
        dl->AddImage(tid, mp0, mp1);
    }

    const ImVec2 s0 = w2s(static_cast<double>(lo.x), static_cast<double>(lo.z));
    const ImVec2 s1 = w2s(static_cast<double>(hi.x + 1), static_cast<double>(hi.z + 1));
    const ImU32 acc_col = ImGui::ColorConvertFloat4ToU32(colors.accent);
    const ImU32 fill_col = ImGui::ColorConvertFloat4ToU32(ImVec4(colors.accent.x, colors.accent.y, colors.accent.z, 0.14f));

    dl->AddRectFilled(s0, s1, fill_col);
    dl->AddRect(s0, s1, acc_col, 0.0f, 0, 2.0f);

    // Сетка тайлов, если включено разбиение большой карты на тайлы
    if (state.export_split_tiles && state.export_format != ExportFormat::SchemV2 && est.total_tiles > 1) {
        const int tile_blk = std::clamp(state.export_tile_chunks, 4, 64) * 16;
        const ImU32 grid_col = IM_COL32(94, 214, 248, 195);
        for (int tx = 1; tx < est.tiles_x; ++tx) {
            const float gx = w2s(static_cast<double>(lo.x + tx * tile_blk), 0.0).x;
            dl->AddLine(ImVec2(gx, s0.y), ImVec2(gx, s1.y), grid_col, 1.4f);
        }
        for (int tz = 1; tz < est.tiles_z; ++tz) {
            const float gy = w2s(0.0, static_cast<double>(lo.z + tz * tile_blk)).y;
            dl->AddLine(ImVec2(s0.x, gy), ImVec2(s1.x, gy), grid_col, 1.4f);
        }
    }

    // Бейдж охвата
    char badge[96];
    if (state.export_split_tiles && state.export_format != ExportFormat::SchemV2) {
        std::snprintf(badge, sizeof(badge), "%lld×%lld×%lld бл.  |  Тайлы: %d×%d (%d)",
                      static_cast<long long>(est.width),
                      static_cast<long long>(est.height),
                      static_cast<long long>(est.length),
                      est.tiles_x, est.tiles_z, est.total_tiles);
    } else {
        std::snprintf(badge, sizeof(badge), "%lld×%lld×%lld бл.  |  %lld ч.",
                      static_cast<long long>(est.width),
                      static_cast<long long>(est.height),
                      static_cast<long long>(est.length),
                      static_cast<long long>(est.chunks_count));
    }
    const ImVec2 bts = ImGui::CalcTextSize(badge);
    dl->AddRectFilled(
        ImVec2(p0.x + 6.0f, p0.y + 6.0f),
        ImVec2(p0.x + 16.0f + bts.x, p0.y + 12.0f + bts.y),
        IM_COL32(14, 16, 22, 215),
        3.0f);
    dl->AddText(ImVec2(p0.x + 11.0f, p0.y + 9.0f), IM_COL32(236, 240, 248, 255), badge);

    dl->PopClipRect();
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(colors.border), 4.0f, 0, 1.0f);
    ImGui::Dummy(ImVec2(w, preview_h));
}

} // namespace

void draw_export_studio_workspace(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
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

    if (ImGui::Begin("##MMEP_ExportStudioWorkspace", nullptr, flags)) {
        const bool busy = state.is_job_running();
        const bool non_stream_busy = busy && !state.is_streaming_3d_running();
        const ExportEstimate est = state.estimate_current_export();

        // Верхняя шапка студии экспорта
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
        if (ImGui::BeginChild("##ExpStudioHeader", ImVec2(-1.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            const ImVec2 ipos = ImGui::GetCursorScreenPos();
            draw_ui_icon(ImGui::GetWindowDrawList(), ImVec2(ipos.x, ipos.y + 2.0f), 22.0f,
                         UiIcon::ExportOut, ImGui::ColorConvertFloat4ToU32(colors.accent));
            ImGui::Dummy(ImVec2(26.0f, 22.0f));
            ImGui::SameLine(0.0f, 6.0f);
            if (state.fonts.heading != nullptr) ImGui::PushFont(state.fonts.heading);
            ImGui::TextUnformatted("Студия экспорта 3D и схематик");
            if (state.fonts.heading != nullptr) ImGui::PopFont();
            ImGui::SameLine(0.0f, 14.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("glTF 2.0 (.glb)  •  Wavefront OBJ + MTL  •  Sponge Schematic (.schem v2)  •  4K/8K HD PNG");

            ImGui::SameLine();
            const float back_w = 185.0f;
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 10.0f, ImGui::GetWindowContentRegionMax().x - back_w));
            if (draw_icon_small_button(UiIcon::Cube3D, "Вернуться во вьюпорт", colors, false)) {
                state.set_studio_workspace(StudioWorkspace::Editing);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Spacing();

        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float right_w = std::clamp(avail_w * 0.35f, 320.0f, 480.0f);
        const float left_w = std::max(380.0f, avail_w - right_w - 12.0f);

        // =====================================================================
        // ЛЕВАЯ ЧАСТЬ: 2-колоночные карточки параметров экспорта
        // =====================================================================
        ImGui::BeginDisabled(non_stream_busy);
        if (ImGui::BeginChild("##ExpStudioLeftScroll", ImVec2(left_w, 0.0f), ImGuiChildFlags_None)) {
            const float col_w = std::max(240.0f, (ImGui::GetContentRegionAvail().x - 10.0f) * 0.5f);

            // Карточка 1: Формат, Пресет и Область
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
            if (ImGui::BeginChild("##ExpCardFormat", ImVec2(col_w, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::SeparatorText("Формат и Пресет");
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::BeginCombo("##StudioExpPreset", export_preset_label(state.export_preset).data())) {
                    constexpr ExportPreset kPresets[] = {
                        ExportPreset::BlenderGlb,
                        ExportPreset::BlenderObj,
                        ExportPreset::MineImatorSchem,
                        ExportPreset::ModpackFullGlb,
                    };
                    for (const auto p : kPresets) {
                        const bool sel = (state.export_preset == p);
                        if (ImGui::Selectable(export_preset_label(p).data(), sel)) {
                            state.apply_export_preset(p);
                        }
                        if (sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                ImGui::Spacing();
                const float fmt_btn_w = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
                if (draw_icon_button(UiIcon::Cube3D, "GLB", colors, state.export_format == ExportFormat::Glb, ImVec2(fmt_btn_w, 28.0f))) {
                    state.export_format = ExportFormat::Glb;
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (draw_icon_button(UiIcon::Cube3D, "OBJ + MTL", colors, state.export_format == ExportFormat::Obj, ImVec2(fmt_btn_w, 28.0f))) {
                    state.export_format = ExportFormat::Obj;
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (draw_icon_button(UiIcon::Layers, ".schem v2", colors, state.export_format == ExportFormat::SchemV2, ImVec2(-1.0f, 28.0f))) {
                    state.export_format = ExportFormat::SchemV2;
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Область и Разбиение на тайлы");
                int min_a[3] = {state.selection_min.x, state.selection_min.y, state.selection_min.z};
                int max_a[3] = {state.selection_max.x, state.selection_max.y, state.selection_max.z};
                if (ImGui::DragInt3("Мин X Y Z##ExpMin", min_a, 1.0f)) {
                    state.selection_min = {min_a[0], min_a[1], min_a[2]};
                    state.mark_session_modified();
                }
                if (ImGui::DragInt3("Макс X Y Z##ExpMax", max_a, 1.0f)) {
                    state.selection_max = {max_a[0], max_a[1], max_a[2]};
                    state.mark_session_modified();
                }
                if (ImGui::SmallButton("Авто Y")) {
                    state.autofit_selection_y_to_blocks();
                    state.mark_session_modified();
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Вокруг камеры 64×64")) {
                    const double cx = (state.viewport_mode == ViewportMode::Map2D)
                        ? state.map_2d_view.center_x
                        : (state.camera.is_ortho() ? state.camera.iso_target().x : state.camera.position().x);
                    const double cz = (state.viewport_mode == ViewportMode::Map2D)
                        ? state.map_2d_view.center_z
                        : (state.camera.is_ortho() ? state.camera.iso_target().z : state.camera.position().z);
                    const auto bx = static_cast<std::int32_t>(std::floor(cx));
                    const auto bz = static_cast<std::int32_t>(std::floor(cz));
                    state.selection_min = {bx - 32, state.world_bounds_min_y, bz - 32};
                    state.selection_max = {bx + 31, state.world_bounds_max_y, bz + 31};
                    state.autofit_selection_y_to_blocks();
                    state.mark_session_modified();
                }
                if (state.has_loaded_3d_bounds) {
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("Вся 3D-сцена")) {
                        state.selection_min = state.loaded_3d_min;
                        state.selection_max = state.loaded_3d_max;
                        state.mark_session_modified();
                    }
                }

                if (state.export_format != ExportFormat::SchemV2) {
                    ImGui::Spacing();
                    ImGui::Checkbox("Разбить большую карту на тайлы (.glb/.obj)##ExpSplitTiles", &state.export_split_tiles);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Экспортирует гигантские зоны по частям (имя_x0_z0.glb) без нехватки RAM в Blender");
                    }
                    if (state.export_split_tiles) {
                        ImGui::TextDisabled("Размер тайла (в чанках):");
                        for (const int tc : {8, 16, 32}) {
                            ImGui::SameLine(0.0f, 4.0f);
                            char lbl[24];
                            std::snprintf(lbl, sizeof(lbl), "%d×%d##TileSz%d", tc, tc, tc);
                            const bool act = (state.export_tile_chunks == tc);
                            if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                            if (ImGui::SmallButton(lbl)) {
                                state.export_tile_chunks = tc;
                            }
                            if (act) ImGui::PopStyleColor();
                        }
                        ImGui::TextDisabled("Будет создано тайлов: %d×%d (%d шт.)", est.tiles_x, est.tiles_z, est.total_tiles);
                    }
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            ImGui::SameLine(0.0f, 10.0f);

            // Карточка 2: Масштаб, Оси и Оптимизация геометрии
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
            if (ImGui::BeginChild("##ExpCardGeom", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                if (state.export_format != ExportFormat::SchemV2) {
                    ImGui::SeparatorText("Масштаб и Ориентация");
                    float& sc = (state.export_format == ExportFormat::Glb) ? state.glb_options.scale : state.obj_options.scale;
                    int& rot_y = (state.export_format == ExportFormat::Glb) ? state.glb_options.rotate_y_turns : state.obj_options.rotate_y_turns;
                    bool& z_up = (state.export_format == ExportFormat::Glb) ? state.glb_options.up_axis_z : state.obj_options.up_axis_z;

                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::DragFloat("##ExpScale", &sc, 0.02f, 0.001f, 100.0f, "1 блок = %.3f м");
                    if (ImGui::SmallButton("1.0 м (Blender)")) sc = 1.0f;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("0.1 м")) sc = 0.1f;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("1/16 м")) sc = 0.0625f;

                    ImGui::Spacing();
                    ImGui::TextDisabled("Ось вверх:");
                    ImGui::SameLine(0.0f, 6.0f);
                    if (ImGui::RadioButton("Y-Up (glTF/Blender)", !z_up)) z_up = false;
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::RadioButton("Z-Up (CAD)", z_up)) z_up = true;

                    ImGui::TextDisabled("Поворот:");
                    static constexpr const char* kRotLbls[4] = {"0°", "90°", "180°", "270°"};
                    for (int t = 0; t < 4; ++t) {
                        ImGui::SameLine(0.0f, 4.0f);
                        const bool act = (rot_y == t);
                        if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                        if (ImGui::SmallButton(kRotLbls[t])) rot_y = t;
                        if (act) ImGui::PopStyleColor();
                    }
                    ImGui::Checkbox("Центрировать XZ в (0, 0, 0)", &state.mesh_options.center_xz_origin);

                    ImGui::Spacing();
                    ImGui::SeparatorText("Геометрия и Сущности");
                    ImGui::Checkbox("Отсекать скрытые грани (Face Culling)", &state.mesh_options.face_culling);
                    ImGui::Checkbox("Скрывать закрытые пещеры (Cull Caves)", &state.mesh_options.cull_caves);
                    ImGui::Checkbox("Только поверхность (Surface-Only)", &state.mesh_options.surface_only);
                    ImGui::Checkbox("Упростить листву (Solid Leaves, меньше полигонов)", &state.mesh_options.solid_leaves);
                    ImGui::Checkbox("Включать сущности (картины, рамки, лодки, стойки, вагонетки)", &state.mesh_options.include_entities);
                    ImGui::Checkbox("Включать жидкости (вода/лава)", &state.mesh_options.include_fluids);
                    ImGui::Checkbox("Прокси-кубы для неизвестных блоков", &state.mesh_options.emit_missing_cubes);
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::SliderInt("##StudioBiomeBlend", &state.mesh_options.biome_blend_radius, 0, 4, "Сглаживание биомов: %d");
                } else {
                    ImGui::SeparatorText("Параметры Sponge Schematic v2 (.schem)");
                    ImGui::Checkbox("Только ванильные блоки (пропускать моды)", &state.schem_options.vanilla_only);
                    ImGui::Checkbox("Включать BlockEntities (сундуки/таблички)", &state.schem_options.include_block_entities);
                    ImGui::Spacing();
                    ImGui::TextDisabled("Внутреннее имя схематики:");
                    ImGui::SetNextItemWidth(-1.0f);
                    input_text_exp("##StudioSchemName", state.schem_options.schematic_name);
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            ImGui::Spacing();

            // Карточка 3: Материалы, Форматные опции и Стек ресурспаков (с pack.png!)
            if (state.export_format != ExportFormat::SchemV2) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
                if (ImGui::BeginChild("##ExpCardTextures", ImVec2(-1.0f, 0.0f),
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    if (state.export_format == ExportFormat::Glb) {
                        ImGui::SeparatorText("Материалы и Атлас glTF 2.0 (.glb)");
                        ImGui::Checkbox("Встроить текстурный атлас в .glb", &state.glb_options.embed_textures);
                        ImGui::SameLine(0.0f, 14.0f);
                        ImGui::Checkbox("Двусторонние прозрачные (листва/вода)", &state.glb_options.double_sided_transparent);
                        ImGui::SetNextItemWidth(240.0f);
                        ImGui::SliderInt("##StudioGlbGutter", &state.glb_options.atlas_gutter_px, 0, 8, "Отступ тайлов атласа: %d px");
                    } else {
                        ImGui::SeparatorText("Материалы и Текстуры Wavefront OBJ");
                        ImGui::Checkbox("Экспортировать PNG текстуры (textures/)", &state.obj_options.export_textures);
                        ImGui::SameLine(0.0f, 14.0f);
                        ImGui::Checkbox("Перевернуть V (UV Blender)", &state.obj_options.flip_v);
                        ImGui::Checkbox("Разделять группы по материалам (g <mat>)", &state.obj_options.split_groups_by_material);
                    }

                    ImGui::Spacing();
                    ImGui::SeparatorText("Активные ресурспаки (приоритет сверху вниз, как в Minecraft)");
                    if (draw_icon_small_button(UiIcon::Plus, "+ Добавить пак...", colors, true)) {
                        open_native_dialog(window, state, DialogAction::AddResourcePackFile);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth ресурспаки...", colors)) {
                        state.modrinth.project_type = mmep::net::ModrinthProjectType::ResourcePack;
                        state.mods_manager_tab = 4;
                        state.set_studio_workspace(StudioWorkspace::Resources);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::ResourcePack, "Менеджер ресурсов...", colors)) {
                        state.mods_manager_tab = 2;
                        state.set_studio_workspace(StudioWorkspace::Resources);
                    }

                    ImGui::Spacing();
                    int mv_lrp = -1, mv_lrp_d = 0;
                    int mv_grp = -1, mv_grp_d = 0;
                    if (ImGui::BeginChild("##ExpStudioRpList", ImVec2(-1.0f, 128.0f), ImGuiChildFlags_Borders)) {
                        auto draw_rp_row = [&](std::size_t idx, const auto& rp, bool is_local, std::size_t total) {
                            ImGui::PushID(static_cast<int>(idx + (is_local ? 6000 : 7000)));
                            bool en = rp.enabled;
                            if (ImGui::Checkbox("##en", &en)) {
                                if (is_local) state.set_local_resource_pack_enabled(idx, en);
                                else state.set_resource_pack_enabled(idx, en);
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            const ImTextureID icon_tex = state.thumbnails.get_pack_icon(rp.path);
                            if (icon_tex != 0) {
                                ImGui::Image(icon_tex, ImVec2(20.0f, 20.0f));
                            } else {
                                const ImVec2 ip = ImGui::GetCursorScreenPos();
                                draw_ui_icon(ImGui::GetWindowDrawList(), ImVec2(ip.x + 2.0f, ip.y + 2.0f), 16.0f,
                                             UiIcon::ResourcePack, ImGui::ColorConvertFloat4ToU32(en ? colors.accent : colors.text_muted));
                                ImGui::Dummy(ImVec2(20.0f, 20.0f));
                            }
                            ImGui::SameLine(0.0f, 6.0f);
                            ImGui::BeginDisabled(idx == 0);
                            if (ImGui::SmallButton("^")) {
                                if (is_local) { mv_lrp = static_cast<int>(idx); mv_lrp_d = -1; }
                                else { mv_grp = static_cast<int>(idx); mv_grp_d = -1; }
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 2.0f);
                            ImGui::BeginDisabled(idx + 1 >= total);
                            if (ImGui::SmallButton("v")) {
                                if (is_local) { mv_lrp = static_cast<int>(idx); mv_lrp_d = +1; }
                                else { mv_grp = static_cast<int>(idx); mv_grp_d = +1; }
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 6.0f);
                            if (is_local) {
                                ImGui::TextColored(en ? colors.accent_hover : colors.text_muted, "[Карта] %s", rp.display_name.c_str());
                            } else if (!en) {
                                ImGui::TextDisabled("%s", rp.display_name.c_str());
                            } else {
                                ImGui::TextUnformatted(rp.display_name.c_str());
                            }
                            ImGui::PopID();
                        };

                        for (std::size_t i = 0; i < state.local_resource_packs.size(); ++i) {
                            draw_rp_row(i, state.local_resource_packs[i], true, state.local_resource_packs.size());
                        }
                        for (std::size_t i = 0; i < state.asset_profile.resource_packs.size(); ++i) {
                            draw_rp_row(i, state.asset_profile.resource_packs[i], false, state.asset_profile.resource_packs.size());
                        }
                        if (state.local_resource_packs.empty() && state.asset_profile.resource_packs.empty()) {
                            ImGui::TextDisabled("Ресурспаки не подключены — используются текстуры из client.jar (настройка Ванилла/Programmer Art в разделе «Ресурсы»).");
                        }
                    }
                    ImGui::EndChild();
                    if (mv_lrp >= 0) state.move_local_resource_pack(static_cast<std::size_t>(mv_lrp), mv_lrp_d);
                    if (mv_grp >= 0) state.move_resource_pack(static_cast<std::size_t>(mv_grp), mv_grp_d);
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // Карточка 4: HD-Скриншот (.png)
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
            if (ImGui::BeginChild("##ExpCardHdPng", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::SeparatorText("HD-скриншот сцены (4K / 8K PNG)");
                static constexpr std::uint32_t kResW[] = {1920, 2560, 3840, 4096, 7680};
                static constexpr std::uint32_t kResH[] = {1080, 1440, 2160, 4096, 4320};
                static constexpr const char* kResLbl[] = {"1080p", "2K", "4K 16:9", "4K 1:1", "8K"};
                for (int r = 0; r < 5; ++r) {
                    if (r > 0) ImGui::SameLine(0.0f, 4.0f);
                    const bool act = (state.hd_screenshot.width == kResW[r] && state.hd_screenshot.height == kResH[r]);
                    if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                    if (ImGui::SmallButton(kResLbl[r])) {
                        state.hd_screenshot.width = kResW[r];
                        state.hd_screenshot.height = kResH[r];
                    }
                    if (act) ImGui::PopStyleColor();
                }
                ImGui::SameLine(0.0f, 12.0f);
                ImGui::Checkbox("Прозрачный фон (Alpha=0)", &state.hd_screenshot.transparent_bg);
                ImGui::Spacing();
                if (draw_icon_small_button(UiIcon::FrameCrop, "Предпросмотр кадра во вьюпорте", colors)) {
                    state.set_studio_workspace(StudioWorkspace::Editing);
                    state.preview_hd_screenshot_camera(renderer);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_small_button(UiIcon::ExportOut, "Сохранить HD PNG...", colors, true)) {
                    open_native_dialog(window, state, DialogAction::ExportIndevPng);
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 12.0f);

        // =====================================================================
        // ПРАВАЯ ЧАСТЬ: 2D-превью области + Живой калькулятор размера + Кнопка Экспорта
        // =====================================================================
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##ExpStudioRightPreview", ImVec2(right_w, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::SeparatorText("Предпросмотр области экспорта");
            const float prev_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.42f, 180.0f, 320.0f);
            draw_export_2d_preview(state, renderer, colors, est, prev_h);

            ImGui::Spacing();
            ImGui::SeparatorText("Прогноз экспорта (до запуска)");
            if (ImGui::BeginTable("##ExpEstTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("K", ImGuiTableColumnFlags_WidthFixed, 148.0f);
                ImGui::TableSetupColumn("V", ImGuiTableColumnFlags_WidthStretch);
                auto row = [&](const char* k, const std::string& v, ImVec4 col = ImVec4(0, 0, 0, 0)) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextDisabled("%s", k);
                    ImGui::TableSetColumnIndex(1);
                    if (state.fonts.mono != nullptr) ImGui::PushFont(state.fonts.mono);
                    if (col.w > 0.0f) ImGui::TextColored(col, "%s", v.c_str());
                    else ImGui::TextUnformatted(v.c_str());
                    if (state.fonts.mono != nullptr) ImGui::PopFont();
                };
                row("Размер (X×Y×Z)",
                    std::to_string(est.width) + " × " + std::to_string(est.height) + " × " + std::to_string(est.length));
                row("Охват чанков", std::to_string(est.chunks_count) + " ч.");
                if (state.export_format != ExportFormat::SchemV2) {
                    row("Оценка геометрии", format_tris_ru(est.estimated_triangles),
                        est.is_huge_warning ? colors.status_warn : colors.text_primary);
                }
                row("Оценка размера файла", format_bytes_ru(est.estimated_bytes), colors.accent_hover);
                if (state.export_split_tiles && state.export_format != ExportFormat::SchemV2) {
                    row("Тайлы на выходе",
                        std::to_string(est.tiles_x) + "×" + std::to_string(est.tiles_z) +
                            " (" + std::to_string(est.total_tiles) + " файлов)");
                }
                ImGui::EndTable();
            }

            if (est.is_huge_warning && !state.export_split_tiles) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.28f, 0.20f, 0.10f, 0.92f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
                if (ImGui::BeginChild("##ExpHugeWarn", ImVec2(-1.0f, 0.0f),
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    ImGui::TextColored(colors.status_warn, "Очень большая область для одного файла!");
                    ImGui::TextWrapped("Включите разбиение на тайлы или «Только поверхность», чтобы Blender не тормозил.");
                    if (ImGui::SmallButton("Включить тайлы 16×16 + Поверхность")) {
                        state.export_split_tiles = true;
                        state.export_tile_chunks = 16;
                        state.mesh_options.surface_only = true;
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // Прогресс выполняющегося экспорта
            if (non_stream_busy) {
                std::string stg;
                std::size_t pd = 0, pt = 1;
                {
                    std::lock_guard lock(state.job.mutex);
                    stg = state.job.stage;
                    pd = state.job.progress_done;
                    pt = std::max<std::size_t>(1, state.job.progress_total);
                }
                ImGui::Spacing();
                ImGui::TextColored(colors.accent, "%s", stg.c_str());
                ImGui::ProgressBar(static_cast<float>(pd) / static_cast<float>(pt), ImVec2(-1.0f, 0.0f));
                if (draw_icon_button(UiIcon::Stop, "Отменить экспорт", colors, false, ImVec2(-1.0f, 26.0f))) {
                    state.cancel_background_job();
                }
            }

            ImGui::Spacing();
            ImGui::BeginDisabled(state.session == nullptr || non_stream_busy);
            if (state.export_format != ExportFormat::SchemV2) {
                if (draw_icon_button(UiIcon::Refresh, "Точный расчёт меша и статистики", colors, false, ImVec2(-1.0f, 28.0f))) {
                    state.start_mesh_preview_job();
                }
                ImGui::Spacing();
            }
            const char* cta_lbl = state.export_split_tiles && state.export_format != ExportFormat::SchemV2
                ? "Экспортировать по тайлам..."
                : "Экспортировать в файл...";
            if (draw_icon_button(UiIcon::ExportOut, cta_lbl, colors, true, ImVec2(-1.0f, 38.0f))) {
                open_native_dialog(window, state, DialogAction::ExportOutputFile);
            }
            ImGui::EndDisabled();

            // Последний результат
            std::string last_sum;
            {
                std::lock_guard lock(state.job.mutex);
                last_sum = state.job.last_export_summary;
            }
            if (!last_sum.empty()) {
                ImGui::Spacing();
                ImGui::SeparatorText("Последний экспорт");
                ImGui::TextColored(colors.status_ok, "%s", last_sum.c_str());
                if (!state.last_export_path.empty()) {
                    if (draw_icon_small_button(UiIcon::Folder, "Открыть папку экспорта", colors)) {
                        const auto pdir = state.last_export_path.parent_path();
                        const std::string url = "file://" + mmep::io::path_to_utf8(pdir);
                        (void)SDL_OpenURL(url.c_str());
                    }
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

} // namespace mmep::desktop
