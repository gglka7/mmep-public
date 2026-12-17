// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_viewport.hpp"
#include "ui_icons.hpp"
#include "ui_panels.hpp"

#include <glm/glm.hpp>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace mmep::desktop {

namespace {

bool draw_viewport_toggle_chip(const char* label, bool active, const UiColors& colors) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_control);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.bg_subpanel);
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
    }
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor(4);
    return clicked;
}

void draw_view_mode_segment(
    UiIcon icon,
    const char* label,
    ViewportMode target,
    AppState& state,
    const UiColors& colors) {
    const bool active = (state.viewport_mode == target);
    if (draw_icon_small_button(icon, label, colors, active)) {
        state.set_viewport_mode(target);
    }
}

void draw_orientation_triad(ImDrawList* dl, ImVec2 center, const mmep::render::Camera& cam) {
    struct AxisItem {
        glm::vec3 view_dir;
        ImU32 color;
        const char* label;
    };

    const glm::mat3 rot = glm::mat3(cam.view_relative());
    std::array<AxisItem, 3> axes{{
        {rot * glm::vec3(1.0f, 0.0f, 0.0f), IM_COL32(220, 86, 86, 255), "X"},
        {rot * glm::vec3(0.0f, 1.0f, 0.0f), IM_COL32(94, 192, 110, 255), "Y"},
        {rot * glm::vec3(0.0f, 0.0f, 1.0f), IM_COL32(84, 148, 228, 255), "Z"},
    }};

    // Рисуем от дальних осей к ближним (в правостороннем view-пространстве взгляд вдоль -Z)
    std::sort(axes.begin(), axes.end(), [](const AxisItem& a, const AxisItem& b) {
        return a.view_dir.z < b.view_dir.z;
    });

    dl->AddCircleFilled(center, 30.0f, IM_COL32(18, 20, 24, 195), 28);
    dl->AddCircle(center, 30.0f, IM_COL32(48, 54, 66, 220), 28, 1.0f);

    constexpr float kAxisLen = 20.0f;
    for (const auto& axis : axes) {
        const ImVec2 tip(
            center.x + axis.view_dir.x * kAxisLen,
            center.y - axis.view_dir.y * kAxisLen);
        const ImVec2 label_pos(
            center.x + axis.view_dir.x * (kAxisLen + 6.5f) - 3.5f,
            center.y - axis.view_dir.y * (kAxisLen + 6.5f) - 6.5f);

        dl->AddLine(center, tip, axis.color, 2.0f);
        dl->AddCircleFilled(tip, 2.4f, axis.color, 10);
        dl->AddText(label_pos, axis.color, axis.label);
    }
}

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

bool is_fluid_walk_block(std::string_view id) noexcept {
    return id == "minecraft:water" ||
           id == "minecraft:lava" ||
           id == "minecraft:bubble_column" ||
           id == "minecraft:seagrass" ||
           id == "minecraft:tall_seagrass" ||
           id == "minecraft:kelp" ||
           id == "minecraft:kelp_plant";
}

bool is_passable_walk_block(const mmep::world::BlockState& st) noexcept {
    if (st.is_air()) {
        return true;
    }
    const std::string_view id = st.id;
    if (is_fluid_walk_block(id) ||
        id == "minecraft:light" ||
        id == "minecraft:structure_void" ||
        id == "minecraft:grass" ||
        id == "minecraft:short_grass" ||
        id == "minecraft:tall_grass" ||
        id == "minecraft:fern" ||
        id == "minecraft:large_fern" ||
        id == "minecraft:dead_bush" ||
        id == "minecraft:vine" ||
        id == "minecraft:snow" ||
        id == "minecraft:cobweb" ||
        id == "minecraft:sugar_cane" ||
        id == "minecraft:torch" ||
        id == "minecraft:wall_torch" ||
        id == "minecraft:soul_torch" ||
        id == "minecraft:redstone_torch" ||
        id == "minecraft:rail" ||
        id == "minecraft:powered_rail" ||
        id == "minecraft:detector_rail" ||
        id == "minecraft:activator_rail" ||
        id == "minecraft:lever" ||
        id == "minecraft:redstone_wire" ||
        id == "minecraft:tripwire") {
        return true;
    }
    static constexpr std::string_view kPassableSuffixes[] = {
        "_carpet", "_flower", "_tulip", "_sapling", "_mushroom",
        "_sign", "_banner", "_button", "_pressure_plate", "_torch",
        "_roots", "_sprouts", "_vines", "_vines_plant",
    };
    for (const auto suf : kPassableSuffixes) {
        if (id.ends_with(suf)) {
            return true;
        }
    }
    return false;
}

bool is_solid_world_block(mmep::world::WorldSession& session, std::int32_t x, std::int32_t y, std::int32_t z) {
    auto res = session.get_block(mmep::world::BlockPos{x, y, z});
    if (!res || res.value() == mmep::world::kAirStateId) {
        return false;
    }
    return !is_passable_walk_block(session.block_interner().get(res.value()));
}

bool is_fluid_world_block(mmep::world::WorldSession& session, std::int32_t x, std::int32_t y, std::int32_t z) {
    auto res = session.get_block(mmep::world::BlockPos{x, y, z});
    if (!res || res.value() == mmep::world::kAirStateId) {
        return false;
    }
    return is_fluid_walk_block(session.block_interner().get(res.value()).id);
}

constexpr double kWalkEyeHeight = 1.62;
constexpr double kWalkRadius = 0.28;
constexpr double kWalkHeight = 1.80;
constexpr double kWalkSkin = 0.0005;

