// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_viewport.hpp"

#include <glm/glm.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace mmep::desktop {

namespace {

void draw_compass_2d(ImDrawList* dl, ImVec2 center, const UiColors& colors) {
    dl->AddCircleFilled(center, 30.0f, IM_COL32(18, 20, 24, 200), 28);
    dl->AddCircle(center, 30.0f, IM_COL32(48, 54, 66, 225), 28, 1.0f);

    const ImU32 col_n = ImGui::ColorConvertFloat4ToU32(colors.accent);
    const ImU32 col_s = IM_COL32(118, 128, 144, 210);
    const ImU32 col_ew = IM_COL32(150, 160, 176, 190);

    // Стрелка на Север (-Z вверх)
    dl->AddTriangleFilled(
        ImVec2(center.x, center.y - 16.0f),
        ImVec2(center.x - 4.5f, center.y),
        ImVec2(center.x + 4.5f, center.y),
        col_n);
    dl->AddTriangleFilled(
        ImVec2(center.x, center.y + 14.0f),
        ImVec2(center.x - 4.0f, center.y),
        ImVec2(center.x + 4.0f, center.y),
        col_s);
    dl->AddLine(ImVec2(center.x - 13.0f, center.y), ImVec2(center.x + 13.0f, center.y), col_ew, 1.0f);

    dl->AddText(ImVec2(center.x - 3.5f, center.y - 29.0f), col_n, "N");
    dl->AddText(ImVec2(center.x - 3.5f, center.y + 15.0f), col_s, "S");
    dl->AddText(ImVec2(center.x + 17.0f, center.y - 6.5f), col_ew, "E");
    dl->AddText(ImVec2(center.x - 25.0f, center.y - 6.5f), col_ew, "W");
}

} // namespace

