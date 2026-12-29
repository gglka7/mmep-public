// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_export_studio.hpp"

#include "ui_icons.hpp"
#include "ui_layout.hpp"
#include "ui_layout_internal.hpp"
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
        ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
        if (pio.DrawCallback_SetSamplerNearest != nullptr) {
            dl->AddCallback(pio.DrawCallback_SetSamplerNearest, nullptr);
        }
        dl->AddImage(tid, mp0, mp1);
        if (pio.DrawCallback_SetSamplerLinear != nullptr) {
            dl->AddCallback(pio.DrawCallback_SetSamplerLinear, nullptr);
        }
    } else if (state.session != nullptr) {
        // Авто-запуск построения 2D-карты, если пользователь открыл Студию экспорта до загрузки 2D-карты (фикс 3/4.png)
        if (!state.is_map_job_running() && !state.is_job_running() && !state.world_existing_chunks.empty()) {
            state.start_map_2d_job();
        }
        const char* msg = state.is_map_job_running()
            ? "Построение 2D-карты предпросмотра..."
            : "2D-карта ещё не построена";
        const ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(
            ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (preview_h - ts.y) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            msg);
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

// Интерактивный живой Vulkan 3D / 2.5D предпросмотр внутри Студии экспорта
void draw_export_live_3d_preview(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ExportEstimate& est,
    bool isometric_mode,
    float preview_h) {
    const float w = std::max(240.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + preview_h);
    const ImGuiIO& io = ImGui::GetIO();

    // Синхронизируем режим рендерера и размеры offscreen target под область превью
    // (сохраняем TopDownOrtho3D при выборе ортографического режима «Сверху»!)
    const bool mode_ok = isometric_mode
        ? (state.viewport_mode == ViewportMode::IsometricIndev ||
           state.viewport_mode == ViewportMode::TopDownOrtho3D)
        : (state.viewport_mode == ViewportMode::Perspective3D);
    if (!mode_ok) {
        const ViewportMode target_vp = isometric_mode ? ViewportMode::IsometricIndev : ViewportMode::Perspective3D;
        state.set_viewport_mode(target_vp);
        const auto [lo, hi] = state.normalized_selection();
        if (isometric_mode) {
            state.camera.fit_box_ortho(lo, hi, w / std::max(1.0f, preview_h), 1.15);
        } else {
            state.focus_camera_on_selection();
        }
    }
    const float dpi = std::max(1.0f, io.DisplayFramebufferScale.x);
    state.viewport_px_w = static_cast<std::uint32_t>(std::clamp(w * dpi, 128.0f, 4096.0f));
    state.viewport_px_h = static_cast<std::uint32_t>(std::clamp(preview_h * dpi, 128.0f, 4096.0f));
    state.viewport_center_x = p0.x + w * 0.5f;
    state.viewport_center_y = p0.y + preview_h * 0.5f;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, p1, true);
    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(colors.bg_canvas), 4.0f);

    if (state.has_loaded_3d_scene && renderer.color_texture() != nullptr) {
        const auto tex_id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(renderer.color_texture()));
        dl->AddImage(tex_id, p0, p1);
    } else {
        const char* msg = "3D-сцена ещё не загружена — нажмите «Загрузить 3D» выше";
        const ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(
            ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (preview_h - ts.y) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(colors.text_muted),
            msg);
    }

    // Бейдж области и управления
    char badge[112];
    if (state.export_split_tiles && state.export_format != ExportFormat::SchemV2) {
        std::snprintf(badge, sizeof(badge), "%s  |  %lld×%lld×%lld  |  Тайлы %d×%d (%d)",
                      isometric_mode ? "2.5D" : "3D",
                      static_cast<long long>(est.width),
                      static_cast<long long>(est.height),
                      static_cast<long long>(est.length),
                      est.tiles_x, est.tiles_z, est.total_tiles);
    } else {
        std::snprintf(badge, sizeof(badge), "%s  |  %lld×%lld×%lld  |  %lld ч.",
                      isometric_mode ? "2.5D" : "3D",
                      static_cast<long long>(est.width),
                      static_cast<long long>(est.height),
                      static_cast<long long>(est.length),
                      static_cast<long long>(est.chunks_count));
    }
    const ImVec2 bts = ImGui::CalcTextSize(badge);
    dl->AddRectFilled(ImVec2(p0.x + 6.0f, p0.y + 6.0f), ImVec2(p0.x + 16.0f + bts.x, p0.y + 12.0f + bts.y),
                      IM_COL32(14, 16, 22, 215), 3.0f);
    dl->AddText(ImVec2(p0.x + 11.0f, p0.y + 9.0f), IM_COL32(236, 240, 248, 255), badge);

    const char* hint = isometric_mode
        ? "ПКМ: панорама • Колесо: зум • Q/E: поворот 90°"
        : "ПКМ: вращение • СКМ: панорама • WASD/Колесо: полёт";
    const ImVec2 hts = ImGui::CalcTextSize(hint);
    dl->AddRectFilled(ImVec2(p0.x + 6.0f, p1.y - hts.y - 10.0f), ImVec2(p0.x + 14.0f + hts.x, p1.y - 4.0f),
                      IM_COL32(14, 16, 22, 188), 3.0f);
    dl->AddText(ImVec2(p0.x + 10.0f, p1.y - hts.y - 7.0f), IM_COL32(200, 208, 222, 245), hint);

    dl->PopClipRect();
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(colors.border), 4.0f, 0, 1.0f);

    // Интерактивный ввод камеры прямо в полотне превью!
    ImGui::InvisibleButton("##ExpLive3DPreviewCanvas", ImVec2(w, preview_h),
                           ImGuiButtonFlags_MouseButtonLeft |
                           ImGuiButtonFlags_MouseButtonRight |
                           ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        state.viewport_dragging_rmb = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        state.viewport_dragging_rmb = false;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        state.viewport_dragging_mmb = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
        state.viewport_dragging_mmb = false;
    }

    const double dx = state.relative_mouse_active ? state.relative_mouse_dx : static_cast<double>(io.MouseDelta.x);
    const double dy = state.relative_mouse_active ? state.relative_mouse_dy : static_cast<double>(io.MouseDelta.y);
    if (state.viewport_dragging_rmb && (std::fabs(dx) > 1e-4 || std::fabs(dy) > 1e-4)) {
        if (isometric_mode) {
            state.camera.pan_screen(dx, dy, preview_h);
        } else {
            state.camera.look_delta(dx * 0.22, -dy * 0.22);
        }
        state.camera_interaction_active = true;
    }
    if (state.viewport_dragging_mmb && (std::fabs(dx) > 1e-4 || std::fabs(dy) > 1e-4)) {
        if (isometric_mode) {
            state.camera.pan_screen(dx, dy, preview_h);
        } else {
            const double pan_k = std::max(0.08, static_cast<double>(state.camera_speed) * 0.008);
            state.camera.move_local(0.0, -dx * pan_k, dy * pan_k);
        }
        state.camera_interaction_active = true;
    }
    if ((hovered || state.relative_mouse_active) && std::fabs(io.MouseWheel) > 1e-4f) {
        if (isometric_mode) {
            state.camera.zoom_ortho(static_cast<double>(io.MouseWheel));
        } else {
            state.camera.move_local(static_cast<double>(io.MouseWheel) * std::max(2.0, static_cast<double>(state.camera_speed) * 0.12), 0.0, 0.0);
        }
        state.camera_interaction_active = true;
    }
    if ((hovered || active || state.viewport_dragging_rmb) && !io.WantTextInput) {
        if (isometric_mode) {
            if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
                state.camera.rotate_iso_90(-1);
                state.camera_interaction_active = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) {
                state.camera.rotate_iso_90(+1);
                state.camera_interaction_active = true;
            }
        } else {
            const double dt = std::clamp(static_cast<double>(io.DeltaTime), 0.001, 0.05);
            const double spd = static_cast<double>(state.camera_speed) * (io.KeyShift ? 3.0 : 1.0);
            double f = 0.0, r = 0.0, u = 0.0;
            if (ImGui::IsKeyDown(ImGuiKey_W)) f += 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_S)) f -= 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_D)) r += 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_A)) r -= 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_E) || ImGui::IsKeyDown(ImGuiKey_Space)) u += 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_Q) || ImGui::IsKeyDown(ImGuiKey_C)) u -= 1.0;
            if (f != 0.0 || r != 0.0 || u != 0.0) {
                state.camera.move_local(f * spd * dt, r * spd * dt, u * spd * dt);
                state.camera_interaction_active = true;
            }
        }
    }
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
        const float right_w = std::clamp(avail_w * 0.42f, 380.0f, 620.0f);
        const float left_w = std::max(380.0f, avail_w - right_w - 12.0f);

        // =====================================================================
        // ЛЕВАЯ ЧАСТЬ: 2 независимые вертикальные колонки карточек (ноль пустых разрывов!)
        // =====================================================================
        ImGui::BeginDisabled(non_stream_busy);
        if (ImGui::BeginChild("##ExpStudioLeftScroll", ImVec2(left_w, 0.0f), ImGuiChildFlags_None)) {
            const float col_w = std::max(240.0f, (ImGui::GetContentRegionAvail().x - 10.0f) * 0.5f);

            // --- ЛЕВАЯ КОЛОНКА: Формат/Область + Материалы/Ресурспаки ---
            ImGui::BeginGroup();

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
                if (ImGui::SmallButton("+16 бл.")) {
                    auto [lo, hi] = state.normalized_selection();
                    state.selection_min = {lo.x - 16, lo.y, lo.z - 16};
                    state.selection_max = {hi.x + 16, hi.y, hi.z + 16};
                    state.mark_session_modified();
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("-16 бл.")) {
                    auto [lo, hi] = state.normalized_selection();
                    if (hi.x - lo.x > 32 && hi.z - lo.z > 32) {
                        state.selection_min = {lo.x + 16, lo.y, lo.z + 16};
                        state.selection_max = {hi.x - 16, hi.y, hi.z - 16};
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
                        for (const int tc : {4, 8, 16, 32}) {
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

            // Карточка 3 (в левой колонке сразу под Областью — ноль пустоты!)
            if (state.export_format != ExportFormat::SchemV2) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
                if (ImGui::BeginChild("##ExpCardTextures", ImVec2(col_w, 0.0f),
                                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                    if (state.export_format == ExportFormat::Glb) {
                        ImGui::SeparatorText("Материалы и Текстуры glTF 2.0 (.glb)");
                        static constexpr const char* kTexModes[] = {
                            "Атлас (Atlas — 1 общий файл)",
                            "Отдельные PNG (Individual PNGs)",
                            "Сплошные цвета (Solid Colors)",
                        };
                        int tm = static_cast<int>(state.glb_options.texture_mode);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::Combo("##StudioGlbTexMode", &tm, kTexModes, 3)) {
                            state.glb_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(tm);
                            state.mark_session_modified();
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip(
                                "Режим текстур в стиле Mineways:\n"
                                "• Атлас — упаковать все текстуры в 1 PNG-атлас (быстро в Blender/EEVEE)\n"
                                "• Отдельные PNG — отдельный PNG на каждую текстуру (удобно для тонкой настройки)\n"
                                "• Сплошные цвета — без текстур, только средний цвет каждого материала");
                        }
                        if (state.glb_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors) {
                            const char* embed_lbl = (state.glb_options.texture_mode == mmep::exporter::TextureExportMode::Atlas)
                                ? "Встроить текстурный атлас в .glb"
                                : "Встроить отдельные PNG в .glb (иначе textures/)";
                            ImGui::Checkbox(embed_lbl, &state.glb_options.embed_textures);
                        } else {
                            ImGui::TextDisabled("Без PNG-текстур: используется средний цвет (baseColorFactor).");
                        }
                        ImGui::Checkbox("Двусторонние прозрачные (листва/вода)", &state.glb_options.double_sided_transparent);
                        if (state.glb_options.texture_mode == mmep::exporter::TextureExportMode::Atlas) {
                            ImGui::SetNextItemWidth(-1.0f);
                            ImGui::SliderInt("##StudioGlbGutter", &state.glb_options.atlas_gutter_px, 0, 8, "Отступ тайлов атласа: %d px");
                        }
                    } else {
                        ImGui::SeparatorText("Материалы и Текстуры Wavefront OBJ");
                        static constexpr const char* kTexModes[] = {
                            "Атлас (Atlas — <имя>_atlas.png)",
                            "Отдельные PNG (textures/*.png)",
                            "Сплошные цвета (Solid Colors)",
                        };
                        int tm = static_cast<int>(state.obj_options.texture_mode);
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::Combo("##StudioObjTexMode", &tm, kTexModes, 3)) {
                            state.obj_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(tm);
                            state.obj_options.export_textures =
                                (state.obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
                            state.mark_session_modified();
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip(
                                "Режим текстур в стиле Mineways:\n"
                                "• Атлас — единый PNG-атлас с запечёнными оттенками биомов\n"
                                "• Отдельные PNG — по файлу в textures/ для каждого материала\n"
                                "• Сплошные цвета — только цвета Kd в .mtl без PNG");
                        }
                        if (state.obj_options.texture_mode == mmep::exporter::TextureExportMode::Atlas) {
                            ImGui::SetNextItemWidth(-1.0f);
                            ImGui::SliderInt("##StudioObjGutter", &state.obj_options.atlas_gutter_px, 0, 8, "Отступ тайлов атласа: %d px");
                        }
                        if (state.obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors) {
                            ImGui::Checkbox("Перевернуть V (UV Blender)", &state.obj_options.flip_v);
                        } else {
                            ImGui::TextDisabled("Без PNG-текстур: используются сплошные цвета Kd в .mtl.");
                        }
                    }

                    ImGui::Spacing();
                    ImGui::SeparatorText("Активные ресурспаки (приоритет сверху вниз)");
                    if (draw_icon_small_button(UiIcon::Plus, "+ Пак...", colors, true)) {
                        open_native_dialog(window, state, DialogAction::AddResourcePackFile);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::DownloadCloud, "Modrinth паки", colors)) {
                        state.open_modrinth_for_resource_packs(state.session != nullptr);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_small_button(UiIcon::ResourcePack, "Менеджер", colors)) {
                        state.set_studio_workspace(StudioWorkspace::Resources, 2);
                    }

                    ImGui::Spacing();
                    int mv_lrp = -1, mv_lrp_d = 0;
                    int mv_grp = -1, mv_grp_d = 0;
                    if (ImGui::BeginChild("##ExpStudioRpList", ImVec2(-1.0f, 118.0f), ImGuiChildFlags_Borders)) {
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
                        if (!state.session_isolate_global_assets) {
                            for (std::size_t i = 0; i < state.asset_profile.resource_packs.size(); ++i) {
                                draw_rp_row(i, state.asset_profile.resource_packs[i], false, state.asset_profile.resource_packs.size());
                            }
                        } else if (!state.asset_profile.resource_packs.empty()) {
                            ImGui::TextDisabled("Глобальные ресурспаки скрыты (включена изоляция вкладки).");
                        }
                        if (state.local_resource_packs.empty() &&
                            (state.session_isolate_global_assets || state.asset_profile.resource_packs.empty())) {
                            ImGui::TextWrapped("Ресурспаки не подключены — используются текстуры из client.jar.");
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
            ImGui::EndGroup();

            ImGui::SameLine(0.0f, 10.0f);

            // --- ПРАВАЯ КОЛОНКА: Масштаб/Геометрия + HD-скриншот ---
            ImGui::BeginGroup();

            // Карточка 2: Масштаб, Оси и Оптимизация геометрии
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
            if (ImGui::BeginChild("##ExpCardGeom", ImVec2(col_w, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                if (state.export_format != ExportFormat::SchemV2) {
                    ImGui::SeparatorText("Масштаб, Оси и Разбиение геометрии");
                    float& sc = (state.export_format == ExportFormat::Glb) ? state.glb_options.scale : state.obj_options.scale;
                    int& rot_y = (state.export_format == ExportFormat::Glb) ? state.glb_options.rotate_y_turns : state.obj_options.rotate_y_turns;
                    bool& z_up = (state.export_format == ExportFormat::Glb) ? state.glb_options.up_axis_z : state.obj_options.up_axis_z;
                    auto& split_mode = (state.export_format == ExportFormat::Glb)
                        ? state.glb_options.split_mode
                        : state.obj_options.split_mode;

                    static constexpr const char* kSplitModes[] = {
                        "Разбиение: Монолитный (Monolithic)",
                        "Разбиение: По материалам (Split by Material)",
                        "Разбиение: По типам блоков (Split by Block Type)",
                    };
                    int sm = static_cast<int>(split_mode);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::Combo("##StudioSplitMode", &sm, kSplitModes, 3)) {
                        split_mode = static_cast<mmep::exporter::GeometrySplitMode>(sm);
                        if (state.export_format == ExportFormat::Obj) {
                            state.obj_options.split_groups_by_material =
                                (split_mode == mmep::exporter::GeometrySplitMode::SplitByMaterial);
                        }
                        state.mark_session_modified();
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(
                            "Режим разбиения объектов в стиле Mineways:\n"
                            "• Монолитный — единая сетка мира (минимум объектов в Outliner)\n"
                            "• По материалам — отдельный объект/узел на каждую текстуру/материал\n"
                            "• По типам блоков — отдельный объект на каждый ID блока (minecraft:stone, oak_planks...)");
                    }

                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::DragFloat("##ExpScale", &sc, 0.02f, 0.001f, 100.0f, "1 блок = %.3f м", ImGuiSliderFlags_AlwaysClamp)) {
                        state.mark_session_modified();
                    }
                    if (ImGui::SmallButton("1.0 м (Blender)")) { sc = 1.0f; state.mark_session_modified(); }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("0.1 м")) { sc = 0.1f; state.mark_session_modified(); }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("1/16 м")) { sc = 0.0625f; state.mark_session_modified(); }

                    ImGui::Spacing();
                    ImGui::TextDisabled("Ось вверх:");
                    ImGui::SameLine(0.0f, 6.0f);
                    if (ImGui::RadioButton("Y-Up (по умолч.)", !z_up)) { z_up = false; state.mark_session_modified(); }
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::RadioButton("Z-Up (CAD)", z_up)) { z_up = true; state.mark_session_modified(); }

                    ImGui::TextDisabled("Поворот Y:");
                    static constexpr const char* kRotLbls[4] = {"0°", "90°", "180°", "270°"};
                    for (int t = 0; t < 4; ++t) {
                        ImGui::SameLine(0.0f, 4.0f);
                        const bool act = (rot_y == t);
                        if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                        if (ImGui::SmallButton(kRotLbls[t])) { rot_y = t; state.mark_session_modified(); }
                        if (act) ImGui::PopStyleColor();
                    }
                    ImGui::Checkbox("Центрировать XZ в (0, 0, 0)", &state.mesh_options.center_xz_origin);

                    ImGui::Spacing();
                    ImGui::SeparatorText("Геометрия, Оптимизация и Сущности");
                    ImGui::Checkbox("Отсекать скрытые грани (Face Culling)", &state.mesh_options.face_culling);
                    ImGui::Checkbox("Скрывать закрытые пещеры (Cull Caves)", &state.mesh_options.cull_caves);
                    ImGui::Checkbox("Только поверхность (Surface-Only)", &state.mesh_options.surface_only);
                    if (state.mesh_options.surface_only) {
                        ImGui::SetNextItemWidth(-1.0f);
                        ImGui::SliderInt("##StudioSurfDepth", &state.mesh_options.surface_margin_below, 2, 256, "Глубина обрывов: %d бл.");
                        state.mesh_options.surface_margin_below = std::clamp(state.mesh_options.surface_margin_below, 2, 384);
                    }
                    ImGui::Checkbox("Дедупликация 2-сторонних граней (без Z-fighting в Blender)", &state.export_deduplicate_double_sided);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Убирает двойные грани на траве/паутине/цепях/листве/сталактитах и устраняет мерцание в Blender (не влияет на 3D-вьюпорт MMEP).");
                    }
                    ImGui::Checkbox("Упростить листву (Solid Leaves, меньше полигонов)", &state.mesh_options.solid_leaves);
                    ImGui::Checkbox("Включать сущности (картины, рамки, лодки, стойки, вагонетки)", &state.mesh_options.include_entities);
                    ImGui::Checkbox("Включать Display Entities (block_display / item_display)", &state.mesh_options.include_display_entities);
                    if (state.mesh_options.include_display_entities) {
                        ImGui::Indent(14.0f);
                        ImGui::Checkbox("Отделить MMEP_DisplayEntities в отдельный узел", &state.mesh_options.separate_display_entities);
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Позволяет в Blender одним кликом скрыть/выделить тяжёлые 3D-декорации из block_display / item_display.");
                        }
                        ImGui::Unindent(14.0f);
                    }
                    ImGui::Checkbox("Включать жидкости (вода/лава)", &state.mesh_options.include_fluids);
                    ImGui::Checkbox("Включать барьеры (minecraft:barrier)", &state.mesh_options.show_barrier_blocks);
                    ImGui::Checkbox("Скрыть растения и траву", &state.mesh_options.hide_plants);
                    ImGui::Checkbox("X-Ray: скрыть камень и сланец", &state.mesh_options.hide_stone_and_deepslate);

                    // Режим обработки неизвестных / недокачанных блоков (включить / отделить / вырезать + подсветка)
                    {
                        static constexpr const char* kMissingModes[] = {
                            "Неизвестные блоки: прокси-кубы в общем меше",
                            "Неизвестные блоки: отделить (MMEP_Missing_Blocks)",
                            "Неизвестные блоки: вырезать из экспорта",
                        };
                        int mb_mode = static_cast<int>(state.mesh_options.missing_block_mode);
                        if (!state.mesh_options.emit_missing_cubes && mb_mode == 0) {
                            mb_mode = 2;
                        }
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::Combo("##StudioMissingMode", &mb_mode, kMissingModes, 3)) {
                            state.mesh_options.missing_block_mode = static_cast<mmep::mesher::MissingBlockMode>(mb_mode);
                            state.mesh_options.emit_missing_cubes = (mb_mode != 2);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip(
                                "Управление блоками без модели/мода:\n"
                                "• Прокси-кубы — оставить в общем меше\n"
                                "• Отделить — вынести в отдельный узел MMEP_Missing_Blocks (удобно скрывать в Blender)\n"
                                "• Вырезать — полностью убрать без дыр в соседних блоках!");
                        }
                        if (state.mesh_options.missing_block_mode != mmep::mesher::MissingBlockMode::Exclude &&
                            state.mesh_options.emit_missing_cubes) {
                            ImGui::Checkbox("Подсветить неизвестные блоки (яркая маджента)##ExpHlMiss", &state.mesh_options.highlight_missing_blocks);
                        }
                    }
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::SliderInt("##StudioBiomeBlend", &state.mesh_options.biome_blend_radius, 0, 7, "Сглаживание биомов: %d");

                    // Разделение анимируемых блоков на отдельные узлы Blender с пивотами + пространственная маска
                    ImGui::Spacing();
                    if (ImGui::CollapsingHeader("Анимируемые объекты для Blender###AnimSplitHdr")) {
                        auto& sp = state.mesh_options.animatable_split;
                        ImGui::Checkbox("Выносить в отдельные объекты с пивотами##AnimEn", &sp.enabled);
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip(
                                "Двери, люки, сундуки, калитки, рычаги и т.д. вырезаются из статичного мира\n"
                                "и экспортируются отдельными узлами Blender с правильным пивотом (петля/центр).");
                        }
                        if (sp.enabled) {
                            const auto [sel_lo, sel_hi] = state.normalized_selection();
                            static mmep::world::BlockPos s_last_anim_lo{};
                            static mmep::world::BlockPos s_last_anim_hi{};
                            static std::uint64_t s_last_anim_doc = 0;
                            const std::uint64_t cur_doc_id =
                                (state.active_doc_idx >= 0 &&
                                 state.active_doc_idx < static_cast<int>(state.open_docs.size()) &&
                                 state.open_docs[static_cast<std::size_t>(state.active_doc_idx)] != nullptr)
                                    ? state.open_docs[static_cast<std::size_t>(state.active_doc_idx)]->id
                                    : 0ULL;
                            if (state.export_animatable_counts_valid &&
                                (sel_lo.x != s_last_anim_lo.x || sel_lo.y != s_last_anim_lo.y || sel_lo.z != s_last_anim_lo.z ||
                                 sel_hi.x != s_last_anim_hi.x || sel_hi.y != s_last_anim_hi.y || sel_hi.z != s_last_anim_hi.z ||
                                 cur_doc_id != s_last_anim_doc)) {
                                state.export_animatable_counts_valid = false;
                            }
                            if (ImGui::SmallButton("Подсчитать в выделении##CountAnim")) {
                                if (state.session != nullptr) {
                                    state.export_animatable_counts = mmep::mesher::count_animatable_blocks_in_box(
                                        *state.session, sel_lo, sel_hi, sp);
                                    state.export_animatable_counts_valid = true;
                                    s_last_anim_lo = sel_lo;
                                    s_last_anim_hi = sel_hi;
                                    s_last_anim_doc = cur_doc_id;
                                }
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            if (ImGui::SmallButton("Все##AnimAll")) {
                                sp.doors = sp.trapdoors = sp.fence_gates = sp.chests = sp.pistons =
                                    sp.levers = sp.buttons = sp.pressure_plates = sp.signs =
                                    sp.banners = sp.heads = sp.bells = true;
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                            if (ImGui::SmallButton("Сброс##AnimNone")) {
                                sp.doors = sp.trapdoors = sp.fence_gates = sp.chests = sp.pistons =
                                    sp.levers = sp.buttons = sp.pressure_plates = sp.signs =
                                    sp.banners = sp.heads = sp.bells = false;
                            }

                            auto anim_chk = [&](const char* ru_lbl, mmep::mesher::AnimatableCategory cat, bool& flag) {
                                char buf[64];
                                if (state.export_animatable_counts_valid) {
                                    const auto it = state.export_animatable_counts.find(cat);
                                    const std::size_t cnt = (it != state.export_animatable_counts.end()) ? it->second : 0;
                                    std::snprintf(buf, sizeof(buf), "%s (%zu)##AnimC_%d", ru_lbl, cnt, static_cast<int>(cat));
                                } else {
                                    std::snprintf(buf, sizeof(buf), "%s##AnimC_%d", ru_lbl, static_cast<int>(cat));
                                }
                                ImGui::Checkbox(buf, &flag);
                            };

                            if (ImGui::BeginTable("##AnimCatGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Двери", mmep::mesher::AnimatableCategory::Door, sp.doors);
                                ImGui::TableSetColumnIndex(1); anim_chk("Люки", mmep::mesher::AnimatableCategory::Trapdoor, sp.trapdoors);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Калитки", mmep::mesher::AnimatableCategory::FenceGate, sp.fence_gates);
                                ImGui::TableSetColumnIndex(1); anim_chk("Сундуки", mmep::mesher::AnimatableCategory::Chest, sp.chests);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Рычаги", mmep::mesher::AnimatableCategory::Lever, sp.levers);
                                ImGui::TableSetColumnIndex(1); anim_chk("Поршни", mmep::mesher::AnimatableCategory::Piston, sp.pistons);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Кнопки", mmep::mesher::AnimatableCategory::Button, sp.buttons);
                                ImGui::TableSetColumnIndex(1); anim_chk("Плиты", mmep::mesher::AnimatableCategory::PressurePlate, sp.pressure_plates);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Таблички", mmep::mesher::AnimatableCategory::Sign, sp.signs);
                                ImGui::TableSetColumnIndex(1); anim_chk("Флаги", mmep::mesher::AnimatableCategory::Banner, sp.banners);
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); anim_chk("Головы", mmep::mesher::AnimatableCategory::Head, sp.heads);
                                ImGui::TableSetColumnIndex(1); anim_chk("Колокола", mmep::mesher::AnimatableCategory::Bell, sp.bells);
                                ImGui::EndTable();
                            }

                            ImGui::Spacing();
                            static constexpr const char* kMaskModes[] = {
                                "Маска: вся область экспорта",
                                "Маска: только внутри XYZ",
                                "Маска: исключить область XYZ",
                            };
                            ImGui::SetNextItemWidth(-1.0f);
                            ImGui::Combo("##AnimSpatialMaskMode", &sp.spatial_mask_mode, kMaskModes, 3);
                            if (sp.spatial_mask_mode != 0) {
                                int m_lo[3] = {sp.mask_min.x, sp.mask_min.y, sp.mask_min.z};
                                int m_hi[3] = {sp.mask_max.x, sp.mask_max.y, sp.mask_max.z};
                                ImGui::SetNextItemWidth(-1.0f);
                                if (ImGui::DragInt3("Min XYZ##AnimMaskMin", m_lo, 1.0f)) {
                                    sp.mask_min = {m_lo[0], m_lo[1], m_lo[2]};
                                }
                                ImGui::SetNextItemWidth(-1.0f);
                                if (ImGui::DragInt3("Max XYZ##AnimMaskMax", m_hi, 1.0f)) {
                                    sp.mask_max = {m_hi[0], m_hi[1], m_hi[2]};
                                }
                                if (ImGui::SmallButton("Взять XYZ из выделения##AnimMaskFromSel")) {
                                    sp.mask_min = sel_lo;
                                    sp.mask_max = sel_hi;
                                }
                            }
                            ImGui::SetNextItemWidth(-1.0f);
                            input_text_exp("##AnimIdFilter", sp.id_substring);
                            if (sp.id_substring.empty() && !ImGui::IsItemActive()) {
                                const ImVec2 r0 = ImGui::GetItemRectMin();
                                ImGui::GetWindowDrawList()->AddText(
                                    ImVec2(r0.x + 8.0f, r0.y + 4.0f),
                                    ImGui::ColorConvertFloat4ToU32(colors.text_muted),
                                    "Фильтр по ID (напр. oak_, iron_, copper_)...");
                            }
                            int max_objs = static_cast<int>(sp.max_separated_objects);
                            ImGui::SetNextItemWidth(-1.0f);
                            if (ImGui::SliderInt("##AnimMaxObjs", &max_objs, 64, 16384, "Лимит объектов: %d")) {
                                sp.max_separated_objects = static_cast<std::size_t>(std::clamp(max_objs, 64, 16384));
                            }
                        }
                    }
                } else {
                    ImGui::SeparatorText("Параметры Sponge Schematic v2 (.schem)");
                    if (!state.world_summary.declared_mod_ids.empty() || !state.asset_profile.mods.empty() || !state.local_mods.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                        ImGui::TextWrapped(
                            "Внимание: Mine-imator не имеет загрузчика модов и при импорте .schem "
                            "отображает только ванильные блоки (модовые блоки пропускаются). "
                            "Для полного рендера модовых городов используйте формат .glb (Blender).");
                        ImGui::PopStyleColor();
                        ImGui::Spacing();
                    }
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

            // Карточка 4: Подробные параметры HD-скриншота (.png) — в правой колонке сразу под Геометрией
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
            if (ImGui::BeginChild("##ExpCardHdPng", ImVec2(col_w, 0.0f),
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
                int custom_wh[2] = {
                    static_cast<int>(state.hd_screenshot.width),
                    static_cast<int>(state.hd_screenshot.height),
                };
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::DragInt2("##HdCustomWH", custom_wh, 16.0f, 64, 8192, "%d px")) {
                    state.hd_screenshot.width = static_cast<std::uint32_t>(std::clamp(custom_wh[0], 64, 8192));
                    state.hd_screenshot.height = static_cast<std::uint32_t>(std::clamp(custom_wh[1], 64, 8192));
                }

                ImGui::Spacing();
                ImGui::TextDisabled("Камера:");
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::RadioButton("2.5D Авто##HdCam0", state.hd_screenshot.camera_mode == HdScreenshotCameraMode::IndevAutoFit)) {
                    state.hd_screenshot.camera_mode = HdScreenshotCameraMode::IndevAutoFit;
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::RadioButton("Текущий 3D##HdCam1", state.hd_screenshot.camera_mode == HdScreenshotCameraMode::CurrentView)) {
                    state.hd_screenshot.camera_mode = HdScreenshotCameraMode::CurrentView;
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::RadioButton("Сверху##HdCam2", state.hd_screenshot.camera_mode == HdScreenshotCameraMode::TopDownOrtho)) {
                    state.hd_screenshot.camera_mode = HdScreenshotCameraMode::TopDownOrtho;
                }

                ImGui::TextDisabled("Ракурс:");
                for (int r = 0; r < 4; ++r) {
                    ImGui::SameLine(0.0f, 4.0f);
                    char rlbl[20];
                    std::snprintf(rlbl, sizeof(rlbl), "%d°##HdRot%d", r * 90, r);
                    const bool act = ((state.hd_screenshot.ind_quarter_turn & 3) == r);
                    if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                    if (ImGui::SmallButton(rlbl)) state.hd_screenshot.ind_quarter_turn = r;
                    if (act) ImGui::PopStyleColor();
                }
                ImGui::Checkbox("Прозрачный фон (Alpha=0)", &state.hd_screenshot.transparent_bg);
                bool frame_all = (state.hd_screenshot.target_bounds == HdScreenshotTargetBounds::LoadedScene);
                if (ImGui::Checkbox("Кадрировать всю загруженную 3D-сцену##HdAllScene", &frame_all)) {
                    state.hd_screenshot.target_bounds = frame_all
                        ? HdScreenshotTargetBounds::LoadedScene
                        : HdScreenshotTargetBounds::SelectionBox;
                }
                if (!frame_all) {
                    ImGui::Checkbox("Обрезать рендер по рамке выделения##HdClipBox", &state.hd_screenshot.clip_to_selection);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Отсекает соседние чанки и случайные блоки за пределами рамки выделения");
                    }
                    ImGui::SameLine(0.0f, 10.0f);
                    ImGui::Checkbox("Авто-Y по блокам##HdAutoY", &state.hd_screenshot.auto_fit_y);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Поджимает высоту кадра по фактическим невоздушным блокам внутри выделения");
                    }
                }
                ImGui::Checkbox("Включать сетку##HdGrid", &state.hd_screenshot.include_grid);
                ImGui::SameLine(0.0f, 10.0f);
                ImGui::Checkbox("Рамка кадра##HdPassp", &state.hd_screenshot.show_frame_overlay);

                ImGui::Spacing();
                if (draw_icon_small_button(UiIcon::FrameCrop, "Показать в превью", colors)) {
                    state.export_preview_mode =
                        (state.hd_screenshot.camera_mode == HdScreenshotCameraMode::CurrentView) ? 1 : 2;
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
            ImGui::EndGroup();
        }
        ImGui::EndChild();
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 12.0f);

        // =====================================================================
        // ПРАВАЯ ЧАСТЬ: Живой 2D / 3D / 2.5D предпросмотр + Калькулятор + Экспорт
        // =====================================================================
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##ExpStudioRightPreview", ImVec2(right_w, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::SeparatorText("Интерактивный предпросмотр экспорта");

            // Переключатель 2D / 3D / 2.5D прямо в студии экспорта!
            struct PrevTab { int id; const char* lbl; UiIcon icon; };
            static constexpr PrevTab kPrevTabs[] = {
                {0, "2D Карта##ExpP2d",  UiIcon::Map2D},
                {1, "3D Вид##ExpP3d",    UiIcon::Cube3D},
                {2, "2.5D Изо##ExpP25d", UiIcon::Isometric},
            };
            const float hd_aspect = static_cast<float>(std::clamp<std::uint32_t>(state.hd_screenshot.width, 64U, 8192U)) /
                                    static_cast<float>(std::clamp<std::uint32_t>(state.hd_screenshot.height, 64U, 8192U));
            for (int i = 0; i < 3; ++i) {
                if (i > 0) ImGui::SameLine(0.0f, 4.0f);
                const bool act = (state.export_preview_mode == kPrevTabs[i].id);
                if (draw_icon_small_button(kPrevTabs[i].icon, kPrevTabs[i].lbl, colors, act)) {
                    state.export_preview_mode = kPrevTabs[i].id;
                    if (state.export_preview_mode == 1) {
                        state.set_viewport_mode(ViewportMode::Perspective3D);
                        state.focus_camera_on_selection();
                    } else if (state.export_preview_mode == 2) {
                        state.set_viewport_mode(ViewportMode::IsometricIndev);
                        const auto [lo, hi] = state.resolve_hd_screenshot_bounds(renderer);
                        state.camera.fit_box_ortho(lo, hi, hd_aspect, 1.08);
                    }
                    state.camera_interaction_active = true;
                }
            }
            if (state.export_preview_mode != 0 && state.session != nullptr) {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Кадр##ExpFitSel")) {
                    const auto [lo, hi] = state.resolve_hd_screenshot_bounds(renderer);
                    if (state.export_preview_mode == 2) {
                        state.camera.fit_box_ortho(lo, hi, hd_aspect, 1.08);
                    } else {
                        state.focus_camera_on_selection();
                    }
                    state.camera_interaction_active = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Навести камеру на выделенную область экспорта");
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::BeginDisabled(state.is_job_running());
                if (ImGui::SmallButton("Загрузить 3D##ExpLoad3D")) {
                    const auto [lo, hi] = state.normalized_selection();
                    state.start_viewport_mesh_job_for_bounds(lo, hi);
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Подгрузить выделенную область экспорта в 3D-превью");
            }

            ImGui::Spacing();
            const float prev_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.46f, 210.0f, 380.0f);
            if (state.export_preview_mode == 0) {
                draw_export_2d_preview(state, renderer, colors, est, prev_h);
            } else {
                draw_export_live_3d_preview(state, renderer, colors, est, state.export_preview_mode == 2, prev_h);
            }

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
                        (void)open_path_in_os(state.last_export_path.parent_path(), &state);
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