bool aabb_collides_world(mmep::world::WorldSession& session, const glm::dvec3& feet) {
    const auto x0 = static_cast<std::int32_t>(std::floor(feet.x - kWalkRadius));
    const auto x1 = static_cast<std::int32_t>(std::floor(feet.x + kWalkRadius));
    const auto y0 = static_cast<std::int32_t>(std::floor(feet.y + kWalkSkin));
    const auto y1 = static_cast<std::int32_t>(std::floor(feet.y + kWalkHeight - kWalkSkin));
    const auto z0 = static_cast<std::int32_t>(std::floor(feet.z - kWalkRadius));
    const auto z1 = static_cast<std::int32_t>(std::floor(feet.z + kWalkRadius));

    for (std::int32_t y = y0; y <= y1; ++y) {
        for (std::int32_t z = z0; z <= z1; ++z) {
            for (std::int32_t x = x0; x <= x1; ++x) {
                if (is_solid_world_block(session, x, y, z)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool has_ground_support(mmep::world::WorldSession& session, const glm::dvec3& feet) {
    return aabb_collides_world(session, glm::dvec3(feet.x, feet.y - 0.02, feet.z));
}

void step_camera_walk_physics(
    AppState& state,
    double move_fwd,
    double move_right,
    bool jump_or_up,
    bool crouch_or_down,
    bool sprint,
    bool slow,
    float dt_seconds) {
    if (state.session == nullptr || state.is_job_running()) {
        return;
    }
    auto& session = *state.session;

    const double total_dt = std::clamp(static_cast<double>(dt_seconds), 0.001, 0.05);
    const int substeps = (total_dt > 0.018) ? 2 : 1;
    const double dt = total_dt / static_cast<double>(substeps);

    // Восстанавливаем точную физическую позицию стоп без визуального смещения плавного подъёма
    glm::dvec3 feet = state.camera.position() -
                      glm::dvec3(0.0, kWalkEyeHeight + state.camera_smooth_step_y, 0.0);

    // Если игрок включил физику внутри твёрдого блока — мягко поднимаем его до 4 блоков вверх
    if (aabb_collides_world(session, feet)) {
        for (int lift = 1; lift <= 4; ++lift) {
            const glm::dvec3 candidate(feet.x, std::floor(feet.y) + static_cast<double>(lift), feet.z);
            if (!aabb_collides_world(session, candidate)) {
                feet = candidate;
                break;
            }
        }
    }

    const glm::dvec3 h_fwd = state.camera.horizontal_forward();
    const glm::dvec3 r_dir = state.camera.right();
    glm::dvec3 wish = h_fwd * move_fwd + r_dir * move_right;
    const double wish_len = glm::length(wish);
    if (wish_len > 1e-6) {
        wish /= wish_len;
    }

    const double base_walk = std::clamp(static_cast<double>(state.settings.walk_speed), 2.0, 20.0);
    const double walk_speed = slow ? (base_walk * 0.42) : (sprint ? (base_walk * 1.85) : base_walk);

    for (int step = 0; step < substeps; ++step) {
        const auto bx = static_cast<std::int32_t>(std::floor(feet.x));
        const auto by_feet = static_cast<std::int32_t>(std::floor(feet.y + 0.25));
        const auto bz = static_cast<std::int32_t>(std::floor(feet.z));
        const bool in_fluid = is_fluid_world_block(session, bx, by_feet, bz);

        // Проверяем реальную опору под ногами (устраняет 1-кадровое дребезжание Y!)
        if (!in_fluid && state.camera_velocity.y <= 0.0) {
            state.camera_on_ground = has_ground_support(session, feet);
            if (state.camera_on_ground) {
                state.camera_velocity.y = 0.0;
            }
        }

        const double target_vx = wish.x * (in_fluid ? walk_speed * 0.65 : walk_speed);
        const double target_vz = wish.z * (in_fluid ? walk_speed * 0.65 : walk_speed);
        const double accel_rate = in_fluid ? 6.0 : (state.camera_on_ground ? 16.0 : 4.5);
        const double blend = 1.0 - std::exp(-accel_rate * dt);
        state.camera_velocity.x += (target_vx - state.camera_velocity.x) * blend;
        state.camera_velocity.z += (target_vz - state.camera_velocity.z) * blend;

        if (in_fluid) {
            state.camera_on_ground = false;
            double target_vy = -1.6;
            if (jump_or_up) {
                target_vy = 4.5;
            } else if (crouch_or_down) {
                target_vy = -4.5;
            }
            state.camera_velocity.y += (target_vy - state.camera_velocity.y) * (1.0 - std::exp(-8.0 * dt));
        } else if (jump_or_up && state.camera_on_ground) {
            state.camera_velocity.y = 8.6;
            state.camera_on_ground = false;
        } else if (!state.camera_on_ground) {
            state.camera_velocity.y = std::max(-48.0, state.camera_velocity.y - 25.0 * dt);
        }

        // Ось X (с плавным авто-подъёмом на 1 блок)
        if (std::fabs(state.camera_velocity.x) > 1e-5) {
            const glm::dvec3 try_x(feet.x + state.camera_velocity.x * dt, feet.y, feet.z);
            if (!aabb_collides_world(session, try_x)) {
                feet.x = try_x.x;
            } else if (state.camera_on_ground || in_fluid) {
                const double lifted_y = std::floor(feet.y + kWalkSkin) + 1.0;
                const glm::dvec3 step_up(try_x.x, lifted_y, feet.z);
                const glm::dvec3 head_clear(feet.x, lifted_y, feet.z);
                if (!aabb_collides_world(session, head_clear) && !aabb_collides_world(session, step_up)) {
                    const double dy = lifted_y - feet.y;
                    feet.x = step_up.x;
                    feet.y = lifted_y;
                    state.camera_smooth_step_y = std::clamp(state.camera_smooth_step_y - dy, -1.2, 0.5);
                } else {
                    state.camera_velocity.x = 0.0;
                }
            } else {
                state.camera_velocity.x = 0.0;
            }
        }

        // Ось Z (с плавным авто-подъёмом на 1 блок)
        if (std::fabs(state.camera_velocity.z) > 1e-5) {
            const glm::dvec3 try_z(feet.x, feet.y, feet.z + state.camera_velocity.z * dt);
            if (!aabb_collides_world(session, try_z)) {
                feet.z = try_z.z;
            } else if (state.camera_on_ground || in_fluid) {
                const double lifted_y = std::floor(feet.y + kWalkSkin) + 1.0;
                const glm::dvec3 step_up(feet.x, lifted_y, try_z.z);
                const glm::dvec3 head_clear(feet.x, lifted_y, feet.z);
                if (!aabb_collides_world(session, head_clear) && !aabb_collides_world(session, step_up)) {
                    const double dy = lifted_y - feet.y;
                    feet.z = step_up.z;
                    feet.y = lifted_y;
                    state.camera_smooth_step_y = std::clamp(state.camera_smooth_step_y - dy, -1.2, 0.5);
                } else {
                    state.camera_velocity.z = 0.0;
                }
            } else {
                state.camera_velocity.z = 0.0;
            }
        }

        // Ось Y (гравитация, чистое приземление без отскока и потолок)
        if (std::fabs(state.camera_velocity.y) > 1e-6) {
            const double next_y = feet.y + state.camera_velocity.y * dt;
            const glm::dvec3 try_y(feet.x, next_y, feet.z);
            if (!aabb_collides_world(session, try_y)) {
                feet.y = next_y;
                state.camera_on_ground = false;
                const double floor_guard = static_cast<double>(state.world_bounds_min_y) - 24.0;
                if (feet.y < floor_guard) {
                    feet.y = floor_guard;
                    state.camera_velocity.y = 0.0;
                    state.camera_on_ground = true;
                }
            } else if (state.camera_velocity.y < 0.0) {
                feet.y = std::floor(next_y + kWalkSkin) + 1.0;
                state.camera_velocity.y = 0.0;
                state.camera_on_ground = true;
            } else {
                state.camera_velocity.y = 0.0;
            }
        } else if (!in_fluid && !has_ground_support(session, feet)) {
            state.camera_on_ground = false;
        }
    }

    // Плавное сглаживание высоты глаз после авто-подъёма на ступеньку (~80 мс)
    state.camera_smooth_step_y *= std::exp(-18.0 * total_dt);
    if (std::fabs(state.camera_smooth_step_y) < 1e-4) {
        state.camera_smooth_step_y = 0.0;
    }

    state.camera.set_position(feet + glm::dvec3(0.0, kWalkEyeHeight + state.camera_smooth_step_y, 0.0));

    const bool still_moving =
        wish_len > 1e-4 ||
        jump_or_up ||
        crouch_or_down ||
        !state.camera_on_ground ||
        std::fabs(state.camera_smooth_step_y) > 1e-3 ||
        glm::length(state.camera_velocity) > 0.03;
    if (still_moving) {
        state.camera_interaction_active = true;
    } else {
        state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    }
}

void handle_viewport_camera_input(
    AppState& state,
    bool canvas_hovered,
    bool viewport_focused,
    float canvas_h,
    float dt_seconds) {
    const ImGuiIO& io = ImGui::GetIO();

    if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        state.viewport_dragging_rmb = true;
        ImGui::SetWindowFocus();
    }
    if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && !io.KeyShift) {
        state.viewport_dragging_mmb = true;
        ImGui::SetWindowFocus();
    }
    if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ImGui::SetWindowFocus();
    }

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        state.viewport_dragging_rmb = false;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
        state.viewport_dragging_mmb = false;
    }

    const bool is_ortho = state.camera.is_ortho();

    const double mouse_dx = state.relative_mouse_active
        ? state.relative_mouse_dx
        : static_cast<double>(io.MouseDelta.x);
    const double mouse_dy = state.relative_mouse_active
        ? state.relative_mouse_dy
        : static_cast<double>(io.MouseDelta.y);

    if (state.viewport_dragging_rmb) {
        state.camera_interaction_active = true;
        if (std::fabs(mouse_dx) > 0.0 || std::fabs(mouse_dy) > 0.0) {
            if (!is_ortho || io.KeyAlt) {
                const double sens = std::clamp(static_cast<double>(state.settings.mouse_sensitivity), 0.05, 1.0);
                const double y_sign = state.settings.invert_mouse_y ? 1.0 : -1.0;
                state.camera.look_delta(
                    mouse_dx * sens,
                    mouse_dy * sens * y_sign);
            } else {
                state.camera.pan_screen(
                    mouse_dx,
                    mouse_dy,
                    canvas_h);
            }
        }
    }

    if (state.viewport_dragging_mmb) {
        state.camera_interaction_active = true;
        if (std::fabs(mouse_dx) > 0.0 || std::fabs(mouse_dy) > 0.0) {
            state.camera.pan_screen(
                mouse_dx,
                mouse_dy,
                canvas_h);
        }
    }

    if ((canvas_hovered || state.relative_mouse_active) && std::fabs(io.MouseWheel) > 1e-4f) {
        state.camera_interaction_active = true;
        if (!is_ortho && state.viewport_dragging_rmb) {
            const float min_s = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
            const float max_s = std::clamp(state.settings.camera_speed_max, std::max(min_s + 1.0f, 50.0f), 5000.0f);
            const float scaled = state.camera_speed * std::pow(1.20f, io.MouseWheel);
            state.camera_speed = std::clamp(scaled, min_s, max_s);
        } else if (!is_ortho) {
            const double dolly_step = std::max(4.0, static_cast<double>(state.camera_speed) * 0.25);
            state.camera.translate_world(
                state.camera.forward() * (static_cast<double>(io.MouseWheel) * dolly_step));
        } else {
            state.camera.zoom_ortho(static_cast<double>(io.MouseWheel));
        }
    }

    const bool can_use_keys =
        !io.WantTextInput &&
        !io.KeyCtrl &&
        (viewport_focused || canvas_hovered || state.viewport_dragging_rmb || state.viewport_dragging_mmb);

    double move_fwd = 0.0;
    double move_right = 0.0;
    double move_up = 0.0;
    bool jump_or_up = false;
    bool crouch_or_down = false;

    if (can_use_keys) {
        const auto& kb = state.settings.keys;
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) ||
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.cycle_viewport_mode), false)) {
            state.cycle_viewport_mode();
            state.camera_interaction_active = true;
            return;
        }
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.open_command_bar), false) ||
            ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false)) {
            state.show_command_bar = !state.show_command_bar;
            if (state.show_command_bar) {
                state.focus_command_bar_input = true;
                if (state.command_bar_input.empty()) {
                    state.command_bar_input = "/";
                }
            }
            return;
        }
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.toggle_hd_frame), false)) {
            state.hd_screenshot.show_frame_overlay = !state.hd_screenshot.show_frame_overlay;
            state.camera_interaction_active = true;
        }
        if (is_ortho) {
            if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
                state.camera.rotate_iso_90(-1);
                state.camera_interaction_active = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) {
                state.camera.rotate_iso_90(+1);
                state.camera_interaction_active = true;
            }
        } else if (!io.KeyAlt && ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.toggle_walk_physics), false)) {
            state.camera_walk_physics = !state.camera_walk_physics;
            state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            state.camera_on_ground = false;
            state.camera_smooth_step_y = 0.0;
            state.camera_interaction_active = true;
            state.log_status(
                StatusSeverity::Info,
                state.camera_walk_physics
                    ? "Интерактивная физика ходьбы включена (WASD + Space прыжок, Shift бег)."
                    : "Свободный полёт камеры включён.");
        }
        if (kb.focus_selection != static_cast<int>(ImGuiKey_None) &&
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.focus_selection), false)) {
            if (io.KeyShift || state.editor_tool == EditorTool::SelectBox) {
                state.focus_camera_on_selection();
                const auto [flo, fhi] = state.normalized_selection();
                state.log_status(
                    StatusSeverity::Info,
                    "Фокус на области выделения [(" + std::to_string(flo.x) + "," + std::to_string(flo.y) + "," +
                        std::to_string(flo.z) + ")..(" + std::to_string(fhi.x) + "," + std::to_string(fhi.y) + "," +
                        std::to_string(fhi.z) + ")]");
                state.camera_interaction_active = true;
            } else if (state.hover_hit_3d.has_value()) {
                const auto hb = state.hover_hit_3d->block;
                state.focus_camera_on_block(hb);
                state.log_status(
                    StatusSeverity::Info,
                    "Фокус на блоке под курсором (" + std::to_string(hb.x) + ", " +
                        std::to_string(hb.y) + ", " + std::to_string(hb.z) + ")");
                state.camera_interaction_active = true;
            } else {
                state.log_status(
                    StatusSeverity::Info,
                    "Фокус (" + std::string(key_display_name(kb.focus_selection)) +
                        "): наведите курсор на блок или нажмите Shift+" +
                        std::string(key_display_name(kb.focus_selection)) + " для перехода к выделению.");
            }
        }
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.tool_select), false)) {
            state.editor_tool = EditorTool::SelectBox;
        }

        if (ImGui::IsKeyDown(ImGuiKey_W)) {
            move_fwd += 1.0;
        }
        if (ImGui::IsKeyDown(ImGuiKey_S)) {
            move_fwd -= 1.0;
        }
        if (ImGui::IsKeyDown(ImGuiKey_D)) {
            move_right += 1.0;
        }
        if (ImGui::IsKeyDown(ImGuiKey_A)) {
            move_right -= 1.0;
        }

        if (!is_ortho) {
            ImGuiKey key_up = static_cast<ImGuiKey>(kb.fly_up);
            ImGuiKey key_dn = static_cast<ImGuiKey>(kb.fly_down);
            if (state.settings.swap_qe_vertical &&
                key_up == ImGuiKey_E && key_dn == ImGuiKey_Q) {
                key_up = ImGuiKey_Q;
                key_dn = ImGuiKey_E;
            }
            if (ImGui::IsKeyDown(key_up) || ImGui::IsKeyDown(ImGuiKey_Space)) {
                move_up += 1.0;
                jump_or_up = true;
            }
            if (ImGui::IsKeyDown(key_dn) || ImGui::IsKeyDown(ImGuiKey_C)) {
                move_up -= 1.0;
                crouch_or_down = true;
            }
        } else {
            if (ImGui::IsKeyDown(ImGuiKey_Space)) {
                move_up += 1.0;
            }
            if (ImGui::IsKeyDown(ImGuiKey_C)) {
                move_up -= 1.0;
            }
        }
    }

    if (!is_ortho && state.camera_walk_physics && state.session != nullptr && !state.is_job_running()) {
        step_camera_walk_physics(
            state,
            move_fwd,
            move_right,
            jump_or_up,
            crouch_or_down,
            io.KeyShift,
            io.KeyAlt,
            dt_seconds);
        return;
    }

    if (move_fwd != 0.0 || move_right != 0.0 || move_up != 0.0) {
        state.camera_interaction_active = true;
        const double dt = std::clamp(static_cast<double>(dt_seconds), 0.001, 0.05);
        double speed = is_ortho
            ? std::max(static_cast<double>(state.camera_speed), state.camera.ortho_height() * 0.70)
            : static_cast<double>(state.camera_speed);
        if (io.KeyShift) {
            speed *= std::clamp(static_cast<double>(state.settings.camera_sprint_multiplier), 1.5, 10.0);
        }
        if (io.KeyAlt) {
            speed *= std::clamp(static_cast<double>(state.settings.camera_slow_multiplier), 0.05, 0.8);
        }
        state.camera.move_local(move_fwd * speed * dt, move_right * speed * dt, move_up * speed * dt);
    }
}