void draw_map_2d_canvas(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ImVec2& canvas_pos,
    const ImVec2& canvas_size,
    bool canvas_hovered,
    bool viewport_focused,
    float dt_seconds) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 canvas_end(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y);
    const double center_sx = static_cast<double>(canvas_pos.x) + static_cast<double>(canvas_size.x) * 0.5;
    const double center_sy = static_cast<double>(canvas_pos.y) + static_cast<double>(canvas_size.y) * 0.5;
    state.viewport_center_x = static_cast<float>(center_sx);
    state.viewport_center_y = static_cast<float>(center_sy);

    auto& view = state.map_2d_view;

    auto screen_to_world_x = [&](double sx) noexcept -> double {
        return view.center_x + (sx - center_sx) / view.pixels_per_block;
    };
    auto screen_to_world_z = [&](double sy) noexcept -> double {
        return view.center_z + (sy - center_sy) / view.pixels_per_block;
    };
    auto world_to_screen = [&](double wx, double wz) noexcept -> ImVec2 {
        return ImVec2(
            static_cast<float>(center_sx + (wx - view.center_x) * view.pixels_per_block),
            static_cast<float>(center_sy + (wz - view.center_z) * view.pixels_per_block));
    };

    // 1. Ввод пользователя на 2D-карте: зум к курсору, ПКМ/СКМ панорама, ЛКМ выделение рамкой
    if (canvas_hovered && std::fabs(io.MouseWheel) > 1e-4f) {
        const double wx_before = screen_to_world_x(static_cast<double>(io.MousePos.x));
        const double wz_before = screen_to_world_z(static_cast<double>(io.MousePos.y));
        const double factor = std::pow(1.20, static_cast<double>(io.MouseWheel));
        view.pixels_per_block = std::clamp(view.pixels_per_block * factor, 0.015, 64.0);
        view.center_x = wx_before - (static_cast<double>(io.MousePos.x) - center_sx) / view.pixels_per_block;
        view.center_z = wz_before - (static_cast<double>(io.MousePos.y) - center_sy) / view.pixels_per_block;
        state.camera_interaction_active = true;
    }

    if (canvas_hovered &&
        (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle))) {
        view.dragging_pan = true;
        ImGui::SetWindowFocus();
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
        view.dragging_pan = false;
    }
    if (view.dragging_pan) {
        state.camera_interaction_active = true;
        const double pdx = state.relative_mouse_active
            ? state.relative_mouse_dx
            : static_cast<double>(io.MouseDelta.x);
        const double pdy = state.relative_mouse_active
            ? state.relative_mouse_dy
            : static_cast<double>(io.MouseDelta.y);
        if (std::fabs(pdx) > 0.0 || std::fabs(pdy) > 0.0) {
            view.center_x -= pdx / view.pixels_per_block;
            view.center_z -= pdy / view.pixels_per_block;
        }
    }

    const double hover_wx = screen_to_world_x(static_cast<double>(io.MousePos.x));
    const double hover_wz = screen_to_world_z(static_cast<double>(io.MousePos.y));
    const auto hover_bx = static_cast<std::int32_t>(std::floor(hover_wx));
    const auto hover_bz = static_cast<std::int32_t>(std::floor(hover_wz));

    auto apply_map_selection = [&](std::int32_t ax, std::int32_t az, std::int32_t bx, std::int32_t bz, bool snap_chunks) -> bool {
        std::int32_t lo_x = std::min(ax, bx);
        std::int32_t hi_x = std::max(ax, bx);
        std::int32_t lo_z = std::min(az, bz);
        std::int32_t hi_z = std::max(az, bz);
        if (snap_chunks) {
            lo_x = mmep::world::block_to_chunk(lo_x) * 16;
            lo_z = mmep::world::block_to_chunk(lo_z) * 16;
            hi_x = mmep::world::block_to_chunk(hi_x) * 16 + 15;
            hi_z = mmep::world::block_to_chunk(hi_z) * 16 + 15;
        }
        state.selection_min.x = lo_x;
        state.selection_max.x = hi_x;
        state.selection_min.z = lo_z;
        state.selection_max.z = hi_z;

        // Автоматически вычисляем верхнюю высоту Y строго по самому высокому невоздушному блоку в выделенной области
        if (auto surf_range = state.map_2d_meta.surface_y_range_in_box(lo_x, lo_z, hi_x, hi_z)) {
            state.selection_min.y = std::min(state.world_bounds_min_y, surf_range->first);
            state.selection_max.y = surf_range->second;
            return true;
        }
        return false;
    };

    // Определяем наведение на края/углы рамки выделения на 2D-карте (для перетягивания, как в Mine-imator)
    int hover_edge_mask = 0;
    if (canvas_hovered && !view.dragging_pan && !view.dragging_select) {
        const auto [s_lo, s_hi] = state.normalized_selection();
        const ImVec2 r_min = world_to_screen(static_cast<double>(s_lo.x), static_cast<double>(s_lo.z));
        const ImVec2 r_max = world_to_screen(static_cast<double>(s_hi.x + 1), static_cast<double>(s_hi.z + 1));
        constexpr float kGrabPx = 8.0f;
        const bool in_y_span = (io.MousePos.y >= r_min.y - kGrabPx && io.MousePos.y <= r_max.y + kGrabPx);
        const bool in_x_span = (io.MousePos.x >= r_min.x - kGrabPx && io.MousePos.x <= r_max.x + kGrabPx);
        if (in_y_span && std::fabs(io.MousePos.x - r_min.x) <= kGrabPx) hover_edge_mask |= 1;
        if (in_y_span && std::fabs(io.MousePos.x - r_max.x) <= kGrabPx) hover_edge_mask |= 2;
        if (in_x_span && std::fabs(io.MousePos.y - r_min.y) <= kGrabPx) hover_edge_mask |= 4;
        if (in_x_span && std::fabs(io.MousePos.y - r_max.y) <= kGrabPx) hover_edge_mask |= 8;
        // Если рамка очень маленькая, не мешаем новому выделению
        if ((hover_edge_mask & 3) == 3) hover_edge_mask &= ~3;
        if ((hover_edge_mask & 12) == 12) hover_edge_mask &= ~12;
    }

    const int active_edge_mask = view.dragging_select ? view.drag_edge_mask : hover_edge_mask;
    if (active_edge_mask == 1 || active_edge_mask == 2) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (active_edge_mask == 4 || active_edge_mask == 8) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    } else if (active_edge_mask == (1 | 4) || active_edge_mask == (2 | 8)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
    } else if (active_edge_mask == (2 | 4) || active_edge_mask == (1 | 8)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
    }

    const bool was_dragging_select = view.dragging_select;
    bool map_y_matched = false;
    if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        view.dragging_select = true;
        view.drag_edge_mask = hover_edge_mask;
        ImGui::SetWindowFocus();
        if (hover_edge_mask == 0) {
            view.select_anchor_x = hover_bx;
            view.select_anchor_z = hover_bz;
            map_y_matched = apply_map_selection(hover_bx, hover_bz, hover_bx, hover_bz, io.KeyShift);
        } else {
            const auto [s_lo, s_hi] = state.normalized_selection();
            state.selection_min = s_lo;
            state.selection_max = s_hi;
        }

        state.cursor_block.x = hover_bx;
        state.cursor_block.z = hover_bz;
        if (auto sy = state.map_2d_meta.surface_y_at(hover_bx, hover_bz)) {
            state.cursor_block.y = *sy;
        }
        state.camera_interaction_active = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        view.dragging_select = false;
        view.drag_edge_mask = 0;
    }
    if (view.dragging_select) {
        if (view.drag_edge_mask != 0) {
            auto [lo, hi] = state.normalized_selection();
            if ((view.drag_edge_mask & 1) != 0) lo.x = std::min(hi.x, hover_bx);
            if ((view.drag_edge_mask & 2) != 0) hi.x = std::max(lo.x, hover_bx);
            if ((view.drag_edge_mask & 4) != 0) lo.z = std::min(hi.z, hover_bz);
            if ((view.drag_edge_mask & 8) != 0) hi.z = std::max(lo.z, hover_bz);
            map_y_matched = apply_map_selection(lo.x, lo.z, hi.x, hi.z, io.KeyShift);
        } else {
            map_y_matched = apply_map_selection(view.select_anchor_x, view.select_anchor_z, hover_bx, hover_bz, io.KeyShift);
        }
        state.camera_interaction_active = true;
    } else if (was_dragging_select) {
        state.mark_session_modified();
        // При отпускании рамки: если область не покрыта 2D-картой — дозондируем точные блоки Y напрямую
        if (!map_y_matched && state.session != nullptr && !state.is_job_running()) {
            const auto [lo, hi] = state.normalized_selection();
            if (!state.map_2d_meta.surface_y_range_in_box(lo.x, lo.z, hi.x, hi.z).has_value()) {
                state.autofit_selection_y_to_blocks();
            }
        }
    }

    const bool can_use_keys =
        !io.WantTextInput &&
        !io.KeyCtrl &&
        !state.show_command_bar &&
        state.rebinding_key_action < 0 &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
        (viewport_focused || canvas_hovered || view.dragging_pan || view.dragging_select);
    if (can_use_keys) {
        const auto& kb = state.settings.keys;
        auto is_bound_pressed = [](int key_code) noexcept -> bool {
            return key_code != static_cast<int>(ImGuiKey_None) &&
                   ImGui::IsKeyPressed(static_cast<ImGuiKey>(key_code), false);
        };
        if (kb.cycle_viewport_mode != static_cast<int>(ImGuiKey_None) &&
            (ImGui::IsKeyPressed(ImGuiKey_Tab, false) || is_bound_pressed(kb.cycle_viewport_mode))) {
            state.cycle_viewport_mode();
            state.camera_interaction_active = true;
        } else if (kb.open_command_bar != static_cast<int>(ImGuiKey_None) &&
                   (is_bound_pressed(kb.open_command_bar) || ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false))) {
            state.show_command_bar = !state.show_command_bar;
            if (state.show_command_bar) {
                state.focus_command_bar_input = true;
                if (state.command_bar_input.empty()) {
                    state.command_bar_input = "/";
                }
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) {
            state.viewport_show_hud = !state.viewport_show_hud;
            state.settings.show_viewport_hud = state.viewport_show_hud;
            state.save_settings();
        } else if (is_bound_pressed(kb.focus_selection)) {
            state.focus_map_2d_on_selection(canvas_size.x, canvas_size.y);
            state.log_status(StatusSeverity::Info, "2D-карта: фокус на области выделения.");
            state.camera_interaction_active = true;
        } else {
            double move_x = 0.0;
            double move_z = 0.0;
            if (ImGui::IsKeyDown(ImGuiKey_W)) move_z -= 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_S)) move_z += 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_D)) move_x += 1.0;
            if (ImGui::IsKeyDown(ImGuiKey_A)) move_x -= 1.0;
            if (move_x != 0.0 || move_z != 0.0) {
                const double dt = std::clamp(static_cast<double>(dt_seconds), 0.001, 0.05);
                const double blocks_per_sec = std::max(24.0, (canvas_size.y * 0.65) / view.pixels_per_block);
                view.center_x += move_x * blocks_per_sec * dt;
                view.center_z += move_z * blocks_per_sec * dt;
                state.camera_interaction_active = true;
            }
        }
    }

    // 2. Отрисовка 2D-карты и оверлеев строго в пределах клипа полотна
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(canvas_pos, canvas_end, true);

    dl->AddRectFilled(canvas_pos, canvas_end, ImGui::ColorConvertFloat4ToU32(colors.bg_canvas));

    const double vis_x0 = screen_to_world_x(static_cast<double>(canvas_pos.x));
    const double vis_x1 = screen_to_world_x(static_cast<double>(canvas_end.x));
    const double vis_z0 = screen_to_world_z(static_cast<double>(canvas_pos.y));
    const double vis_z1 = screen_to_world_z(static_cast<double>(canvas_end.y));

    // 2.1 Текстура 2D-карты (NEAREST фильтрация для четких пикселей блоков)
    if (SDL_GPUTexture* map_tex = renderer.map_2d_texture();
        map_tex != nullptr && state.map_2d_meta.valid &&
        state.map_2d_meta.width > 0 && state.map_2d_meta.height > 0) {
        const double bpp = static_cast<double>(std::max(1, state.map_2d_meta.blocks_per_pixel));
        const double map_x0 = static_cast<double>(state.map_2d_meta.origin_block_x());
        const double map_z0 = static_cast<double>(state.map_2d_meta.origin_block_z());
        const double map_x1 = map_x0 + static_cast<double>(state.map_2d_meta.width) * bpp;
        const double map_z1 = map_z0 + static_cast<double>(state.map_2d_meta.height) * bpp;

        const double draw_x0 = std::max(map_x0, vis_x0);
        const double draw_x1 = std::min(map_x1, vis_x1);
        const double draw_z0 = std::max(map_z0, vis_z0);
        const double draw_z1 = std::min(map_z1, vis_z1);

        if (draw_x1 > draw_x0 && draw_z1 > draw_z0) {
            const float u0 = static_cast<float>((draw_x0 - map_x0) / (map_x1 - map_x0));
            const float u1 = static_cast<float>((draw_x1 - map_x0) / (map_x1 - map_x0));
            const float v0 = static_cast<float>((draw_z0 - map_z0) / (map_z1 - map_z0));
            const float v1 = static_cast<float>((draw_z1 - map_z0) / (map_z1 - map_z0));

            const ImVec2 p0 = world_to_screen(draw_x0, draw_z0);
            const ImVec2 p1 = world_to_screen(draw_x1, draw_z1);
            const ImTextureID tex_id =
                static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(map_tex));

            ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
            if (pio.DrawCallback_SetSamplerNearest != nullptr) {
                dl->AddCallback(pio.DrawCallback_SetSamplerNearest, nullptr);
            }
            dl->AddImage(tex_id, p0, p1, ImVec2(u0, v0), ImVec2(u1, v1));
            if (pio.DrawCallback_SetSamplerLinear != nullptr) {
                dl->AddCallback(pio.DrawCallback_SetSamplerLinear, nullptr);
            }
        }
    }

    // 2.2 Чанковая сетка 16x16
    if (view.show_chunk_grid && (view.pixels_per_block * 16.0) >= 8.0) {
        const auto cx0 = static_cast<std::int64_t>(std::floor(vis_x0 / 16.0));
        const auto cx1 = static_cast<std::int64_t>(std::ceil(vis_x1 / 16.0));
        const auto cz0 = static_cast<std::int64_t>(std::floor(vis_z0 / 16.0));
        const auto cz1 = static_cast<std::int64_t>(std::ceil(vis_z1 / 16.0));

        if ((cx1 - cx0) <= 256 && (cz1 - cz0) <= 256) {
            const ImU32 col_chunk = IM_COL32(255, 255, 255, 28);
            for (std::int64_t cx = cx0; cx <= cx1; ++cx) {
                if ((cx & 31) == 0 && view.show_region_grid) {
                    continue;
                }
                const float sx = world_to_screen(static_cast<double>(cx * 16), 0.0).x;
                dl->AddLine(ImVec2(sx, canvas_pos.y), ImVec2(sx, canvas_end.y), col_chunk, 1.0f);
            }
            for (std::int64_t cz = cz0; cz <= cz1; ++cz) {
                if ((cz & 31) == 0 && view.show_region_grid) {
                    continue;
                }
                const float sy = world_to_screen(0.0, static_cast<double>(cz * 16)).y;
                dl->AddLine(ImVec2(canvas_pos.x, sy), ImVec2(canvas_end.x, sy), col_chunk, 1.0f);
            }
        }
    }

    // 2.3 Региональная сетка 512x512 и подписи r.X.Z
    if (view.show_region_grid && (view.pixels_per_block * 512.0) >= 24.0) {
        const auto rx0 = static_cast<std::int64_t>(std::floor(vis_x0 / 512.0));
        const auto rx1 = static_cast<std::int64_t>(std::ceil(vis_x1 / 512.0));
        const auto rz0 = static_cast<std::int64_t>(std::floor(vis_z0 / 512.0));
        const auto rz1 = static_cast<std::int64_t>(std::ceil(vis_z1 / 512.0));

        if ((rx1 - rx0) <= 128 && (rz1 - rz0) <= 128) {
            const ImU32 col_region = IM_COL32(210, 220, 238, 76);
            for (std::int64_t rx = rx0; rx <= rx1; ++rx) {
                const float sx = world_to_screen(static_cast<double>(rx * 512), 0.0).x;
                dl->AddLine(ImVec2(sx, canvas_pos.y), ImVec2(sx, canvas_end.y), col_region, 1.5f);
            }
            for (std::int64_t rz = rz0; rz <= rz1; ++rz) {
                const float sy = world_to_screen(0.0, static_cast<double>(rz * 512)).y;
                dl->AddLine(ImVec2(canvas_pos.x, sy), ImVec2(canvas_end.x, sy), col_region, 1.5f);
            }

            if ((view.pixels_per_block * 512.0) >= 56.0 && (rx1 - rx0) * (rz1 - rz0) <= 256) {
                for (std::int64_t rz = rz0; rz < rz1; ++rz) {
                    for (std::int64_t rx = rx0; rx < rx1; ++rx) {
                        const ImVec2 reg_tl = world_to_screen(
                            static_cast<double>(rx * 512),
                            static_cast<double>(rz * 512));
                        const ImVec2 reg_br = world_to_screen(
                            static_cast<double>((rx + 1) * 512),
                            static_cast<double>((rz + 1) * 512));

                        const float lx = std::max(reg_tl.x + 5.0f, canvas_pos.x + 6.0f);
                        const float ly = std::max(reg_tl.y + 4.0f, canvas_pos.y + 4.0f);
                        if (lx + 44.0f < reg_br.x && ly + 16.0f < reg_br.y) {
                            char reg_label[64];
                            std::snprintf(
                                reg_label,
                                sizeof(reg_label),
                                "r.%lld.%lld",
                                static_cast<long long>(rx),
                                static_cast<long long>(rz));
                            const ImVec2 ts = ImGui::CalcTextSize(reg_label);
                            dl->AddRectFilled(
                                ImVec2(lx - 3.0f, ly - 1.0f),
                                ImVec2(lx + ts.x + 3.0f, ly + ts.y + 1.0f),
                                IM_COL32(16, 18, 22, 165),
                                2.0f);
                            dl->AddText(ImVec2(lx, ly), IM_COL32(204, 214, 232, 210), reg_label);
                        }
                    }
                }
            }
        }
    }

    // 2.4 Мировые оси X (Z=0, красная) и Z (X=0, синяя)
    if (vis_z0 <= 0.0 && vis_z1 >= 0.0) {
        const float y0 = world_to_screen(0.0, 0.0).y;
        dl->AddLine(ImVec2(canvas_pos.x, y0), ImVec2(canvas_end.x, y0), IM_COL32(220, 86, 86, 175), 1.5f);
    }
    if (vis_x0 <= 0.0 && vis_x1 >= 0.0) {
        const float x0 = world_to_screen(0.0, 0.0).x;
        dl->AddLine(ImVec2(x0, canvas_pos.y), ImVec2(x0, canvas_end.y), IM_COL32(84, 148, 228, 175), 1.5f);
    }

    // 2.5 Маркер точки спавна мира
    if (state.world_spawn.has_value()) {
        const ImVec2 sp = world_to_screen(
            static_cast<double>(state.world_spawn->x) + 0.5,
            static_cast<double>(state.world_spawn->z) + 0.5);
        constexpr float kR = 6.0f;
        const ImU32 col_spawn = IM_COL32(72, 206, 148, 240);
        dl->AddQuadFilled(
            ImVec2(sp.x, sp.y - kR),
            ImVec2(sp.x + kR, sp.y),
            ImVec2(sp.x, sp.y + kR),
            ImVec2(sp.x - kR, sp.y),
            IM_COL32(18, 24, 22, 210));
        dl->AddQuad(
            ImVec2(sp.x, sp.y - kR),
            ImVec2(sp.x + kR, sp.y),
            ImVec2(sp.x, sp.y + kR),
            ImVec2(sp.x - kR, sp.y),
            col_spawn,
            1.75f);
        if (view.pixels_per_block >= 0.5) {
            dl->AddText(ImVec2(sp.x + 8.0f, sp.y - 7.0f), col_spawn, "Spawn");
        }
    }

    // 2.55 Граница мира (World Border) на 2D-карте
    if (view.show_world_border && state.world_border.size >= 1.0) {
        const double wb_x0 = state.world_border.min_x();
        const double wb_x1 = state.world_border.max_x();
        const double wb_z0 = state.world_border.min_z();
        const double wb_z1 = state.world_border.max_z();
        if (wb_x1 >= vis_x0 && wb_x0 <= vis_x1 && wb_z1 >= vis_z0 && wb_z0 <= vis_z1) {
            const float sx0 = static_cast<float>(std::clamp(
                center_sx + (wb_x0 - view.center_x) * view.pixels_per_block,
                static_cast<double>(canvas_pos.x) - 16.0,
                static_cast<double>(canvas_end.x) + 16.0));
            const float sx1 = static_cast<float>(std::clamp(
                center_sx + (wb_x1 - view.center_x) * view.pixels_per_block,
                static_cast<double>(canvas_pos.x) - 16.0,
                static_cast<double>(canvas_end.x) + 16.0));
            const float sy0 = static_cast<float>(std::clamp(
                center_sy + (wb_z0 - view.center_z) * view.pixels_per_block,
                static_cast<double>(canvas_pos.y) - 16.0,
                static_cast<double>(canvas_end.y) + 16.0));
            const float sy1 = static_cast<float>(std::clamp(
                center_sy + (wb_z1 - view.center_z) * view.pixels_per_block,
                static_cast<double>(canvas_pos.y) - 16.0,
                static_cast<double>(canvas_end.y) + 16.0));
            dl->AddRect(ImVec2(sx0, sy0), ImVec2(sx1, sy1), IM_COL32(54, 212, 240, 225), 0.0f, 0, 2.2f);
        }
    }

    // 2.56 Маркеры игроков мира на 2D-карте (ближайшие к центру экрана 128 голов + до 64 неперекрывающихся подписей)
    if (view.show_players && state.session != nullptr && !state.world_players.empty()) {
        const std::string& active_dim = state.session->dimension().id;
        constexpr double kPi = 3.14159265358979323846;

        struct VisPlayer2D {
            const mmep::world::WorldPlayerInfo* p = nullptr;
            double dist2 = 0.0;
        };
        std::vector<VisPlayer2D> vis_players;
        vis_players.reserve(std::min<std::size_t>(state.world_players.size(), 256ULL));
        for (const auto& p : state.world_players) {
            if (p.dimension != active_dim) {
                continue;
            }
            if (p.x < vis_x0 - 64.0 || p.x > vis_x1 + 64.0 || p.z < vis_z0 - 64.0 || p.z > vis_z1 + 64.0) {
                continue;
            }
            const double dx = p.x - view.center_x;
            const double dz = p.z - view.center_z;
            vis_players.push_back(VisPlayer2D{&p, dx * dx + dz * dz});
        }
        constexpr std::size_t kMax2DPlayerMarkers = 128ULL;
        if (vis_players.size() > kMax2DPlayerMarkers) {
            std::nth_element(
                vis_players.begin(),
                vis_players.begin() + static_cast<std::ptrdiff_t>(kMax2DPlayerMarkers),
                vis_players.end(),
                [](const auto& a, const auto& b) { return a.dist2 < b.dist2; });
            vis_players.resize(kMax2DPlayerMarkers);
        }
        std::sort(vis_players.begin(), vis_players.end(), [](const auto& a, const auto& b) {
            return a.dist2 < b.dist2;
        });

        std::vector<ImVec4> placed_labels;
        placed_labels.reserve(64);
        for (const auto& item : vis_players) {
            const auto& p = *item.p;
            const ImVec2 pp = world_to_screen(p.x, p.z);
            const ImU32 col_p = p.is_singleplayer ? IM_COL32(255, 212, 74, 255) : IM_COL32(86, 226, 255, 255);
            // Стрелка направления взгляда MC yaw (0=+Z, 90=-X, 180=-Z, -90=+X)
            const double yr = static_cast<double>(p.yaw_deg) * (kPi / 180.0);
            const float lx = static_cast<float>(-std::sin(yr));
            const float lz = static_cast<float>(std::cos(yr));
            dl->AddLine(pp, ImVec2(pp.x + lx * 14.0f, pp.y + lz * 14.0f), IM_COL32(255, 118, 84, 235), 1.8f);
            // Мини-голова 10x10
            const ImVec2 h0(pp.x - 5.0f, pp.y - 5.0f);
            const ImVec2 h1(pp.x + 5.0f, pp.y + 5.0f);
            dl->AddRectFilled(h0, h1, IM_COL32(204, 158, 122, 255));
            dl->AddRectFilled(h0, ImVec2(h1.x, h0.y + 3.0f), p.is_singleplayer ? IM_COL32(88, 56, 36, 255) : IM_COL32(52, 78, 112, 255));
            dl->AddRect(h0, h1, col_p, 0.0f, 0, 1.5f);
            if (view.pixels_per_block >= 0.04 && placed_labels.size() < 64ULL) {
                const std::string& p_disp = p.display_name();
                const ImVec2 ts = ImGui::CalcTextSize(p_disp.c_str());
                const ImVec2 tp0(h1.x + 4.0f, pp.y - ts.y * 0.5f - 2.0f);
                const ImVec2 tp1(tp0.x + ts.x + 8.0f, tp0.y + ts.y + 4.0f);
                bool overlaps = false;
                for (const auto& r : placed_labels) {
                    if (tp0.x < r.z && tp1.x > r.x && tp0.y < r.w && tp1.y > r.y) {
                        overlaps = true;
                        break;
                    }
                }
                if (!overlaps) {
                    placed_labels.emplace_back(tp0.x - 2.0f, tp0.y - 2.0f, tp1.x + 2.0f, tp1.y + 2.0f);
                    dl->AddRectFilled(tp0, tp1, IM_COL32(14, 17, 24, 205), 3.0f);
                    dl->AddRect(tp0, tp1, col_p, 3.0f, 0, 1.0f);
                    dl->AddText(ImVec2(tp0.x + 4.0f, tp0.y + 2.0f), IM_COL32(242, 246, 252, 255), p_disp.c_str());
                }
            }
        }
    }

    // 2.6 Рамка выделения области (min_x, min_z)..(max_x + 1, max_z + 1)
    {
        const auto [lo, hi] = state.normalized_selection();
        const ImVec2 s_min = world_to_screen(static_cast<double>(lo.x), static_cast<double>(lo.z));
        const ImVec2 s_max = world_to_screen(static_cast<double>(hi.x + 1), static_cast<double>(hi.z + 1));

        const ImU32 fill_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.accent.x, colors.accent.y, colors.accent.z, 0.16f));
        const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(colors.accent);

        dl->AddRectFilled(s_min, s_max, fill_col);
        dl->AddRect(s_min, s_max, border_col, 0.0f, 0, 2.0f);

        // Угловые засечки
        constexpr float kTick = 6.0f;
        const float rw = s_max.x - s_min.x;
        const float rh = s_max.y - s_min.y;
        if (rw > 18.0f && rh > 18.0f) {
            dl->AddRectFilled(ImVec2(s_min.x - 2.0f, s_min.y - 2.0f), ImVec2(s_min.x + kTick, s_min.y + 2.0f), border_col);
            dl->AddRectFilled(ImVec2(s_max.x - kTick, s_max.y - 2.0f), ImVec2(s_max.x + 2.0f, s_max.y + 2.0f), border_col);
        }

        const auto sel_w = static_cast<long long>(hi.x) - lo.x + 1;
        const auto sel_l = static_cast<long long>(hi.z) - lo.z + 1;
        char sel_badge[64];
        std::snprintf(sel_badge, sizeof(sel_badge), "%lld x %lld", sel_w, sel_l);
        const ImVec2 bts = ImGui::CalcTextSize(sel_badge);
        const ImVec2 badge_pos(s_min.x + 4.0f, s_min.y - bts.y - 5.0f);
        if (badge_pos.y > canvas_pos.y + 4.0f) {
            dl->AddRectFilled(
                ImVec2(badge_pos.x - 3.0f, badge_pos.y - 1.0f),
                ImVec2(badge_pos.x + bts.x + 3.0f, badge_pos.y + bts.y + 1.0f),
                IM_COL32(16, 18, 22, 210),
                2.0f);
            dl->AddText(badge_pos, border_col, sel_badge);
        }
    }

    // 2.7 Подсветка блока под курсором при большом увеличении
    if (canvas_hovered && view.pixels_per_block >= 4.0) {
        const ImVec2 b0 = world_to_screen(static_cast<double>(hover_bx), static_cast<double>(hover_bz));
        const ImVec2 b1 = world_to_screen(static_cast<double>(hover_bx + 1), static_cast<double>(hover_bz + 1));
        dl->AddRect(b0, b1, IM_COL32(236, 240, 246, 190), 0.0f, 0, 1.0f);
    }

    // 2.8 Маркер положения и направления 3D-камеры
    if (view.show_camera_marker) {
        const glm::dvec3 cam_pt =
            state.camera.is_ortho() ? state.camera.iso_target() : state.camera.position();
        const ImVec2 cp = world_to_screen(cam_pt.x, cam_pt.z);

        const double yaw_rad = state.camera.yaw_deg() * (3.14159265358979323846 / 180.0);
        const float dir_x = static_cast<float>(std::cos(yaw_rad));
        const float dir_z = static_cast<float>(std::sin(yaw_rad));
        const float perp_x = -dir_z;
        const float perp_z = dir_x;

        // Конус обзора 3D-камеры
        constexpr float kConeLen = 22.0f;
        constexpr float kConeHalfW = 11.0f;
        const ImVec2 tip_l(cp.x + dir_x * kConeLen + perp_x * kConeHalfW,
                           cp.y + dir_z * kConeLen + perp_z * kConeHalfW);
        const ImVec2 tip_r(cp.x + dir_x * kConeLen - perp_x * kConeHalfW,
                           cp.y + dir_z * kConeLen - perp_z * kConeHalfW);
        dl->AddTriangleFilled(cp, tip_l, tip_r, IM_COL32(84, 178, 242, 62));
        dl->AddLine(cp, tip_l, IM_COL32(110, 200, 255, 195), 1.2f);
        dl->AddLine(cp, tip_r, IM_COL32(110, 200, 255, 195), 1.2f);

        dl->AddCircleFilled(cp, 5.2f, IM_COL32(16, 20, 26, 235), 16);
        dl->AddCircleFilled(cp, 3.6f, IM_COL32(110, 206, 255, 255), 16);
    }

    // 2.9 Компас в правом нижнем углу
    if (canvas_size.x > 120.0f && canvas_size.y > 120.0f) {
        draw_compass_2d(dl, ImVec2(canvas_end.x - 42.0f, canvas_end.y - 42.0f), colors);
    }

    // Подсказка в центре, если мир еще не открыт
    if (state.session == nullptr) {
        const char* empty_msg = "Откройте мир, чтобы увидеть 2D-карту и выделить область для 3D/экспорта";
        const ImVec2 ts = ImGui::CalcTextSize(empty_msg);
        const ImVec2 pos(
            canvas_pos.x + (canvas_size.x - ts.x) * 0.5f,
            canvas_pos.y + (canvas_size.y - ts.y) * 0.5f);
        dl->AddRectFilled(
            ImVec2(pos.x - 10.0f, pos.y - 6.0f),
            ImVec2(pos.x + ts.x + 10.0f, pos.y + ts.y + 6.0f),
            IM_COL32(18, 20, 24, 210),
            2.0f);
        dl->AddText(pos, ImGui::ColorConvertFloat4ToU32(colors.text_muted), empty_msg);
    }

    dl->PopClipRect();

    // Карточка «Загрузка по запросу», если мир открыт, но 2D-карта ещё не строилась (без холостого авто-рендера)
    if (state.session != nullptr && !state.map_2d_meta.valid && !state.is_map_job_running() &&
        canvas_size.x > 260.0f && canvas_size.y > 160.0f) {
        const float box_w = std::min(430.0f, canvas_size.x - 32.0f);
        ImGui::SetCursorScreenPos(ImVec2(
            canvas_pos.x + (canvas_size.x - box_w) * 0.5f,
            canvas_pos.y + (canvas_size.y - 160.0f) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.11f, 0.14f, 0.94f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild(
                "##Map2DOnDemandCard",
                ImVec2(box_w, 0.0f),
                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                ImGuiWindowFlags_NoScrollbar)) {
            ImGui::TextColored(colors.accent, "Мир открыт — загрузка по запросу");
            ImGui::TextDisabled(
                "Регионов (.mca): %zu | Проиндексировано чанков: %zu%s",
                state.world_region_files.size(),
                state.world_existing_chunks.size(),
                state.world_is_partial_region_index ? " (ленивый индекс 1:1)" : "");
            ImGui::TextWrapped(
                "Автоматический холостой рендер отключён, чтобы огромные карты открывались мгновенно.");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
            if (ImGui::Button("Загрузить 2D-карту", ImVec2(170.0f, 28.0f))) {
                state.start_map_2d_job();
            }
            ImGui::PopStyleColor(3);
            ImGui::SameLine();
            if (ImGui::Button("Перейти в 3D", ImVec2(130.0f, 28.0f))) {
                state.set_viewport_mode(ViewportMode::Perspective3D);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // 3. Угловой HUD телеметрии 2D-карты
    const auto [lo, hi] = state.normalized_selection();
    const auto sel_w = static_cast<std::int64_t>(hi.x) - lo.x + 1;
    const auto sel_h = static_cast<std::int64_t>(hi.y) - lo.y + 1;
    const auto sel_l = static_cast<std::int64_t>(hi.z) - lo.z + 1;
    const std::int64_t sel_vol = sel_w * sel_h * sel_l;

    ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + 10.0f, canvas_pos.y + 10.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.12f, 0.86f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
    if (ImGui::BeginChild(
            "##ViewportTelemetryHud2D",
            ImVec2(0.0f, 0.0f),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
            ImGuiWindowFlags_NoScrollbar |
                ImGuiWindowFlags_NoScrollWithMouse |
                ImGuiWindowFlags_NoInputs)) {
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        ImGui::Text("РЕЖИМ     : 2D Карта | %.2f пикс/бл", view.pixels_per_block);

        const std::int32_t disp_x = canvas_hovered ? hover_bx : state.cursor_block.x;
        const std::int32_t disp_z = canvas_hovered ? hover_bz : state.cursor_block.z;
        const std::int32_t disp_cx = mmep::world::block_to_chunk(disp_x);
        const std::int32_t disp_cz = mmep::world::block_to_chunk(disp_z);
        const std::int32_t disp_rx = mmep::world::chunk_to_region(disp_cx);
        const std::int32_t disp_rz = mmep::world::chunk_to_region(disp_cz);

        if (auto surf_y = state.map_2d_meta.surface_y_at(disp_x, disp_z)) {
            ImGui::Text("КУРСОР    : X:%d Y:%d Z:%d | c(%d,%d) r.%d.%d",
                        disp_x, *surf_y, disp_z, disp_cx, disp_cz, disp_rx, disp_rz);
        } else {
            ImGui::Text("КУРСОР    : X:%d Y:-- Z:%d | c(%d,%d) r.%d.%d",
                        disp_x, disp_z, disp_cx, disp_cz, disp_rx, disp_rz);
        }

        if (state.map_2d_meta.valid) {
            ImGui::Text("2D-КАРТА  : %zu/%zu чанков (%dx%d) | Y:[%d..%d]",
                        state.map_2d_meta.chunks_rendered,
                        state.world_existing_chunks.size(),
                        state.map_2d_meta.width,
                        state.map_2d_meta.height,
                        state.map_2d_meta.min_surface_y,
                        state.map_2d_meta.max_surface_y);
        } else if (state.is_map_job_running()) {
            ImGui::TextColored(colors.accent, "2D-КАРТА  : сканирование чанков...");
        } else {
            ImGui::TextDisabled("2D-КАРТА  : нет данных");
        }

        ImGui::Text("ВЫДЕЛЕНИЕ : %lld x %lld x %lld (%lld бл.) | Y:[%d..%d]",
                    static_cast<long long>(sel_w),
                    static_cast<long long>(sel_h),
                    static_cast<long long>(sel_l),
                    static_cast<long long>(sel_vol),
                    lo.y,
                    hi.y);
        if (state.session != nullptr) {
            ImGui::Text("ИЗМЕРЕНИЕ : %s | VFS: %zu",
                        state.session->dimension().id.c_str(),
                        state.vfs_indexed_files);
        } else {
            ImGui::TextDisabled("ИЗМЕРЕНИЕ : не выбрано | VFS: %zu",
                                state.vfs_indexed_files);
        }
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

} // namespace mmep::desktop