struct SelectionFaceHit {
    int face = -1; // 0=-X, 1=+X, 2=-Y, 3=+Y, 4=-Z, 5=+Z
    double t = 0.0;
    glm::dvec3 point{0.0, 0.0, 0.0};
};

std::optional<SelectionFaceHit> raycast_selection_box_face(
    const mmep::render::Ray64& ray,
    mmep::world::BlockPos lo,
    mmep::world::BlockPos hi) noexcept {
    const glm::dvec3 bmin(static_cast<double>(lo.x), static_cast<double>(lo.y), static_cast<double>(lo.z));
    const glm::dvec3 bmax(
        static_cast<double>(hi.x + 1),
        static_cast<double>(hi.y + 1),
        static_cast<double>(hi.z + 1));

    std::optional<SelectionFaceHit> best;
    auto test_plane = [&](int face, int axis, double plane_val) {
        const double dir_a = ray.direction[axis];
        if (std::fabs(dir_a) < 1e-8) {
            return;
        }
        const double t = (plane_val - ray.origin[axis]) / dir_a;
        if (t <= 0.05) {
            return;
        }
        const glm::dvec3 pt = ray.origin + ray.direction * t;
        constexpr double kPad = 0.35;
        const int a1 = (axis + 1) % 3;
        const int a2 = (axis + 2) % 3;
        if (pt[a1] >= bmin[a1] - kPad && pt[a1] <= bmax[a1] + kPad &&
            pt[a2] >= bmin[a2] - kPad && pt[a2] <= bmax[a2] + kPad) {
            if (!best.has_value() || t < best->t) {
                best = SelectionFaceHit{face, t, pt};
            }
        }
    };

    test_plane(0, 0, bmin.x);
    test_plane(1, 0, bmax.x);
    test_plane(2, 1, bmin.y);
    test_plane(3, 1, bmax.y);
    test_plane(4, 2, bmin.z);
    test_plane(5, 2, bmax.z);
    return best;
}

std::optional<double> closest_param_on_axis_to_ray(
    const glm::dvec3& axis_origin,
    const glm::dvec3& axis_dir,
    const mmep::render::Ray64& ray) noexcept {
    const glm::dvec3 w0 = axis_origin - ray.origin;
    const double b = glm::dot(axis_dir, ray.direction);
    const double d = glm::dot(axis_dir, w0);
    const double e = glm::dot(ray.direction, w0);
    const double denom = 1.0 - b * b;
    if (denom < 1e-5) {
        return std::nullopt;
    }
    return (b * e - d) / denom;
}

const char* selection_face_label(int face) noexcept {
    switch (face) {
        case 0: return "Грань -X (Запад)";
        case 1: return "Грань +X (Восток)";
        case 2: return "Грань -Y (Низ)";
        case 3: return "Грань +Y (Верх)";
        case 4: return "Грань -Z (Север)";
        case 5: return "Грань +Z (Юг)";
        default: return "";
    }
}

bool handle_selection_face_drag_3d(
    AppState& state,
    const mmep::render::Ray64& ray,
    bool canvas_hovered) {
    const ImGuiIO& io = ImGui::GetIO();

    if (state.dragging_selection_face >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            state.editor_tool != EditorTool::SelectBox ||
            !state.viewport_show_selection_box) {
            state.dragging_selection_face = -1;
            return false;
        }
        state.camera_interaction_active = true;
        state.hovered_selection_face = state.dragging_selection_face;

        if (auto cur_t = closest_param_on_axis_to_ray(
                state.drag_face_axis_origin, state.drag_face_axis_dir, ray)) {
            const auto delta = static_cast<std::int32_t>(std::llround(*cur_t - state.drag_face_start_t));
            const auto [lo, hi] = state.normalized_selection();
            state.selection_min = lo;
            state.selection_max = hi;
            switch (state.dragging_selection_face) {
                case 0: state.selection_min.x = std::min(state.selection_max.x, state.drag_face_start_coord - delta); break;
                case 1: state.selection_max.x = std::max(state.selection_min.x, state.drag_face_start_coord + delta); break;
                case 2: state.selection_min.y = std::min(state.selection_max.y, state.drag_face_start_coord - delta); break;
                case 3: state.selection_max.y = std::max(state.selection_min.y, state.drag_face_start_coord + delta); break;
                case 4: state.selection_min.z = std::min(state.selection_max.z, state.drag_face_start_coord - delta); break;
                case 5: state.selection_max.z = std::max(state.selection_min.z, state.drag_face_start_coord + delta); break;
                default: break;
            }
        }
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        return true;
    }

    state.hovered_selection_face = -1;
    if (!canvas_hovered ||
        state.editor_tool != EditorTool::SelectBox ||
        !state.viewport_show_selection_box ||
        io.KeyAlt || io.KeyCtrl || io.KeyShift) {
        return false;
    }

    const auto [lo, hi] = state.normalized_selection();
    const auto face_hit = raycast_selection_box_face(ray, lo, hi);
    if (!face_hit.has_value()) {
        return false;
    }

    state.hovered_selection_face = face_hit->face;
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state.selection_min = lo;
        state.selection_max = hi;
        state.dragging_selection_face = face_hit->face;
        state.drag_face_axis_origin = face_hit->point;
        switch (face_hit->face) {
            case 0: state.drag_face_axis_dir = glm::dvec3(-1.0, 0.0, 0.0); state.drag_face_start_coord = lo.x; break;
            case 1: state.drag_face_axis_dir = glm::dvec3(1.0, 0.0, 0.0);  state.drag_face_start_coord = hi.x; break;
            case 2: state.drag_face_axis_dir = glm::dvec3(0.0, -1.0, 0.0); state.drag_face_start_coord = lo.y; break;
            case 3: state.drag_face_axis_dir = glm::dvec3(0.0, 1.0, 0.0);  state.drag_face_start_coord = hi.y; break;
            case 4: state.drag_face_axis_dir = glm::dvec3(0.0, 0.0, -1.0); state.drag_face_start_coord = lo.z; break;
            case 5: state.drag_face_axis_dir = glm::dvec3(0.0, 0.0, 1.0);  state.drag_face_start_coord = hi.z; break;
            default: break;
        }
        state.drag_face_start_t =
            closest_param_on_axis_to_ray(state.drag_face_axis_origin, state.drag_face_axis_dir, ray).value_or(0.0);
        state.camera_interaction_active = true;
        return true;
    }

    return false;
}

void handle_viewport_3d_editing(
    AppState& state,
    const UiColors& colors,
    const ImVec2& canvas_pos,
    const ImVec2& canvas_size,
    bool canvas_hovered,
    bool viewport_focused) {
    const ImGuiIO& io = ImGui::GetIO();
    state.ghost_preview = mmep::render::GhostPreviewParams{};

    // Завершаем мазок кисти при отпускании ЛКМ (даже если курсор вышел за пределы полотна)
    if (state.viewport_brush_dragging && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        state.end_brush_stroke();
    }

    // Горячие клавиши радиуса кисти (настраиваемые)
    if (!io.WantTextInput && !io.KeyCtrl && (viewport_focused || canvas_hovered)) {
        const auto& kb = state.settings.keys;
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.brush_smaller), true)) {
            state.brush_radius = std::clamp(state.brush_radius - 1, 1, 64);
            state.camera_interaction_active = true;
        }
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.brush_larger), true)) {
            state.brush_radius = std::clamp(state.brush_radius + 1, 1, 64);
            state.camera_interaction_active = true;
        }
    }

    const bool dragging_face = (state.dragging_selection_face >= 0);
    if ((!canvas_hovered && !dragging_face) ||
        state.viewport_dragging_rmb ||
        state.viewport_dragging_mmb ||
        state.session == nullptr ||
        !state.has_loaded_3d_scene ||
        !state.has_loaded_3d_bounds ||
        state.is_job_running()) {
        if (!canvas_hovered) {
            state.hover_hit_3d.reset();
            state.hover_block_label.clear();
            state.hover_biome_label.clear();
        }
        if (dragging_face && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            state.dragging_selection_face = -1;
        }
        return;
    }

    // 1. 64-битный Amanatides & Woo DDA рейкаст через Camera::screen_ray()
    const float ndc_x = ((io.MousePos.x - canvas_pos.x) / std::max(1.0f, canvas_size.x)) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - ((io.MousePos.y - canvas_pos.y) / std::max(1.0f, canvas_size.y)) * 2.0f;
    const float aspect = std::max(0.05f, canvas_size.x / std::max(1.0f, canvas_size.y));

    const mmep::render::Ray64 ray = state.camera.screen_ray(ndc_x, ndc_y, aspect);

    // 1a. Интерактивное перетягивание граней рамки выделения (как в Mine-imator)
    if (handle_selection_face_drag_3d(state, ray, canvas_hovered)) {
        state.hover_hit_3d.reset();
        return;
    }
    if (!canvas_hovered) {
        return;
    }

    mmep::render::RaycastOptions ray_opts{};
    ray_opts.max_distance = state.camera.is_ortho() ? 8192.0 : 512.0;
    ray_opts.max_steps = state.camera.is_ortho() ? 4096 : 1024;
    ray_opts.include_fluids = state.mesh_options.include_fluids;
    // КРИТИЧНО: никогда не читаем .mca с диска на ховере 60 FPS (исправляет просадку FPS после Stop!)
    ray_opts.cached_chunks_only = true;
    ray_opts.allowed_chunks = state.loaded_3d_chunks.empty() ? nullptr : &state.loaded_3d_chunks;

    const auto hit = mmep::render::raycast_world_box(
        *state.session, ray, state.loaded_3d_min, state.loaded_3d_max, ray_opts);
    state.hover_hit_3d = hit;

    if (!hit.has_value()) {
        state.hover_block_label.clear();
        state.hover_biome_label.clear();
        return;
    }

    state.hover_block_label = state.session->block_interner().get(hit->state_id).display_key();
    const mmep::world::ChunkPos hit_cpos{
        mmep::world::block_to_chunk(hit->block.x),
        mmep::world::block_to_chunk(hit->block.z),
    };
    if (auto ch = state.session->find_loaded_chunk_shared(hit_cpos)) {
        const auto bid = ch->get_biome(
            mmep::world::block_local_in_section(hit->block.x),
            hit->block.y,
            mmep::world::block_local_in_section(hit->block.z));
        state.hover_biome_label = state.session->biome_interner().get(bid);
    } else {
        state.hover_biome_label.clear();
    }

    // 2. Построение Ghost-превью активного инструмента
    auto& ghost = state.ghost_preview;
    ghost.has_hit_face = true;
    ghost.hit_block = hit->block;
    ghost.hit_normal = hit->face_normal;

    const bool is_brush_tool =
        (state.editor_tool == EditorTool::BrushCube ||
         state.editor_tool == EditorTool::BrushSphere ||
         state.editor_tool == EditorTool::BrushSmooth ||
         state.editor_tool == EditorTool::BrushBiome);

    const bool wasd_flying =
        ImGui::IsKeyDown(ImGuiKey_W) || ImGui::IsKeyDown(ImGuiKey_A) ||
        ImGui::IsKeyDown(ImGuiKey_S) || ImGui::IsKeyDown(ImGuiKey_D);
    const bool erase_brush = state.brush_eraser_mode || (io.KeyShift && !wasd_flying);
    mmep::world::BlockPos action_center = hit->block;
    if (state.editor_tool == EditorTool::SelectBox) {
        if (io.KeyAlt && io.KeyShift) {
            ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
            ghost.center = hit->block;
            ghost.color = {0.92f, 0.34f, 0.34f, 0.95f}; // Удаление блока
        } else if (io.KeyAlt) {
            ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
            ghost.center = hit->adjacent;
            ghost.color = {0.32f, 0.86f, 0.56f, 0.95f}; // Установка блока
        } else {
            ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
            ghost.center = hit->block;
            ghost.color = {colors.accent.x, colors.accent.y, colors.accent.z, 0.90f};
        }
    } else if (state.editor_tool == EditorTool::Eyedropper) {
        ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
        ghost.center = hit->block;
        ghost.color = {0.35f, 0.80f, 0.96f, 0.95f};
    } else if (state.editor_tool == EditorTool::BrushCube) {
        action_center = (state.mask_only_air && !erase_brush) ? hit->adjacent : hit->block;
        ghost.kind = mmep::render::GhostPreviewKind::CubeBrush;
        ghost.center = action_center;
        ghost.radius = state.brush_radius;
        ghost.color = erase_brush
            ? std::array<float, 4>{0.92f, 0.34f, 0.34f, 0.95f}
            : std::array<float, 4>{0.34f, 0.86f, 0.62f, 0.95f};
    } else if (state.editor_tool == EditorTool::BrushSphere) {
        action_center = (state.mask_only_air && !erase_brush) ? hit->adjacent : hit->block;
        ghost.kind = mmep::render::GhostPreviewKind::SphereBrush;
        ghost.center = action_center;
        ghost.radius = state.brush_radius;
        ghost.color = erase_brush
            ? std::array<float, 4>{0.92f, 0.34f, 0.34f, 0.95f}
            : std::array<float, 4>{0.34f, 0.86f, 0.62f, 0.95f};
    } else if (state.editor_tool == EditorTool::BrushSmooth) {
        action_center = hit->block;
        ghost.kind = mmep::render::GhostPreviewKind::SphereBrush;
        ghost.center = action_center;
        ghost.radius = state.brush_radius;
        ghost.color = {0.42f, 0.72f, 0.96f, 0.95f};
    } else if (state.editor_tool == EditorTool::BrushBiome) {
        action_center = hit->block;
        ghost.kind = mmep::render::GhostPreviewKind::SphereBrush;
        ghost.center = action_center;
        ghost.radius = state.brush_radius;
        ghost.color = {0.32f, 0.88f, 0.76f, 0.95f};
    } else if (state.editor_tool == EditorTool::PasteStamp) {
        if (state.clipboard.has_value() && !state.clipboard->empty()) {
            const auto target = io.KeyShift ? hit->block : hit->adjacent;
            ghost.kind = mmep::render::GhostPreviewKind::ClipboardBox;
            ghost.center = state.resolve_clipboard_paste_anchor(target);
            ghost.box_size = glm::ivec3(
                state.clipboard->width,
                state.clipboard->height,
                state.clipboard->length);
            ghost.orientation_turns = state.clipboard_rotation_turns;
            ghost.color = {0.96f, 0.74f, 0.24f, 0.96f};
        } else {
            ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
            ghost.center = hit->adjacent;
            ghost.color = {0.90f, 0.55f, 0.20f, 0.85f};
        }
    }

    // 3. Быстрая пипетка (Shift+СКМ или клавиша I), поворот штампа (R / Shift+R) и удаление блока (Delete / X)
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && io.KeyShift) {
        state.pick_eyedropper_at(hit->block);
        state.camera_interaction_active = true;
        return;
    }
    if (!io.WantTextInput && !io.KeyCtrl) {
        if (state.editor_tool == EditorTool::PasteStamp &&
            state.clipboard.has_value() &&
            ImGui::IsKeyPressed(ImGuiKey_R, false)) {
            state.rotate_clipboard_90(io.KeyShift ? -1 : +1);
            state.camera_interaction_active = true;
            return;
        }
        const auto& kb = state.settings.keys;
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.tool_eyedropper), false)) {
            state.pick_eyedropper_at(hit->block);
            state.camera_interaction_active = true;
            return;
        }
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.delete_selection), false) ||
            ImGui::IsKeyPressed(ImGuiKey_X, false)) {
            state.break_single_block_at(hit->block);
            state.camera_interaction_active = true;
            return;
        }
    }

    // 4. Действие по ЛКМ (выбор/углы/блок, пипетка, штамп или мазок 3D-кисти)
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state.camera_interaction_active = true;
        if (state.editor_tool == EditorTool::SelectBox) {
            if (io.KeyAlt && io.KeyShift) {
                state.break_single_block_at(hit->block);
            } else if (io.KeyAlt) {
                state.place_single_block_at(hit->adjacent);
            } else if (io.KeyShift) {
                state.selection_min = hit->block;
                state.cursor_block = hit->block;
            } else if (io.KeyCtrl) {
                state.selection_max = hit->block;
                state.cursor_block = hit->block;
            } else {
                state.cursor_block = hit->block;
            }
        } else if (state.editor_tool == EditorTool::Eyedropper) {
            state.pick_eyedropper_at(hit->block);
        } else if (state.editor_tool == EditorTool::PasteStamp) {
            const auto target = io.KeyShift ? hit->block : hit->adjacent;
            state.cursor_block = target;
            state.paste_clipboard_at(target);
        } else if (is_brush_tool) {
            state.viewport_brush_dragging = true;
            state.begin_brush_stroke();
            state.apply_active_brush_at(action_center, erase_brush);
            state.last_brush_stamp_pos = action_center;
        }
    } else if (state.viewport_brush_dragging && is_brush_tool && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const int min_step = std::max(1, state.brush_radius / 2);
        bool far_enough = !state.last_brush_stamp_pos.has_value();
        if (state.last_brush_stamp_pos.has_value()) {
            const int dx = action_center.x - state.last_brush_stamp_pos->x;
            const int dy = action_center.y - state.last_brush_stamp_pos->y;
            const int dz = action_center.z - state.last_brush_stamp_pos->z;
            far_enough = (dx * dx + dy * dy + dz * dz) >= (min_step * min_step);
        }
        if (far_enough) {
            state.apply_active_brush_at(action_center, erase_brush);
            state.last_brush_stamp_pos = action_center;
            state.camera_interaction_active = true;
        }
    }
}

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
        (viewport_focused || canvas_hovered || view.dragging_pan || view.dragging_select);
    if (can_use_keys) {
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
            state.cycle_viewport_mode();
            state.camera_interaction_active = true;
        } else if (state.settings.keys.focus_selection != static_cast<int>(ImGuiKey_None) &&
                   ImGui::IsKeyPressed(static_cast<ImGuiKey>(state.settings.keys.focus_selection), false)) {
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
        const double map_x0 = static_cast<double>(state.map_2d_meta.origin_block_x());
        const double map_z0 = static_cast<double>(state.map_2d_meta.origin_block_z());
        const double map_x1 = map_x0 + static_cast<double>(state.map_2d_meta.width);
        const double map_z1 = map_z0 + static_cast<double>(state.map_2d_meta.height);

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

} // namespace

void draw_center_viewport(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    float dt_seconds) {
    state.camera_interaction_active = false;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);

    if (ImGui::Begin("Вьюпорт###CenterViewport", nullptr, ImGuiWindowFlags_NoCollapse)) {
        const ImVec2 total_avail = ImGui::GetContentRegionAvail();
        const float toolbar_h = ImGui::GetFrameHeight() + 8.0f;
        const float est_canvas_w = std::max(120.0f, total_avail.x);
        const float est_canvas_h = std::max(120.0f, total_avail.y - toolbar_h);

        // 1. Единая шапка вьюпорта в стиле Blender (переключатель вида + компактные действия)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_header);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 4.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
        if (ImGui::BeginChild(
                "##ViewportToolbar",
                ImVec2(0.0f, toolbar_h),
                ImGuiChildFlags_None,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            const bool is_map2d = (state.viewport_mode == ViewportMode::Map2D);
            const bool is_persp = (state.viewport_mode == ViewportMode::Perspective3D);
            const bool is_topdown = (state.viewport_mode == ViewportMode::TopDownOrtho3D);
            const bool is_indev = (state.viewport_mode == ViewportMode::IsometricIndev);
            const bool streaming = state.is_streaming_3d_running();
            const bool non_stream_busy = state.is_job_running() && !streaming;

            // Сегментированный переключатель вида в шапке вьюпорта с векторными иконками (2D / 3D / 2.5D)
            draw_view_mode_segment(UiIcon::Map2D, "2D", ViewportMode::Map2D, state, colors);
            ImGui::SameLine(0.0f, 2.0f);
            draw_view_mode_segment(UiIcon::Cube3D, "3D", ViewportMode::Perspective3D, state, colors);
            ImGui::SameLine(0.0f, 2.0f);
            draw_view_mode_segment(UiIcon::Isometric, "2.5D", ViewportMode::IsometricIndev, state, colors);

            ImGui::SameLine(0.0f, 8.0f);
            ImGui::TextDisabled("|");
            ImGui::SameLine(0.0f, 8.0f);

            if (is_map2d) {
                if (ImGui::Button("Фокус")) {
                    state.focus_map_2d_on_selection(est_canvas_w, est_canvas_h);
                    state.log_status(StatusSeverity::Info, "2D-карта: фокус на области выделения.");
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Центрировать 2D-карту на области выделения (%s)",
                                      key_display_name(state.settings.keys.focus_selection));
                }
                ImGui::SameLine();
                if (ImGui::Button("Весь мир")) {
                    state.fit_map_2d_to_world(est_canvas_w, est_canvas_h);
                }
                ImGui::SameLine();
                const bool can_refresh_map =
                    (state.session != nullptr && !state.is_map_job_running());
                ImGui::BeginDisabled(!can_refresh_map);
                if (ImGui::Button("Обновить")) {
                    state.start_map_2d_job();
                }
                ImGui::EndDisabled();

                ImGui::SameLine(0.0f, 8.0f);
                ImGui::TextDisabled("|");
                ImGui::SameLine(0.0f, 8.0f);

                const bool can_3d = (state.session != nullptr && !non_stream_busy);
                ImGui::BeginDisabled(!can_3d);
                if (ImGui::Button("Открыть 3D здесь")) {
                    const auto cx = static_cast<std::int32_t>(std::floor(state.map_2d_view.center_x));
                    const auto cz = static_cast<std::int32_t>(std::floor(state.map_2d_view.center_z));
                    const std::int32_t surf_hi = state.map_2d_meta.surface_y_range_in_box(
                        cx - 24, cz - 24, cx + 24, cz + 24)
                        .value_or(std::make_pair(state.world_bounds_min_y, state.world_bounds_max_y))
                        .second;
                    const mmep::world::BlockPos lo{cx - 24, std::max(state.world_bounds_min_y, surf_hi - 32), cz - 24};
                    const mmep::world::BlockPos hi{cx + 24, surf_hi, cz + 24};
                    state.camera.focus_box(lo, hi);
                    state.set_viewport_mode(ViewportMode::Perspective3D);
                    state.start_viewport_mesh_around_camera(false);
                }
                ImGui::SameLine();
                if (ImGui::Button("Выделение в 3D")) {
                    state.focus_camera_on_selection();
                    state.set_viewport_mode(ViewportMode::Perspective3D);
                    state.start_viewport_mesh_job();
                }
                ImGui::EndDisabled();

                ImGui::SameLine(0.0f, 8.0f);
                if (draw_viewport_toggle_chip("Чанки", state.map_2d_view.show_chunk_grid, colors)) {
                    state.map_2d_view.show_chunk_grid = !state.map_2d_view.show_chunk_grid;
                }
                ImGui::SameLine();
                if (draw_viewport_toggle_chip("Регионы", state.map_2d_view.show_region_grid, colors)) {
                    state.map_2d_view.show_region_grid = !state.map_2d_view.show_region_grid;
                }
                ImGui::SameLine();
                if (draw_viewport_toggle_chip("Камера", state.map_2d_view.show_camera_marker, colors)) {
                    state.map_2d_view.show_camera_marker = !state.map_2d_view.show_camera_marker;
                }
            } else {
                // 3D / Орто / 2.5D: многопоточная прогрузка больших областей, режим поверхности и лимиты
                static constexpr int kRadiusOptions[] = {8, 12, 16, 24, 32, 48, 64, 96, 128};
                char rad_label[24];
                std::snprintf(rad_label, sizeof(rad_label), "R:%d", state.stream_radius_chunks);
                ImGui::SetNextItemWidth(66.0f);
                if (ImGui::BeginCombo("##StreamRadiusCombo", rad_label)) {
                    for (int r : kRadiusOptions) {
                        char item[48];
                        std::snprintf(item, sizeof(item), "Радиус %d ч. (%dx%d бл.)", r, r * 32, r * 32);
                        const bool sel = (state.stream_radius_chunks == r);
                        if (ImGui::Selectable(item, sel)) {
                            state.stream_radius_chunks = r;
                        }
                        if (sel) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Радиус многопоточной 3D-прогрузки вокруг камеры (до 128 чанков)");
                }

                ImGui::SameLine();
                const bool can_stream = (state.session != nullptr && !non_stream_busy);
                ImGui::BeginDisabled(!can_stream);
                if (draw_icon_small_button(UiIcon::Refresh, "Вокруг", colors, true)) {
                    state.start_viewport_mesh_around_camera(false);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Многопоточно прогрузить чанки спиралью вокруг камеры");
                }

                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::SelectBox, "Выдел.", colors)) {
                    state.start_viewport_mesh_job();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Прогрузить всю выделенную область в 3D (большие области авто-оптимизируются)");
                }

                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::World, "Весь мир", colors)) {
                    state.start_viewport_mesh_whole_world_surface();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Загрузить до 8192 чанков мира целиком в быстром режиме поверхности");
                }
                ImGui::EndDisabled();

                ImGui::SameLine();
                const bool surface_effective =
                    state.stream_surface_only_override || state.active_scene_surface_only;
                const char* surf_label =
                    (!state.stream_surface_only_override && state.active_scene_surface_only)
                        ? "Поверхн. (авто)"
                        : "Поверхн.";
                if (draw_viewport_toggle_chip(surf_label, surface_effective, colors)) {
                    if (surface_effective) {
                        state.stream_surface_only_override = false;
                        state.mesh_options.surface_only = false;
                        state.active_scene_surface_only = false;
                    } else {
                        state.stream_surface_only_override = true;
                    }
                    if (state.session != nullptr && !non_stream_busy) {
                        if (state.active_scene_clip_xz) {
                            state.start_viewport_mesh_job();
                        } else {
                            state.start_viewport_mesh_around_camera(false);
                        }
                    }
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Режим «Только поверхность» (экономия VRAM в 5-10x для огромных карт).\n"
                        "Отключите, если нужны интерьеры, полы под крышами и нижние грани летающих островов.");
                }

                ImGui::SameLine();
                if (draw_viewport_toggle_chip(
                        state.stream_auto_follow_camera ? "Динам." : "Статика",
                        state.stream_auto_follow_camera,
                        colors)) {
                    state.stream_auto_follow_camera = !state.stream_auto_follow_camera;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Динамическая прогрузка vs Статичная область:\n"
                        "• Статика — 3D не перезагружается при полёте\n"
                        "• Динам. — автоматически подгружает чанки вокруг камеры и выгружает дальние");
                }

                const bool cancellable_job = streaming || state.is_bulk_edit_running();
                if (cancellable_job) {
                    std::size_t p_done = 0;
                    std::size_t p_tot = 0;
                    {
                        std::lock_guard lock(state.job.mutex);
                        p_done = state.job.progress_done;
                        p_tot = state.job.progress_total;
                    }
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.70f, 0.22f, 0.22f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.82f, 0.28f, 0.28f, 1.0f));
                    if (ImGui::Button("Стоп (Esc)")) {
                        state.cancel_background_job();
                    }
                    ImGui::PopStyleColor(2);
                    if (p_tot > 0) {
                        ImGui::SameLine();
                        char pbuf[32];
                        std::snprintf(pbuf, sizeof(pbuf), "%zu/%zu", p_done, p_tot);
                        ImGui::ProgressBar(
                            static_cast<float>(p_done) / static_cast<float>(p_tot),
                            ImVec2(82.0f, 0.0f),
                            pbuf);
                    }
                }

                ImGui::SameLine();
                ImGui::TextDisabled("|");
                ImGui::SameLine();

                if (is_indev) {
                    if (ImGui::Button("-90°")) {
                        state.camera.rotate_iso_90(-1);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("+90°")) {
                        state.camera.rotate_iso_90(+1);
                    }
                    ImGui::SameLine();
                }
                if (ImGui::Button("Фокус")) {
                    state.focus_camera_on_selection();
                    const auto [flo, fhi] = state.normalized_selection();
                    state.log_status(
                        StatusSeverity::Info,
                        "Фокус на области выделения [(" + std::to_string(flo.x) + "," + std::to_string(flo.y) + "," +
                            std::to_string(flo.z) + ")..(" + std::to_string(fhi.x) + "," + std::to_string(fhi.y) + "," +
                            std::to_string(fhi.z) + ")]");
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Переместить камеру к области выделения (Shift+%s).\n"
                        "Клавиша %s во вьюпорте фокусируется на блоке под курсором.",
                        key_display_name(state.settings.keys.focus_selection),
                        key_display_name(state.settings.keys.focus_selection));
                }

                if (is_persp) {
                    ImGui::SameLine();
                    if (draw_icon_small_button(UiIcon::PhysicsWalk, "Ходьба", colors, state.camera_walk_physics)) {
                        state.camera_walk_physics = !state.camera_walk_physics;
                        state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
                        state.camera_on_ground = false;
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(
                            "Ходьба с гравитацией и коллизией (%s) или /gm walk | /gm fly",
                            key_display_name(state.settings.keys.toggle_walk_physics));
                    }
                }

                ImGui::SameLine();
                if (ImGui::Button("Вид...")) {
                    ImGui::OpenPopup("##ViewportViewPopup");
                }
                if (ImGui::BeginPopup("##ViewportViewPopup")) {
                    ImGui::TextDisabled("Отображение и лимиты 3D (%u пот.)",
                                        state.resolved_worker_thread_count());
                    ImGui::Separator();
                    ImGui::Checkbox("Сетка осей", &state.viewport_show_grid);
                    ImGui::Checkbox("Рамка выделения (редактирование)", &state.viewport_show_selection_box);
                    if (is_persp) {
                        ImGui::Checkbox("Атмосферный туман", &state.viewport_enable_fog);
                    }
                    ImGui::Checkbox("Рамка кадра HD PNG (WYSIWYG)", &state.hd_screenshot.show_frame_overlay);
                    ImGui::Separator();
                    ImGui::Checkbox("Режим «Только поверхность»", &state.stream_surface_only_override);
                    ImGui::Checkbox("Авто-скрытие пещер (>64 чанков)", &state.stream_cull_caves_auto);
                    int max_vram = static_cast<int>(state.stream_max_gpu_mb);
                    if (ImGui::SliderInt("Лимит VRAM (МиБ)", &max_vram, 256, 16384)) {
                        state.stream_max_gpu_mb = static_cast<std::size_t>(max_vram);
                        state.settings.max_gpu_vram_mb = max_vram;
                    }
                    if (ImGui::SmallButton("Все настройки (Ctrl+,)...")) {
                        state.preferences_tab = 2;
                        state.show_preferences_modal = true;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndPopup();
                }

                ImGui::SameLine();
                const bool can_hd_shot = (state.session != nullptr && !state.is_job_running());
                ImGui::BeginDisabled(!can_hd_shot);
                if (draw_icon_small_button(UiIcon::FrameCrop, "Кадр", colors, state.hd_screenshot.show_frame_overlay)) {
                    state.hd_screenshot.show_frame_overlay = !state.hd_screenshot.show_frame_overlay;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Показать/скрыть точную рамку кадра HD PNG (%ux%u, клавиша %s)",
                        state.hd_screenshot.width,
                        state.hd_screenshot.height,
                        key_display_name(state.settings.keys.toggle_hd_frame));
                }
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::Camera, "HD PNG", colors)) {
                    if (is_indev) {
                        state.hd_screenshot.camera_mode = HdScreenshotCameraMode::IndevAutoFit;
                    } else if (is_topdown) {
                        state.hd_screenshot.camera_mode = HdScreenshotCameraMode::TopDownOrtho;
                    } else {
                        state.hd_screenshot.camera_mode = HdScreenshotCameraMode::CurrentView;
                    }
                    open_native_dialog(window, state, DialogAction::ExportIndevPng);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Сохранить оффскрин HD PNG (%ux%u, %s).\nПодробные пресеты — во вкладке «Экспорт».",
                        state.hd_screenshot.width,
                        state.hd_screenshot.height,
                        state.hd_screenshot.transparent_bg ? "прозрачный фон" : "фон вьюпорта");
                }
                ImGui::EndDisabled();
            }

            ImGui::SameLine();
            if (draw_icon_small_button(UiIcon::LogTerminal, "/", colors, state.show_command_bar)) {
                state.show_command_bar = !state.show_command_bar;
                if (state.show_command_bar) {
                    state.focus_command_bar_input = true;
                    if (state.command_bar_input.empty()) {
                        state.command_bar_input = "/";
                    }
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Командная строка (/tp, /gm, /help)");
            }

            ImGui::SameLine();
            if (draw_viewport_toggle_chip("?", state.show_controls_help, colors)) {
                state.show_controls_help = !state.show_controls_help;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Показать/скрыть шпаргалку управления");
            }

            const ImVec2 tb_min = ImGui::GetWindowPos();
            const ImVec2 tb_size = ImGui::GetWindowSize();
            ImGui::GetWindowDrawList()->AddLine(
                ImVec2(tb_min.x, tb_min.y + tb_size.y - 1.0f),
                ImVec2(tb_min.x + tb_size.x, tb_min.y + tb_size.y - 1.0f),
                ImGui::ColorConvertFloat4ToU32(colors.border),
                1.0f);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        // 1b. Предупреждающая полоса, если client.jar не подключён (понятно объясняет, почему нет текстур!)
        if (state.session != nullptr && !state.has_vanilla_client_loaded() && !state.dismiss_missing_jar_banner) {
            const float banner_h = ImGui::GetFrameHeight() + 6.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.29f, 0.22f, 0.11f, 0.96f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
            if (ImGui::BeginChild(
                    "##MissingClientJarBanner",
                    ImVec2(0.0f, banner_h),
                    ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImGui::TextColored(
                    colors.status_warn,
                    "Не подключён client.jar — в 3D используются упрощённые цвета блоков вместо текстур.");
                ImGui::SameLine(0.0f, 10.0f);
                if (!state.discovered_client_jars.empty()) {
                    if (ImGui::SmallButton("Подключить найденный client.jar")) {
                        state.set_vanilla_jar(state.discovered_client_jars.front());
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                }
                if (ImGui::SmallButton("Выбрать client.jar...")) {
                    open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Скачать с Mojang...")) {
                    state.mods_manager_tab = 3;
                    state.show_mods_manager_modal = true;
                    if (state.mojang.all_versions.empty() && !state.is_mojang_job_running()) {
                        state.start_mojang_fetch_manifest();
                    }
                }
                ImGui::SameLine(0.0f, 8.0f);
                if (ImGui::SmallButton("Скрыть##HideJarBanner")) {
                    state.dismiss_missing_jar_banner = true;
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // 1c. Неблокирующая полоса автосохранения (не мешает работе, даёт выбор восстановить / все версии / удалить)
        if (state.session != nullptr && state.pending_autosave_recovery.has_value()) {
            const auto& rec = *state.pending_autosave_recovery;
            const float banner_h = ImGui::GetFrameHeight() + 6.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.18f, 0.24f, 0.34f, 0.96f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
            if (ImGui::BeginChild(
                    "##NonBlockingAutosaveBanner",
                    ImVec2(0.0f, banner_h),
                    ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImGui::TextColored(
                    colors.accent_hover,
                    "Найдено автосохранение (%s, %zu ч.) — выберите действие:",
                    rec.kind_label.c_str(),
                    rec.info.chunks.size());
                ImGui::SameLine(0.0f, 10.0f);
                if (ImGui::SmallButton("Восстановить##BannerRec")) {
                    state.restore_pending_autosave();
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Выбрать версию...##BannerRecVer")) {
                    state.refresh_recovery_versions();
                    state.show_recovery_browser_modal = true;
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Удалить автосейв##BannerRecDel")) {
                    state.discard_pending_autosave();
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Позже##BannerRecHide")) {
                    state.pending_autosave_recovery.reset();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // 2. Полотно вьюпорта (2D Карта или живой 3D SDL_GPU рендер)
        const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_size = ImGui::GetContentRegionAvail();

        if (canvas_size.x > 8.0f && canvas_size.y > 8.0f) {
            const ImGuiIO& io = ImGui::GetIO();
            const float fb_x = (io.DisplayFramebufferScale.x > 0.0f) ? io.DisplayFramebufferScale.x : 1.0f;
            const float fb_y = (io.DisplayFramebufferScale.y > 0.0f) ? io.DisplayFramebufferScale.y : 1.0f;
            state.viewport_px_w = static_cast<std::uint32_t>(
                std::clamp(std::lround(canvas_size.x * fb_x), 64L, 8192L));
            state.viewport_px_h = static_cast<std::uint32_t>(
                std::clamp(std::lround(canvas_size.y * fb_y), 64L, 8192L));

            ImGui::InvisibleButton(
                "##ViewportCanvas",
                canvas_size,
                ImGuiButtonFlags_MouseButtonLeft |
                    ImGuiButtonFlags_MouseButtonRight |
                    ImGuiButtonFlags_MouseButtonMiddle);
            const bool canvas_hovered = ImGui::IsItemHovered();
            const bool viewport_focused =
                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

            const ImVec2 canvas_end(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y);

            // Авто-старт 3D-прогрузки только если пользователь явно включил автозагрузку в Настройках
            if (state.settings.auto_load_view_on_open &&
                state.session != nullptr &&
                state.viewport_mode != ViewportMode::Map2D &&
                !state.has_loaded_3d_scene &&
                !state.has_stream_center &&
                !state.is_job_running() &&
                !state.has_pending_stream_batches()) {
                state.start_viewport_mesh_around_camera(false);
            }

            if (state.session == nullptr) {
                // Понятный стартовый экран вместо пустой чёрной области
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(canvas_pos, canvas_end, ImGui::ColorConvertFloat4ToU32(colors.bg_canvas));

                const float box_w = std::min(460.0f, canvas_size.x - 32.0f);
                const float box_h = std::min(310.0f, canvas_size.y - 32.0f);
                if (box_w > 220.0f && box_h > 140.0f) {
                    const ImVec2 box_pos(
                        canvas_pos.x + (canvas_size.x - box_w) * 0.5f,
                        canvas_pos.y + (canvas_size.y - box_h) * 0.5f);
                    ImGui::SetCursorScreenPos(box_pos);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
                    if (ImGui::BeginChild(
                            "##WelcomeEmptyState",
                            ImVec2(box_w, box_h),
                            ImGuiChildFlags_Borders,
                            ImGuiWindowFlags_NoScrollbar)) {
                        ImGui::TextColored(colors.accent, "MMEP — 3D Редактор и Экспортёр Миров");
                        ImGui::TextDisabled("Выберите мир Minecraft (Java 1.18–26.4+), чтобы начать работу.");
                        ImGui::Spacing();
                        ImGui::Separator();
                        ImGui::Spacing();

                        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                        if (ImGui::Button("1. Открыть папку мира...", ImVec2(-1.0f, 30.0f))) {
                            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
                        }
                        ImGui::PopStyleColor(3);

                        const bool has_jar = !state.asset_profile.vanilla_client_jar.empty();
                        if (ImGui::Button(
                                has_jar ? "2. client.jar подключён (изменить...)"
                                        : "2. Выбрать client.jar (текстуры блоков)...",
                                ImVec2(-1.0f, 0.0f))) {
                            open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                        }
                        if (ImGui::Button("3. Подключить моды / Modrinth API v2...", ImVec2(-1.0f, 0.0f))) {
                            state.show_left_panel = true;
                            state.left_panel_tab_request = 2;
                        }

                        if (!state.local_instances.empty()) {
                            ImGui::Spacing();
                            ImGui::TextDisabled("Быстрый запуск из найденных инстансов:");
                            int shown_worlds = 0;
                            for (const auto& inst : state.local_instances) {
                                for (const auto& w : inst.worlds) {
                                    if (shown_worlds >= 4) {
                                        break;
                                    }
                                    const std::string btn =
                                        w.name + "  [" + inst.name + "]##welcome_w_" + std::to_string(shown_worlds);
                                    if (ImGui::SmallButton(btn.c_str())) {
                                        if (state.vfs_indexed_files == 0) {
                                            state.apply_instance_assets(inst);
                                        }
                                        state.open_world(w.path);
                                    }
                                    ++shown_worlds;
                                }
                            }
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();
                }
            } else if (state.viewport_mode == ViewportMode::Map2D) {
                draw_map_2d_canvas(
                    state,
                    renderer,
                    colors,
                    canvas_pos,
                    canvas_size,
                    canvas_hovered,
                    viewport_focused,
                    dt_seconds);
            } else {
                ImDrawList* dl = ImGui::GetWindowDrawList();

                if (SDL_GPUTexture* color_tex = renderer.color_texture(); color_tex != nullptr) {
                    const ImTextureID tex_id =
                        static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(color_tex));
                    dl->AddImage(tex_id, canvas_pos, canvas_end, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
                } else {
                    dl->AddRectFilled(
                        canvas_pos,
                        canvas_end,
                        ImGui::ColorConvertFloat4ToU32(colors.bg_canvas));
                }

                // 2.1 Точная WYSIWYG рамка-паспарту кадра HD PNG (100% совпадает с итоговым файлом!)
                if (state.hd_screenshot.show_frame_overlay && canvas_size.x > 64.0f && canvas_size.y > 64.0f) {
                    const float hd_w = static_cast<float>(std::clamp<std::uint32_t>(state.hd_screenshot.width, 64U, 8192U));
                    const float hd_h = static_cast<float>(std::clamp<std::uint32_t>(state.hd_screenshot.height, 64U, 8192U));
                    const float target_aspect = hd_w / hd_h;
                    const float vp_aspect = canvas_size.x / canvas_size.y;

                    float frame_w = canvas_size.x;
                    float frame_h = canvas_size.y;
                    if (target_aspect <= vp_aspect) {
                        frame_h = canvas_size.y;
                        frame_w = frame_h * target_aspect;
                    } else {
                        frame_w = canvas_size.x;
                        frame_h = frame_w / target_aspect;
                    }
                    const float fx0 = canvas_pos.x + (canvas_size.x - frame_w) * 0.5f;
                    const float fy0 = canvas_pos.y + (canvas_size.y - frame_h) * 0.5f;
                    const float fx1 = fx0 + frame_w;
                    const float fy1 = fy0 + frame_h;

                    const ImU32 mask_col = IM_COL32(8, 10, 14, 178);
                    if (fx0 > canvas_pos.x + 0.5f) {
                        dl->AddRectFilled(canvas_pos, ImVec2(fx0, canvas_end.y), mask_col);
                        dl->AddRectFilled(ImVec2(fx1, canvas_pos.y), canvas_end, mask_col);
                    }
                    if (fy0 > canvas_pos.y + 0.5f) {
                        dl->AddRectFilled(ImVec2(fx0, canvas_pos.y), ImVec2(fx1, fy0), mask_col);
                        dl->AddRectFilled(ImVec2(fx0, fy1), ImVec2(fx1, canvas_end.y), mask_col);
                    }
                    const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(colors.accent_hover);
                    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy1), border_col, 0.0f, 0, 2.0f);

                    // Направляющие третей внутри кадра
                    const ImU32 third_col = IM_COL32(255, 255, 255, 42);
                    dl->AddLine(ImVec2(fx0 + frame_w / 3.0f, fy0), ImVec2(fx0 + frame_w / 3.0f, fy1), third_col, 1.0f);
                    dl->AddLine(ImVec2(fx0 + 2.0f * frame_w / 3.0f, fy0), ImVec2(fx0 + 2.0f * frame_w / 3.0f, fy1), third_col, 1.0f);
                    dl->AddLine(ImVec2(fx0, fy0 + frame_h / 3.0f), ImVec2(fx1, fy0 + frame_h / 3.0f), third_col, 1.0f);
                    dl->AddLine(ImVec2(fx0, fy0 + 2.0f * frame_h / 3.0f), ImVec2(fx1, fy0 + 2.0f * frame_h / 3.0f), third_col, 1.0f);

                    char badge[96];
                    std::snprintf(
                        badge,
                        sizeof(badge),
                        "Кадр HD PNG: %ux%u (%.2f:1)",
                        state.hd_screenshot.width,
                        state.hd_screenshot.height,
                        target_aspect);
                    const ImVec2 b_sz = ImGui::CalcTextSize(badge);
                    const ImVec2 bp0(fx0 + 6.0f, fy0 + 6.0f);
                    const ImVec2 bp1(bp0.x + b_sz.x + 12.0f, bp0.y + b_sz.y + 6.0f);
                    dl->AddRectFilled(bp0, bp1, IM_COL32(14, 18, 26, 215), 3.0f);
                    dl->AddRect(bp0, bp1, border_col, 3.0f, 0, 1.0f);
                    dl->AddText(ImVec2(bp0.x + 6.0f, bp0.y + 3.0f), IM_COL32(240, 244, 250, 255), badge);
                }

                // 2a. Вертикальная T-панель инструментов слева во вьюпорте (в стиле Blender!)
                const bool show_tpanel = (canvas_size.x > 260.0f && canvas_size.y > 260.0f);
                const ImVec2 tpanel_min(canvas_pos.x + 10.0f, canvas_pos.y + 10.0f);
                const ImVec2 tpanel_max(canvas_pos.x + 54.0f, canvas_pos.y + 324.0f);
                const bool over_tpanel = show_tpanel &&
                    io.MousePos.x >= tpanel_min.x && io.MousePos.x <= tpanel_max.x &&
                    io.MousePos.y >= tpanel_min.y && io.MousePos.y <= tpanel_max.y;

                handle_viewport_camera_input(
                    state,
                    canvas_hovered && !over_tpanel,
                    viewport_focused,
                    canvas_size.y,
                    dt_seconds);

                handle_viewport_3d_editing(
                    state,
                    colors,
                    canvas_pos,
                    canvas_size,
                    canvas_hovered && !over_tpanel,
                    viewport_focused);

                if (show_tpanel) {
                    ImGui::SetCursorScreenPos(tpanel_min);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.11f, 0.12f, 0.88f));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f, 5.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
                    if (ImGui::BeginChild(
                            "##ViewportTPanelTools",
                            ImVec2(44.0f, 0.0f),
                            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                        constexpr float kToolBtnSz = 32.0f;
                        if (draw_icon_tool_button(
                                UiIcon::SelectBox, "t_sel",
                                "Выделение (Box)\nТяните ЛКМ за грань рамки, чтобы расширить/сузить область",
                                kToolBtnSz, state.editor_tool == EditorTool::SelectBox, colors)) {
                            state.editor_tool = EditorTool::SelectBox;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::Eyedropper, "t_eye",
                                "Пипетка (I)\nВзять блок, свойства и биом под курсором",
                                kToolBtnSz, state.editor_tool == EditorTool::Eyedropper, colors)) {
                            state.editor_tool = EditorTool::Eyedropper;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::BrushCube, "t_cube",
                                "Кисть: Куб\nЛКМ — рисовать | [ / ] — радиус",
                                kToolBtnSz, state.editor_tool == EditorTool::BrushCube, colors)) {
                            state.editor_tool = EditorTool::BrushCube;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::BrushSphere, "t_sph",
                                "Кисть: Сфера\nЛКМ — рисовать | [ / ] — радиус",
                                kToolBtnSz, state.editor_tool == EditorTool::BrushSphere, colors)) {
                            state.editor_tool = EditorTool::BrushSphere;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::BrushSmooth, "t_sm",
                                "Сглаживание рельефа\nЛКМ — мягко выровнять ландшафт",
                                kToolBtnSz, state.editor_tool == EditorTool::BrushSmooth, colors)) {
                            state.editor_tool = EditorTool::BrushSmooth;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::BrushBiome, "t_bio",
                                "Кисть: Биом\nЛКМ — перекрасить биом",
                                kToolBtnSz, state.editor_tool == EditorTool::BrushBiome, colors)) {
                            state.editor_tool = EditorTool::BrushBiome;
                        }
                        if (draw_icon_tool_button(
                                UiIcon::PasteStamp, "t_stamp",
                                "Штамп вставки (Ctrl+V)\nЛКМ — вставить буфер/.schem | R / Shift+R — поворот 90°",
                                kToolBtnSz, state.editor_tool == EditorTool::PasteStamp, colors,
                                state.clipboard.has_value()
                                    ? ImGui::ColorConvertFloat4ToU32(ImVec4(0.96f, 0.74f, 0.24f, 1.0f))
                                    : 0)) {
                            state.editor_tool = EditorTool::PasteStamp;
                        }
                        ImGui::Separator();
                        if (draw_icon_tool_button(
                                UiIcon::Eraser, "t_era",
                                "Режим Ластика для кисти\nВкл = кисть стирает блоки в воздух без зажатия Shift",
                                kToolBtnSz, state.brush_eraser_mode, colors,
                                ImGui::ColorConvertFloat4ToU32(colors.status_err))) {
                            state.brush_eraser_mode = !state.brush_eraser_mode;
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar(2);
                    ImGui::PopStyleColor();
                }

                // Вращающийся 3D-триэдр мировых осей X / Y / Z
                if (canvas_size.x > 120.0f && canvas_size.y > 120.0f) {
                    draw_orientation_triad(
                        dl,
                        ImVec2(canvas_end.x - 42.0f, canvas_end.y - 42.0f),
                        state.camera);
                }

                // 3. Компактный клик-сквозной HUD телеметрии (справа от T-панели)
                const auto scene_stats = renderer.scene_stats();
                const bool is_ortho = state.camera.is_ortho();
                const glm::dvec3 ref_pt = is_ortho ? state.camera.iso_target() : state.camera.position();

                ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + (show_tpanel ? 62.0f : 10.0f), canvas_pos.y + 10.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.12f, 0.80f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));
                if (ImGui::BeginChild(
                        "##ViewportTelemetryHud3D",
                        ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse |
                            ImGuiWindowFlags_NoInputs)) {
                    if (state.fonts.mono != nullptr) {
                        ImGui::PushFont(state.fonts.mono);
                    }
                    if (!is_ortho && state.camera_walk_physics) {
                        ImGui::Text(
                            "X:%.0f  Y:%.0f  Z:%.0f  |  Чанк (%d, %d)  |  [ХОДЬБА]",
                            ref_pt.x,
                            ref_pt.y,
                            ref_pt.z,
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.x))),
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.z))));
                    } else {
                        ImGui::Text(
                            "X:%.0f  Y:%.0f  Z:%.0f  |  Чанк (%d, %d)  |  %.0f бл/с",
                            ref_pt.x,
                            ref_pt.y,
                            ref_pt.z,
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.x))),
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.z))),
                            state.camera_speed);
                    }

                    if (scene_stats.has_scene) {
                        const std::size_t total_tris =
                            scene_stats.opaque_triangles +
                            scene_stats.cutout_triangles +
                            scene_stats.translucent_triangles;
                        const double vram_mb =
                            static_cast<double>(scene_stats.gpu_geometry_bytes) / (1024.0 * 1024.0);
                        ImGui::TextDisabled(
                            "Сцена: %zu/%zu ч. | %.1fk треуг. | VRAM %.1f МиБ",
                            scene_stats.visible_chunks_last_frame,
                            scene_stats.chunk_count,
                            static_cast<double>(total_tris) / 1000.0,
                            vram_mb);
                    } else {
                        ImGui::TextDisabled("Нажмите «Вокруг камеры» для прогрузки 3D");
                    }

                    if (state.dragging_selection_face >= 0 || state.hovered_selection_face >= 0) {
                        const int f = (state.dragging_selection_face >= 0)
                            ? state.dragging_selection_face
                            : state.hovered_selection_face;
                        ImGui::TextColored(
                            colors.status_ok,
                            "%s — тяните ЛКМ для изменения размера области",
                            selection_face_label(f));
                    } else if (state.hover_hit_3d.has_value() && !state.hover_block_label.empty()) {
                        const auto& hb = state.hover_hit_3d->block;
                        ImGui::TextColored(
                            colors.accent,
                            "%s (%d, %d, %d)%s%s",
                            state.hover_block_label.c_str(),
                            hb.x,
                            hb.y,
                            hb.z,
                            state.hover_biome_label.empty() ? "" : " | ",
                            state.hover_biome_label.c_str());
                    }
                    if (state.fonts.mono != nullptr) {
                        ImGui::PopFont();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // 3b. Опциональная шпаргалка управления (с переносом строк — ничего не обрезается!)
            if (state.show_controls_help && canvas_size.x > 300.0f && canvas_size.y > 220.0f) {
                const float help_w = std::min(430.0f, canvas_size.x - 24.0f);
                ImGui::SetCursorScreenPos(ImVec2(canvas_end.x - help_w - 10.0f, canvas_pos.y + 10.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.11f, 0.14f, 0.95f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
                if (ImGui::BeginChild(
                        "##ControlsHelpOverlay",
                        ImVec2(help_w, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar)) {
                    ImGui::TextColored(colors.accent, "Управление вьюпортом");
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                    ImGui::TextWrapped("1 / 2 / 3 или Tab (%s) — переключение 2D / 3D / 2.5D",
                                       key_display_name(state.settings.keys.cycle_viewport_mode));
                    ImGui::TextWrapped("WASD + ПКМ — полёт | %s / Space — вверх, %s / C — вниз",
                                       key_display_name(state.settings.keys.fly_up),
                                       key_display_name(state.settings.keys.fly_down));
                    ImGui::TextWrapped("Shift — ускорение (x%.1f) | Alt — плавный режим (x%.2f)",
                                       state.settings.camera_sprint_multiplier,
                                       state.settings.camera_slow_multiplier);
                    ImGui::TextWrapped("%s — ходьба с гравитацией | %s — фокус на блоке под курсором | Shift+%s — фокус на выделении",
                                       key_display_name(state.settings.keys.toggle_walk_physics),
                                       key_display_name(state.settings.keys.focus_selection),
                                       key_display_name(state.settings.keys.focus_selection));
                    ImGui::TextWrapped("ЛКМ по грани рамки выделения — растянуть/сузить область");
                    ImGui::TextWrapped("ПКМ + Колесо — скорость камеры (до %.0f бл/с)",
                                       state.settings.camera_speed_max);
                    ImGui::TextWrapped("ПКМ / СКМ — панорама (2D и 2.5D) | Q / E (2.5D) — поворот 90°");
                    ImGui::TextWrapped("Alt+ЛКМ — поставить блок | %s / X — сломать | %s — пипетка",
                                       key_display_name(state.settings.keys.delete_selection),
                                       key_display_name(state.settings.keys.tool_eyedropper));
                    ImGui::TextWrapped("Ctrl+C / X / V — буфер и штамп | R — поворот штампа на 90°");
                    ImGui::TextWrapped("%s — консоль (/tp, /gm, /help) | %s — рамка HD | Ctrl+, — Настройки",
                                       key_display_name(state.settings.keys.open_command_bar),
                                       key_display_name(state.settings.keys.toggle_hd_frame));
                    ImGui::PopStyleColor();
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // 3b-bis. Карточка «Загрузка 3D по запросу» (если авто-рендер выключен и 3D-сцена ещё пустая)
            if (state.session != nullptr &&
                state.viewport_mode != ViewportMode::Map2D &&
                !state.has_loaded_3d_scene &&
                !state.is_job_running() &&
                !state.has_pending_stream_batches() &&
                canvas_size.x > 280.0f && canvas_size.y > 180.0f) {
                const float box_w = std::min(460.0f, canvas_size.x - 32.0f);
                ImGui::SetCursorScreenPos(ImVec2(
                    canvas_pos.x + (canvas_size.x - box_w) * 0.5f,
                    canvas_pos.y + (canvas_size.y - 175.0f) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.11f, 0.14f, 0.94f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
                if (ImGui::BeginChild(
                        "##Scene3DOnDemandCard",
                        ImVec2(box_w, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar)) {
                    ImGui::TextColored(colors.accent, "3D-сцена не загружена (режим по запросу)");
                    ImGui::TextDisabled(
                        "Регионов: %zu | Проиндексировано чанков: %zu%s",
                        state.world_region_files.size(),
                        state.world_existing_chunks.size(),
                        state.world_is_partial_region_index ? " (ленивый индекс 1:1)" : "");
                    ImGui::TextWrapped(
                        "Выберите, какую область прогрузить в 3D. Можно также переместиться командой /tp <x> <z> и нажать «Вокруг».");
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                    char around_lbl[64];
                    std::snprintf(around_lbl, sizeof(around_lbl), "Вокруг камеры (R:%d)", state.stream_radius_chunks);
                    if (ImGui::Button(around_lbl, ImVec2(180.0f, 28.0f))) {
                        state.start_viewport_mesh_around_camera(false);
                    }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine();
                    if (ImGui::Button("Выделение", ImVec2(110.0f, 28.0f))) {
                        state.start_viewport_mesh_job();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Весь мир", ImVec2(105.0f, 28.0f))) {
                        state.start_viewport_mesh_whole_world_surface();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            // 3c. Встроенная командная строка во вьюпорте (/tp, /gm, /help, /load)
            if (state.show_command_bar && canvas_size.x > 260.0f && canvas_size.y > 160.0f) {
                const float cmd_w = std::min(620.0f, canvas_size.x - 24.0f);
                const float line_h = ImGui::GetTextLineHeightWithSpacing();
                const float frame_h = ImGui::GetFrameHeight();
                const float pad_y = 10.0f;
                const std::size_t vis_lines = state.command_bar_output.empty()
                    ? 1ULL
                    : std::min<std::size_t>(state.command_bar_output.size(), 6ULL);
                const float history_h = static_cast<float>(vis_lines) * line_h + 6.0f;
                const float cmd_h = std::min(260.0f, pad_y * 2.0f + history_h + frame_h + 10.0f);
                ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + 12.0f, canvas_end.y - cmd_h - 42.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.95f));
                ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, pad_y));
                if (ImGui::BeginChild(
                        "##ViewportCommandBar",
                        ImVec2(cmd_w, cmd_h),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                    if (ImGui::BeginChild("##CmdHistoryScroll", ImVec2(0.0f, history_h), ImGuiChildFlags_None)) {
                        if (state.command_bar_output.empty()) {
                            ImGui::TextDisabled(
                                "Команды: /tp <x> <y> <z> | /tp <x> <z> | /tp spawn | /gm fly|walk | /load | /help");
                        } else {
                            for (const auto& line : state.command_bar_output) {
                                ImGui::TextWrapped("%s", line.c_str());
                            }
                            ImGui::SetScrollHereY(1.0f);
                        }
                    }
                    ImGui::EndChild();

                    char cmd_buf[256];
                    std::snprintf(cmd_buf, sizeof(cmd_buf), "%s", state.command_bar_input.c_str());
                    if (state.focus_command_bar_input) {
                        ImGui::SetKeyboardFocusHere();
                        state.focus_command_bar_input = false;
                    }
                    ImGui::SetNextItemWidth(-42.0f);
                    if (ImGui::InputText(
                            "##CmdInput",
                            cmd_buf,
                            sizeof(cmd_buf),
                            ImGuiInputTextFlags_EnterReturnsTrue)) {
                        state.command_bar_input = cmd_buf;
                        state.execute_console_command(state.command_bar_input);
                        state.command_bar_input = "/";
                        state.focus_command_bar_input = true;
                    } else {
                        state.command_bar_input = cmd_buf;
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("×##CloseCmd", ImVec2(-1.0f, 0.0f)) ||
                        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        state.show_command_bar = false;
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
            }

            // 4. Нижний баннер: прогресс фоновой задачи (3D/экспорт или 2D-карта) либо подсказка навигации
            std::string active_stage;
            {
                std::lock_guard lock(state.job.mutex);
                if (state.job.running) {
                    active_stage = state.job.stage;
                }
            }
            if (active_stage.empty()) {
                std::lock_guard lock(state.map_job.mutex);
                if (state.map_job.running) {
                    active_stage = state.map_job.stage;
                }
            }

            if (!active_stage.empty()) {
                ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + 10.0f, canvas_end.y - 36.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.12f, 0.15f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 4.0f));
                if (ImGui::BeginChild(
                        "##ViewportJobBanner",
                        ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse |
                            ImGuiWindowFlags_NoInputs)) {
                    ImGui::TextColored(colors.accent, "Выполняется: %s", active_stage.c_str());
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
            } else {
                ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + 10.0f, canvas_end.y - 30.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.12f, 0.78f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f, 3.0f));
                if (ImGui::BeginChild(
                        "##ViewportControlHint",
                        ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse |
                            ImGuiWindowFlags_NoInputs)) {
                    if (state.viewport_mode == ViewportMode::Map2D) {
                        ImGui::TextDisabled(
                            "ЛКМ: выделить область (+Shift: по чанкам) | ПКМ/СКМ: панорама | Колесо: зум к курсору | F: фокус | Tab: режим | %s",
                            state.active_gpu_driver.c_str());
                    } else if (state.editor_tool == EditorTool::PasteStamp) {
                        ImGui::TextDisabled(
                            "ЛКМ: вставить штамп (+Shift: на 1 блок ниже) | R / Shift+R: поворот 90° | Ctrl+C/X/V | ПКМ: камера | %s (%ux%u)",
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else if (state.editor_tool == EditorTool::BrushCube ||
                               state.editor_tool == EditorTool::BrushSphere ||
                               state.editor_tool == EditorTool::BrushSmooth ||
                               state.editor_tool == EditorTool::BrushBiome) {
                        ImGui::TextDisabled(
                            "ЛКМ: кисть (+Shift: стереть) | [ / ]: радиус (%d) | I / Shift+СКМ: пипетка | ПКМ: камера | Tab: режим | %s (%ux%u)",
                            state.brush_radius,
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else if (state.viewport_mode == ViewportMode::TopDownOrtho3D) {
                        ImGui::TextDisabled(
                            "ЛКМ: курсор | Alt+ЛКМ: блок | Del/X: сломать | I: пипетка | ПКМ/СКМ: панорама | Q/E: 90° | Tab: режим | %s (%ux%u)",
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else if (state.viewport_mode == ViewportMode::IsometricIndev) {
                        ImGui::TextDisabled(
                            "ЛКМ: курсор | Alt+ЛКМ: блок | Del/X: сломать | I: пипетка | ПКМ/СКМ: панорама | Q/E: 90° | Tab: режим | %s (%ux%u)",
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else {
                        ImGui::TextDisabled(
                            "WASD + E(вверх)/Q(вниз) + Shift(x3) | G: ходьба | ЛКМ по грани рамки: размер | Alt+ЛКМ: блок | Ctrl+,: настройки | %s (%ux%u)",
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

} // namespace mmep::desktop
