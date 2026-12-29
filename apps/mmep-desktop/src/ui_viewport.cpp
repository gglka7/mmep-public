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
#include <limits>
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

bool is_fluid_walk_block(std::string_view id) noexcept {
    return id == "minecraft:water" ||
           id == "minecraft:lava" ||
           id == "minecraft:bubble_column" ||
           id == "minecraft:seagrass" ||
           id == "minecraft:tall_seagrass" ||
           id == "minecraft:kelp" ||
           id == "minecraft:kelp_plant";
}

bool is_passable_walk_block(
    const mmep::world::BlockState& st,
    bool walk_through_doors,
    bool checking_ground_support) noexcept {
    if (st.is_air()) {
        return true;
    }
    auto prop_eq = [&](const char* k, std::string_view v) noexcept -> bool {
        auto it = st.properties.find(k);
        return it != st.properties.end() && it->second == v;
    };
    const std::string_view id = st.id;
    if (id.ends_with("_door") || id.ends_with("_fence_gate")) {
        if (walk_through_doors || prop_eq("open", "true")) {
            return true;
        }
        return false;
    }
    if (id.ends_with("_trapdoor")) {
        if (prop_eq("open", "true")) {
            return true;
        }
        if (walk_through_doors) {
            // Сохраняем опору под ногами на закрытом нижнем люке (half=bottom)
            if (checking_ground_support && !prop_eq("half", "top")) {
                return false;
            }
            return true;
        }
        return false;
    }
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

bool is_solid_world_block(
    mmep::world::WorldSession& session,
    std::int32_t x,
    std::int32_t y,
    std::int32_t z,
    bool walk_through_doors,
    bool checking_ground_support) {
    auto res = session.get_block(mmep::world::BlockPos{x, y, z});
    if (!res || res.value() == mmep::world::kAirStateId) {
        return false;
    }
    return !is_passable_walk_block(
        session.block_interner().get(res.value()),
        walk_through_doors,
        checking_ground_support);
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

bool aabb_collides_world(
    mmep::world::WorldSession& session,
    const glm::dvec3& feet,
    bool walk_through_doors,
    bool checking_ground_support = false) {
    const auto x0 = static_cast<std::int32_t>(std::floor(feet.x - kWalkRadius));
    const auto x1 = static_cast<std::int32_t>(std::floor(feet.x + kWalkRadius));
    const auto y0 = static_cast<std::int32_t>(std::floor(feet.y + kWalkSkin));
    const auto y1 = static_cast<std::int32_t>(std::floor(feet.y + kWalkHeight - kWalkSkin));
    const auto z0 = static_cast<std::int32_t>(std::floor(feet.z - kWalkRadius));
    const auto z1 = static_cast<std::int32_t>(std::floor(feet.z + kWalkRadius));

    for (std::int32_t y = y0; y <= y1; ++y) {
        for (std::int32_t z = z0; z <= z1; ++z) {
            for (std::int32_t x = x0; x <= x1; ++x) {
                if (is_solid_world_block(session, x, y, z, walk_through_doors, checking_ground_support)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool has_ground_support(
    mmep::world::WorldSession& session,
    const glm::dvec3& feet,
    bool walk_through_doors) {
    return aabb_collides_world(session, glm::dvec3(feet.x, feet.y - 0.02, feet.z), walk_through_doors, true);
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
    const bool pass_doors = state.settings.walk_through_doors;

    const double total_dt = std::clamp(static_cast<double>(dt_seconds), 0.001, 0.05);
    const int substeps = (total_dt > 0.018) ? 2 : 1;
    const double dt = total_dt / static_cast<double>(substeps);

    // Восстанавливаем точную физическую позицию стоп без визуального смещения плавного подъёма
    glm::dvec3 feet = state.camera.position() -
                      glm::dvec3(0.0, kWalkEyeHeight + state.camera_smooth_step_y, 0.0);

    // Не зависим от loaded_3d_chunks (VRAM-лимит больше не замораживает ходьбу!):
    // подгружаем физический чанк под ногами напрямую в кэш WorldSession.
    const mmep::world::ChunkPos foot_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(feet.x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(feet.z))),
    };
    auto foot_ptr = session.find_loaded_chunk_shared(foot_chunk);
    if (foot_ptr == nullptr) {
        auto loaded = session.get_chunk_shared(foot_chunk);
        if (loaded && loaded.value() != nullptr) {
            foot_ptr = loaded.value();
        }
    }
    state.walk_physics_frozen_loading = false;

    const glm::dvec3 h_fwd = state.camera.horizontal_forward();
    const glm::dvec3 r_dir = state.camera.right();
    glm::dvec3 wish = h_fwd * move_fwd + r_dir * move_right;
    const double wish_len = glm::length(wish);
    if (wish_len > 1e-6) {
        wish /= wish_len;
    }

    const double base_walk = std::clamp(static_cast<double>(state.settings.walk_speed), 2.0, 20.0);
    const double walk_speed = slow ? (base_walk * 0.42) : (sprint ? (base_walk * 1.85) : base_walk);

    if (foot_ptr == nullptr) {
        // Над пустотой (чанк ещё не сгенерирован в .mca): ставим гравитацию на паузу, но не морозим камеру!
        state.walk_physics_over_void = true;
        state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
        const double dy = (jump_or_up ? 1.0 : 0.0) - (crouch_or_down ? 1.0 : 0.0);
        if (wish_len > 1e-6 || std::fabs(dy) > 1e-6) {
            feet += wish * (walk_speed * total_dt);
            feet.y += dy * (walk_speed * 0.75 * total_dt);
            state.camera.set_position(feet + glm::dvec3(0.0, kWalkEyeHeight + state.camera_smooth_step_y, 0.0));
            state.camera_interaction_active = true;
        }
        return;
    }
    state.walk_physics_over_void = false;

    // Если игрок включил физику внутри твёрдого блока — мягко поднимаем его до 4 блоков вверх
    if (aabb_collides_world(session, feet, pass_doors)) {
        for (int lift = 1; lift <= 4; ++lift) {
            const glm::dvec3 candidate(feet.x, std::floor(feet.y) + static_cast<double>(lift), feet.z);
            if (!aabb_collides_world(session, candidate, pass_doors)) {
                feet = candidate;
                break;
            }
        }
    }

    for (int step = 0; step < substeps; ++step) {
        const auto bx = static_cast<std::int32_t>(std::floor(feet.x));
        const auto by_feet = static_cast<std::int32_t>(std::floor(feet.y + 0.25));
        const auto bz = static_cast<std::int32_t>(std::floor(feet.z));
        const bool in_fluid = is_fluid_world_block(session, bx, by_feet, bz);

        // Проверяем реальную опору под ногами (устраняет 1-кадровое дребезжание Y!)
        if (!in_fluid && state.camera_velocity.y <= 0.0) {
            state.camera_on_ground = has_ground_support(session, feet, pass_doors);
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
            if (!aabb_collides_world(session, try_x, pass_doors)) {
                feet.x = try_x.x;
            } else if (state.camera_on_ground || in_fluid) {
                const double lifted_y = std::floor(feet.y + kWalkSkin) + 1.0;
                const glm::dvec3 step_up(try_x.x, lifted_y, feet.z);
                const glm::dvec3 head_clear(feet.x, lifted_y, feet.z);
                if (!aabb_collides_world(session, head_clear, pass_doors) && !aabb_collides_world(session, step_up, pass_doors)) {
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
            if (!aabb_collides_world(session, try_z, pass_doors)) {
                feet.z = try_z.z;
            } else if (state.camera_on_ground || in_fluid) {
                const double lifted_y = std::floor(feet.y + kWalkSkin) + 1.0;
                const glm::dvec3 step_up(feet.x, lifted_y, try_z.z);
                const glm::dvec3 head_clear(feet.x, lifted_y, feet.z);
                if (!aabb_collides_world(session, head_clear, pass_doors) && !aabb_collides_world(session, step_up, pass_doors)) {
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
            const bool moving_down = (state.camera_velocity.y < 0.0);
            if (!aabb_collides_world(session, try_y, pass_doors, moving_down)) {
                feet.y = next_y;
                state.camera_on_ground = false;
                const double floor_guard = static_cast<double>(state.world_bounds_min_y) - 24.0;
                if (feet.y < floor_guard) {
                    feet.y = floor_guard;
                    state.camera_velocity.y = 0.0;
                    state.camera_on_ground = true;
                }
            } else if (moving_down) {
                feet.y = std::floor(next_y + kWalkSkin) + 1.0;
                state.camera_velocity.y = 0.0;
                state.camera_on_ground = true;
            } else {
                state.camera_velocity.y = 0.0;
            }
        } else if (!in_fluid && !has_ground_support(session, feet, pass_doors)) {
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
        if (!is_ortho && (state.viewport_dragging_rmb || io.KeyShift)) {
            const float min_s = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
            const float max_s = std::clamp(state.settings.camera_speed_max, std::max(min_s + 1.0f, 50.0f), 50000.0f);
            const float scaled = state.camera_speed * std::pow(1.25f, io.MouseWheel);
            state.camera_speed = std::clamp(scaled, min_s, max_s);
        } else if (!is_ortho) {
            const double dolly_step = std::max(4.0, static_cast<double>(state.camera_speed) * 0.25);
            state.camera.translate_world(
                state.camera.forward() * (static_cast<double>(io.MouseWheel) * dolly_step));
        } else {
            state.camera.zoom_ortho(static_cast<double>(io.MouseWheel));
        }
    }

    const bool any_modal_or_popup =
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) ||
        state.show_command_bar ||
        state.rebinding_key_action >= 0;
    const bool can_use_keys =
        !io.WantTextInput &&
        !io.KeyCtrl &&
        !any_modal_or_popup &&
        (viewport_focused || canvas_hovered || state.viewport_dragging_rmb || state.viewport_dragging_mmb);

    double move_fwd = 0.0;
    double move_right = 0.0;
    double move_up = 0.0;
    bool jump_or_up = false;
    bool crouch_or_down = false;

    if (can_use_keys) {
        const auto& kb = state.settings.keys;
        auto is_bound_pressed = [](int key_code, bool repeat = false) noexcept -> bool {
            return key_code != static_cast<int>(ImGuiKey_None) &&
                   ImGui::IsKeyPressed(static_cast<ImGuiKey>(key_code), repeat);
        };
        auto is_bound_down = [](ImGuiKey key_code) noexcept -> bool {
            return key_code != ImGuiKey_None && ImGui::IsKeyDown(key_code);
        };
        if (kb.cycle_viewport_mode != static_cast<int>(ImGuiKey_None) &&
            (ImGui::IsKeyPressed(ImGuiKey_Tab, false) ||
             is_bound_pressed(kb.cycle_viewport_mode, false))) {
            state.cycle_viewport_mode();
            state.camera_interaction_active = true;
            return;
        }
        if (kb.open_command_bar != static_cast<int>(ImGuiKey_None) &&
            (is_bound_pressed(kb.open_command_bar, false) ||
             ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false))) {
            state.show_command_bar = !state.show_command_bar;
            if (state.show_command_bar) {
                state.focus_command_bar_input = true;
                if (state.command_bar_input.empty()) {
                    state.command_bar_input = "/";
                }
            }
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) {
            state.viewport_show_hud = !state.viewport_show_hud;
            state.settings.show_viewport_hud = state.viewport_show_hud;
            state.save_settings();
        }
        if (is_bound_pressed(kb.toggle_hd_frame, false)) {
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
        } else if (!io.KeyAlt && is_bound_pressed(kb.toggle_walk_physics, false)) {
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
        if (is_bound_pressed(kb.focus_selection, false)) {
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
        if (is_bound_pressed(kb.tool_select, false)) {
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
            if (is_bound_down(key_up) || ImGui::IsKeyDown(ImGuiKey_Space)) {
                move_up += 1.0;
                jump_or_up = true;
            }
            if (is_bound_down(key_dn) || ImGui::IsKeyDown(ImGuiKey_C)) {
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

    if (!is_ortho && state.camera_walk_physics && state.session != nullptr) {
        if (state.is_bulk_edit_running() || state.is_streaming_3d_running()) {
            state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            state.walk_physics_frozen_loading = true;
            state.walk_physics_over_void = false;
            return;
        }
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
    state.walk_physics_frozen_loading = false;
    state.walk_physics_over_void = false;

    if (move_fwd != 0.0 || move_right != 0.0 || move_up != 0.0) {
        state.camera_interaction_active = true;
        const double dt = std::clamp(static_cast<double>(dt_seconds), 0.001, 0.05);
        double speed = is_ortho
            ? std::max(static_cast<double>(state.camera_speed), state.camera.ortho_height() * 0.70)
            : static_cast<double>(state.camera_speed);
        if (io.KeyShift) {
            speed *= std::clamp(static_cast<double>(state.settings.camera_sprint_multiplier), 1.5, 20.0);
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
            // Захватываем грань ТОЛЬКО у её центральной ручки (gizmo handle) или по самому контуру рамки,
            // чтобы при осмотре блоков внутри/сквозь выделение невидимая стена грани не перехватывала наведение!
            const double span1 = std::max(1.0, bmax[a1] - bmin[a1]);
            const double span2 = std::max(1.0, bmax[a2] - bmin[a2]);
            const double min_span = std::min(span1, span2);
            const double c1 = (bmin[a1] + bmax[a1]) * 0.5;
            const double c2 = (bmin[a2] + bmax[a2]) * 0.5;
            const double handle_r = std::clamp(min_span * 0.14, 0.75, 4.5);
            const double edge_band = std::clamp(min_span * 0.05, 0.25, 1.0);
            const bool near_handle =
                (std::fabs(pt[a1] - c1) <= handle_r && std::fabs(pt[a2] - c2) <= handle_r);
            const bool near_edge =
                (std::fabs(pt[a1] - bmin[a1]) <= edge_band ||
                 std::fabs(pt[a1] - bmax[a1]) <= edge_band ||
                 std::fabs(pt[a2] - bmin[a2]) <= edge_band ||
                 std::fabs(pt[a2] - bmax[a2]) <= edge_band);
            if ((near_handle || near_edge) && (!best.has_value() || t < best->t)) {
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
            state.mark_session_modified();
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
        state.active_workspace != StudioWorkspace::Editing ||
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
    const bool ui_keys_blocked =
        state.show_command_bar ||
        state.rebinding_key_action >= 0 ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    if (!io.WantTextInput && !io.KeyCtrl && !ui_keys_blocked && (viewport_focused || canvas_hovered)) {
        const auto& kb = state.settings.keys;
        if (kb.brush_smaller != static_cast<int>(ImGuiKey_None) &&
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.brush_smaller), true)) {
            state.brush_radius = std::clamp(state.brush_radius - 1, 1, 64);
            state.camera_interaction_active = true;
        }
        if (kb.brush_larger != static_cast<int>(ImGuiKey_None) &&
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.brush_larger), true)) {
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
            state.mark_session_modified();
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
    // Не читаем ChunkData во время массового редактирования в воркере (мутация секций)
    if (state.is_bulk_edit_running()) {
        state.hover_hit_3d.reset();
        state.hover_block_label.clear();
        state.hover_biome_label.clear();
        return;
    }

    mmep::render::RaycastOptions ray_opts{};
    ray_opts.max_distance = state.camera.is_ortho()
        ? std::max(32768.0, state.camera.ortho_height() * 10.0)
        : 512.0;
    ray_opts.max_steps = state.camera.is_ortho() ? 4096 : 1024;
    // Быстрый отсев на большой высоте (например, полёт на Y=3000+): не запускаем DDA по пустоте
    if (!state.camera.is_ortho()) {
        const double dx = (ray.origin.x < static_cast<double>(state.loaded_3d_min.x))
            ? (static_cast<double>(state.loaded_3d_min.x) - ray.origin.x)
            : ((ray.origin.x > static_cast<double>(state.loaded_3d_max.x + 1))
                   ? (ray.origin.x - static_cast<double>(state.loaded_3d_max.x + 1))
                   : 0.0);
        const double dy = (ray.origin.y < static_cast<double>(state.loaded_3d_min.y))
            ? (static_cast<double>(state.loaded_3d_min.y) - ray.origin.y)
            : ((ray.origin.y > static_cast<double>(state.loaded_3d_max.y + 1))
                   ? (ray.origin.y - static_cast<double>(state.loaded_3d_max.y + 1))
                   : 0.0);
        const double dz = (ray.origin.z < static_cast<double>(state.loaded_3d_min.z))
            ? (static_cast<double>(state.loaded_3d_min.z) - ray.origin.z)
            : ((ray.origin.z > static_cast<double>(state.loaded_3d_max.z + 1))
                   ? (ray.origin.z - static_cast<double>(state.loaded_3d_max.z + 1))
                   : 0.0);
        const double limit = ray_opts.max_distance + 16.0;
        if (dx * dx + dy * dy + dz * dz > limit * limit) {
            state.hover_hit_3d.reset();
            state.hover_block_label.clear();
            state.hover_biome_label.clear();
            return;
        }
    }
    // По умолчанию луч проходит сквозь воду/лаву, чтобы можно было легко выделять гравий/блоки на дне!
    ray_opts.include_fluids = state.settings.raycast_select_fluids && state.mesh_options.include_fluids;
    // КРИТИЧНО: никогда не читаем .mca с диска на ховере 60 FPS (исправляет просадку FPS после Stop!)
    ray_opts.cached_chunks_only = true;
    ray_opts.allowed_chunks = state.loaded_3d_chunks.empty() ? nullptr : &state.loaded_3d_chunks;

    auto hit = mmep::render::raycast_world_box(
        *state.session, ray, state.loaded_3d_min, state.loaded_3d_max, ray_opts);
    // Если видимый в 3D VRAM чанк вытеснился из 128 МБ LRU-кэша WorldSession, ховер начинает мигать.
    // Аккуратно подгружаем 1–2 пересечённых чанка (<=12 Гц и только при сдвиге мыши >2 px), когда воркеры свободны.
    if (!hit.has_value() && !state.loaded_3d_chunks.empty() &&
        !state.is_streaming_3d_running() && !state.is_job_running()) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const double now_t = ImGui::GetTime();
        const float mdx = mp.x - state.hover_reload_last_mouse_x;
        const float mdy = mp.y - state.hover_reload_last_mouse_y;
        if ((now_t - state.hover_reload_last_time) >= (1.0 / 12.0) && (mdx * mdx + mdy * mdy) >= 4.0f) {
            state.hover_reload_last_time = now_t;
            state.hover_reload_last_mouse_x = mp.x;
            state.hover_reload_last_mouse_y = mp.y;
            const double dir_len = glm::length(ray.direction);
            if (std::isfinite(dir_len) && dir_len > 1e-9) {
                const glm::dvec3 dir = ray.direction / dir_len;
                const double bmin[3] = {
                    static_cast<double>(state.loaded_3d_min.x),
                    static_cast<double>(state.loaded_3d_min.y),
                    static_cast<double>(state.loaded_3d_min.z)};
                const double bmax[3] = {
                    static_cast<double>(state.loaded_3d_max.x + 1),
                    static_cast<double>(state.loaded_3d_max.y + 1),
                    static_cast<double>(state.loaded_3d_max.z + 1)};
                const double orig[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
                const double d[3] = {dir.x, dir.y, dir.z};
                double t0 = 0.0;
                double t1 = ray_opts.max_distance;
                bool slab_ok = true;
                for (int i = 0; i < 3; ++i) {
                    if (std::fabs(d[i]) < 1e-12) {
                        if (orig[i] < bmin[i] || orig[i] >= bmax[i]) { slab_ok = false; break; }
                    } else {
                        const double inv = 1.0 / d[i];
                        double a = (bmin[i] - orig[i]) * inv;
                        double b = (bmax[i] - orig[i]) * inv;
                        if (a > b) std::swap(a, b);
                        t0 = std::max(t0, a);
                        t1 = std::min(t1, b);
                        if (t0 > t1) { slab_ok = false; break; }
                    }
                }
                if (slab_ok) {
                    int loaded_now = 0;
                    mmep::world::ChunkPos prev_cp{std::numeric_limits<std::int32_t>::min(), 0};
                    for (double t = t0; t <= t1 && loaded_now < 2; t += 8.0) {
                        const glm::dvec3 p = ray.origin + dir * t;
                        const mmep::world::ChunkPos cp{
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(p.x))),
                            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(p.z)))};
                        if (cp == prev_cp) {
                            continue;
                        }
                        prev_cp = cp;
                        if (state.loaded_3d_chunks.contains(cp) &&
                            state.session->find_loaded_chunk_shared(cp) == nullptr) {
                            if (state.session->get_chunk_shared(cp)) {
                                ++loaded_now;
                            }
                        }
                    }
                    if (loaded_now > 0) {
                        hit = mmep::render::raycast_world_box(
                            *state.session, ray, state.loaded_3d_min, state.loaded_3d_max, ray_opts);
                    }
                }
            }
        }
    }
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

    // В рабочей зоне «Обзор» отключаем кисти/установку/удаление — остаётся только инспекция блоков и выделение области!
    if (state.active_workspace == StudioWorkspace::Overview) {
        auto& ghost = state.ghost_preview;
        ghost.has_hit_face = true;
        ghost.hit_block = hit->block;
        ghost.hit_normal = hit->face_normal;
        ghost.kind = mmep::render::GhostPreviewKind::BlockBox;
        ghost.center = hit->block;
        ghost.color = {colors.accent.x, colors.accent.y, colors.accent.z, 0.85f};
        return;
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
    if (!io.WantTextInput && !io.KeyCtrl && !ui_keys_blocked) {
        if (state.editor_tool == EditorTool::PasteStamp &&
            state.clipboard.has_value() &&
            ImGui::IsKeyPressed(ImGuiKey_R, false)) {
            state.rotate_clipboard_90(io.KeyShift ? -1 : +1);
            state.camera_interaction_active = true;
            return;
        }
        const auto& kb = state.settings.keys;
        if (kb.tool_eyedropper != static_cast<int>(ImGuiKey_None) &&
            ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.tool_eyedropper), false)) {
            state.pick_eyedropper_at(hit->block);
            state.camera_interaction_active = true;
            return;
        }
        if (kb.delete_selection != static_cast<int>(ImGuiKey_None) &&
            (ImGui::IsKeyPressed(static_cast<ImGuiKey>(kb.delete_selection), false) ||
             ImGui::IsKeyPressed(ImGuiKey_X, false))) {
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
                state.mark_session_modified();
            } else if (io.KeyCtrl) {
                state.selection_max = hit->block;
                state.cursor_block = hit->block;
                state.mark_session_modified();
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
                    state.map_2d_radius_mode = false;
                    state.fit_map_2d_to_world(est_canvas_w, est_canvas_h);
                }
                ImGui::SameLine();
                {
                    char rad2d_lbl[40];
                    if (state.map_2d_radius_mode) {
                        std::snprintf(rad2d_lbl, sizeof(rad2d_lbl), "2D: Вокруг (R:%d)", state.map_2d_radius_chunks);
                    } else {
                        std::snprintf(rad2d_lbl, sizeof(rad2d_lbl), "2D: Весь");
                    }
                    if (draw_viewport_toggle_chip(rad2d_lbl, state.map_2d_radius_mode, colors)) {
                        state.map_2d_radius_mode = !state.map_2d_radius_mode;
                        if (state.session != nullptr && !state.is_map_job_running()) {
                            state.start_map_2d_job();
                        }
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(
                            "Переключить 2D-карту:\n"
                            "• 2D: Весь — адаптивная обзорная карта всего мира\n"
                            "• 2D: Вокруг — быстрая детальная 2D-карта в радиусе %d чанков вокруг текущей камеры",
                            state.map_2d_radius_chunks);
                    }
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
                ImGui::SameLine();
                if (draw_viewport_toggle_chip("Граница", state.map_2d_view.show_world_border, colors)) {
                    state.map_2d_view.show_world_border = !state.map_2d_view.show_world_border;
                    state.show_world_border_overlay = state.map_2d_view.show_world_border;
                }
                ImGui::SameLine();
                if (draw_viewport_toggle_chip("Игроки", state.map_2d_view.show_players, colors)) {
                    state.map_2d_view.show_players = !state.map_2d_view.show_players;
                    state.show_world_players = state.map_2d_view.show_players;
                }
            } else {
                // 3D / Орто / 2.5D: многопоточная прогрузка больших областей, режим поверхности и лимиты
                static constexpr int kRadiusOptions[] = {8, 12, 16, 24, 32, 48, 64, 96, 128};
                char rad_label[24];
                std::snprintf(rad_label, sizeof(rad_label), "R:%d", state.stream_radius_chunks);
                ImGui::SetNextItemWidth(78.0f);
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
                    ImGui::SetTooltip(
                        state.settings.enable_distant_lod
                            ? "Загрузить весь мир целиком (до 65 536 чанков: вблизи детали 1:1, вдали 4×4 LOD с авто-детализацией при подлёте)"
                            : "Загрузить весь мир целиком (до 65 536 чанков с 4×4 GPU-батчингом поверхности в пределах лимита VRAM/RAM)");
                }
                ImGui::EndDisabled();

                ImGui::SameLine();
                const bool surface_effective =
                    (state.surface_render_mode == SurfaceRenderMode::ForceSurface) ||
                    (state.surface_render_mode == SurfaceRenderMode::Auto && state.active_scene_surface_only);
                const char* surf_label =
                    (state.surface_render_mode == SurfaceRenderMode::ForceFullCaves)
                        ? "Пещеры: ВКЛ"
                        : ((state.surface_render_mode == SurfaceRenderMode::Auto && state.active_scene_surface_only)
                               ? "Поверхн. (авто)"
                               : "Поверхн.");
                if (draw_viewport_toggle_chip(surf_label, surface_effective, colors)) {
                    if (surface_effective) {
                        // Явно фиксируем «Полная геометрия + пещеры», чтобы авто-порог не включал Поверхность обратно!
                        state.surface_render_mode = SurfaceRenderMode::ForceFullCaves;
                        state.mesh_options.surface_only = false;
                        state.active_scene_surface_only = false;
                    } else if (state.surface_render_mode == SurfaceRenderMode::ForceFullCaves) {
                        state.surface_render_mode = SurfaceRenderMode::ForceSurface;
                        state.mesh_options.surface_only = true;
                    } else {
                        state.surface_render_mode = SurfaceRenderMode::ForceSurface;
                        state.mesh_options.surface_only = true;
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
                        "Переключение геометрии: «Только поверхность» <-> «Полная (с пещерами)».\n"
                        "• Поверхн. — экономия VRAM в 5-10× для огромных карт.\n"
                        "• Пещеры: ВКЛ — строит все пещеры, подземелья и интерьеры без авто-обрезки.");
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
                    char spd_btn[32];
                    std::snprintf(spd_btn, sizeof(spd_btn), "%.0f бл/с##SpdPopBtn", state.camera_speed);
                    if (ImGui::Button(spd_btn)) {
                        ImGui::OpenPopup("##CamSpeedQuickPopup");
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Скорость полёта (также «ПКМ + Колесо» или «Shift + Колесо», до %.0f бл/с)",
                                          state.settings.camera_speed_max);
                    }
                    if (ImGui::BeginPopup("##CamSpeedQuickPopup")) {
                        const float min_s = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
                        const float max_s = std::clamp(state.settings.camera_speed_max, std::max(min_s + 1.0f, 50.0f), 50000.0f);
                        ImGui::TextDisabled("Скорость полёта (бл/с):");
                        ImGui::SetNextItemWidth(200.0f);
                        ImGui::SliderFloat("##QuickSpdSld", &state.camera_speed, min_s, max_s, "%.0f", ImGuiSliderFlags_Logarithmic);
                        static constexpr float kPresets[] = {12.0f, 32.0f, 120.0f, 500.0f, 2000.0f, 5000.0f};
                        for (int pi = 0; pi < 6; ++pi) {
                            if (pi > 0) ImGui::SameLine(0.0f, 4.0f);
                            char pb[16];
                            std::snprintf(pb, sizeof(pb), "%.0f", kPresets[pi]);
                            if (ImGui::SmallButton(pb)) {
                                state.camera_speed = std::clamp(kPresets[pi], min_s, max_s);
                            }
                        }
                        ImGui::EndPopup();
                    }

                    ImGui::SameLine();
                    if (draw_icon_small_button(UiIcon::PhysicsWalk, "Ходьба", colors, state.camera_walk_physics)) {
                        state.camera_walk_physics = !state.camera_walk_physics;
                        state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
                        state.camera_on_ground = false;
                        state.walk_physics_over_void = false;
                    }
                    if (ImGui::BeginPopupContextItem("##WalkBtnCtx")) {
                        ImGui::TextDisabled("Параметры режима ходьбы");
                        ImGui::Separator();
                        if (ImGui::Checkbox("Проходить сквозь двери / калитки / люки##WalkDoors",
                                            &state.settings.walk_through_doors)) {
                            state.save_settings();
                        }
                        ImGui::TextDisabled("Закрытые нижние люки сохраняют опору под ногами.");
                        ImGui::EndPopup();
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(
                            "Ходьба с гравитацией и коллизией (%s) или /gm walk | /gm fly\nПКМ: настройки прохода сквозь двери (%s)",
                            key_display_name(state.settings.keys.toggle_walk_physics),
                            state.settings.walk_through_doors ? "вкл" : "выкл");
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
                    if (ImGui::Checkbox("HUD телеметрии (F3)", &state.viewport_show_hud)) {
                        state.settings.show_viewport_hud = state.viewport_show_hud;
                        state.save_settings();
                    }
                    ImGui::Checkbox("Рамка выделения (редактирование)", &state.viewport_show_selection_box);
                    if (ImGui::Checkbox("Граница мира (World Border)", &state.show_world_border_overlay)) {
                        state.map_2d_view.show_world_border = state.show_world_border_overlay;
                    }
                    if (ImGui::Checkbox("Игроки мира (летающие головы)", &state.show_world_players)) {
                        state.map_2d_view.show_players = state.show_world_players;
                    }
                    if (is_persp) {
                        if (ImGui::Checkbox("Атмосферный туман", &state.viewport_enable_fog)) {
                            state.settings.enable_fog = state.viewport_enable_fog;
                        }
                    }
                    if (ImGui::Checkbox("Мипмапы текстур (сглаживание вдали)", &state.settings.use_atlas_mipmaps)) {
                        state.save_settings();
                    }
                    if (ImGui::Checkbox("Оптимизация дальних чанков (LOD)", &state.settings.enable_distant_lod)) {
                        state.save_settings();
                    }
                    if (ImGui::Checkbox("Показывать барьеры (minecraft:barrier)", &state.mesh_options.show_barrier_blocks)) {
                        state.settings.show_barrier_blocks = state.mesh_options.show_barrier_blocks;
                    }
                    if (ImGui::Checkbox("Скрывать дно мира (грани в пустоту)", &state.mesh_options.cull_void_bottom)) {
                        if (state.session) {
                            if (state.active_scene_whole_world) {
                                state.start_viewport_mesh_whole_world_surface();
                            } else if (state.active_scene_clip_xz) {
                                state.start_viewport_mesh_job();
                            } else {
                                state.start_viewport_mesh_around_camera(false);
                            }
                        }
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("Не строить невидимую нижнюю грань коренной породы на Y=min_y.\nСнижает число треугольников и VRAM почти в 2 раза на плоских мирах.");
                    }
                    if (ImGui::Checkbox("Выделять жидкости лучом (вода/лава)", &state.settings.raycast_select_fluids)) {
                        state.save_settings();
                    }
                    ImGui::Checkbox("Рамка кадра HD PNG (WYSIWYG)", &state.hd_screenshot.show_frame_overlay);
                    ImGui::Separator();
                    static constexpr const char* kSurfModes[] = {
                        "Поверхность: Авто",
                        "Только поверхность",
                        "Полная геометрия (пещеры)",
                    };
                    int sm = static_cast<int>(state.surface_render_mode);
                    ImGui::SetNextItemWidth(220.0f);
                    if (ImGui::Combo("Геометрия##ViewSurfMode", &sm, kSurfModes, 3)) {
                        state.surface_render_mode = static_cast<SurfaceRenderMode>(sm);
                        state.mesh_options.surface_only = (state.surface_render_mode == SurfaceRenderMode::ForceSurface);
                    }
                    ImGui::Checkbox("Авто-скрытие закрытых пещер (>64 ч.)", &state.stream_cull_caves_auto);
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
                    state.open_mojang_downloader();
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

        // 1c-bis. Умное предупреждение для реально больших миров (> 2048 чанков или > 32 регионов):
        // показывается ТОЛЬКО в 2D-карте (не мешает в 3D и 2.5D!).
        if (state.session != nullptr &&
            state.viewport_mode == ViewportMode::Map2D &&
            state.is_huge_world() &&
            !state.huge_world_banner_dismissed) {
            const float banner_h = ImGui::GetFrameHeight() + 6.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.14f, 0.22f, 0.28f, 0.96f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
            if (ImGui::BeginChild(
                    "##HugeWorldSmartBanner",
                    ImVec2(0.0f, banner_h),
                    ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImGui::TextColored(
                    colors.accent_hover,
                    "Большая карта (%zu рег., %zu ч.) — для быстрого 2D-вида используйте радиус вокруг камеры:",
                    state.world_region_files.size(),
                    state.world_existing_chunks.size());
                ImGui::SameLine(0.0f, 8.0f);
                if (ImGui::SmallButton("2D вокруг камеры (R:32)")) {
                    state.map_2d_radius_mode = true;
                    state.map_2d_radius_chunks = 32;
                    state.huge_world_banner_dismissed = true;
                    if (!state.is_map_job_running()) {
                        state.start_map_2d_job();
                    }
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("Весь мир (обзор)")) {
                    state.map_2d_radius_mode = false;
                    state.huge_world_banner_dismissed = true;
                    if (!state.is_map_job_running()) {
                        state.start_map_2d_job();
                    }
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("×##DismissHugeWorld")) {
                    state.huge_world_banner_dismissed = true;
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

                // 2.05 Имена и мини-головы игроков мира поверх 3D-вьюпорта (ближайшие 64 + защита от наложения на мега-мирах 1000+)
                if (state.show_world_players && state.session != nullptr && !state.world_players.empty() &&
                    canvas_size.x > 64.0f && canvas_size.y > 64.0f) {
                    const std::string& active_dim = state.session->dimension().id;
                    const glm::dvec3 ref_orig = state.camera.reference_origin();
                    const float vp_aspect = canvas_size.x / std::max(1.0f, canvas_size.y);
                    const glm::mat4 vp_mat = state.camera.view_projection_relative(vp_aspect);

                    struct ProjectedPlayerLabel {
                        const mmep::world::WorldPlayerInfo* p = nullptr;
                        float sx = 0.0f;
                        float sy = 0.0f;
                        double dist_m = 0.0;
                    };
                    std::vector<ProjectedPlayerLabel> projected;
                    projected.reserve(std::min<std::size_t>(state.world_players.size(), 256ULL));
                    for (const auto& p : state.world_players) {
                        if (p.dimension != active_dim) {
                            continue;
                        }
                        const double dx = p.x - ref_orig.x;
                        const double dy = (p.y + 2.35) - ref_orig.y;
                        const double dz = p.z - ref_orig.z;
                        if (std::fabs(dx) > 32768.0 || std::fabs(dz) > 32768.0) {
                            continue;
                        }
                        const glm::vec4 clip = vp_mat * glm::vec4(
                            static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz), 1.0f);
                        if (clip.w <= 1e-4f) {
                            continue;
                        }
                        const float ndc_x = clip.x / clip.w;
                        const float ndc_y = clip.y / clip.w;
                        const float ndc_z = clip.z / clip.w;
                        if (ndc_x < -1.05f || ndc_x > 1.05f || ndc_y < -1.05f || ndc_y > 1.05f || ndc_z < 0.0f) {
                            continue;
                        }
                        projected.push_back(ProjectedPlayerLabel{
                            &p,
                            canvas_pos.x + (ndc_x * 0.5f + 0.5f) * canvas_size.x,
                            canvas_pos.y + (0.5f - ndc_y * 0.5f) * canvas_size.y,
                            std::sqrt(dx * dx + dy * dy + dz * dz),
                        });
                    }
                    constexpr std::size_t kMaxVisiblePlayerLabels3D = 64ULL;
                    if (projected.size() > kMaxVisiblePlayerLabels3D) {
                        std::nth_element(
                            projected.begin(),
                            projected.begin() + static_cast<std::ptrdiff_t>(kMaxVisiblePlayerLabels3D),
                            projected.end(),
                            [](const auto& a, const auto& b) { return a.dist_m < b.dist_m; });
                        projected.resize(kMaxVisiblePlayerLabels3D);
                    }
                    std::sort(projected.begin(), projected.end(), [](const auto& a, const auto& b) {
                        return a.dist_m < b.dist_m;
                    });

                    std::vector<ImVec4> placed_rects;
                    placed_rects.reserve(projected.size());
                    dl->PushClipRect(canvas_pos, canvas_end, true);
                    for (const auto& item : projected) {
                        const auto& p = *item.p;
                        const float sx = item.sx;
                        const float sy = item.sy;
                        const double dist_m = item.dist_m;
                        const std::string& p_disp = p.display_name();
                        char tag_buf[128];
                        if (dist_m >= 1000.0) {
                            std::snprintf(tag_buf, sizeof(tag_buf), "%s  %.1fкм", p_disp.c_str(), dist_m / 1000.0);
                        } else {
                            std::snprintf(tag_buf, sizeof(tag_buf), "%s  %.0fм", p_disp.c_str(), dist_m);
                        }

                        const ImVec2 ts = ImGui::CalcTextSize(tag_buf);
                        constexpr float kHeadSz = 12.0f;
                        const float pill_w = kHeadSz + 6.0f + ts.x + 10.0f;
                        const float pill_h = std::max(kHeadSz + 4.0f, ts.y + 4.0f);
                        const ImVec2 bp0(sx - pill_w * 0.5f, sy - pill_h - 6.0f);
                        const ImVec2 bp1(bp0.x + pill_w, bp0.y + pill_h);

                        // Подавляем перекрывающиеся подписи дальних игроков (чтобы при 1000+ игроков не было каши текста)
                        bool overlaps = false;
                        for (const auto& r : placed_rects) {
                            if (bp0.x < r.z && bp1.x > r.x && bp0.y < r.w && bp1.y > r.y) {
                                overlaps = true;
                                break;
                            }
                        }
                        if (overlaps) {
                            continue;
                        }
                        placed_rects.emplace_back(bp0.x - 2.0f, bp0.y - 2.0f, bp1.x + 2.0f, bp1.y + 2.0f);

                        const ImU32 accent_col = p.is_singleplayer
                            ? IM_COL32(255, 212, 74, 240)
                            : IM_COL32(86, 226, 255, 240);

                        dl->AddLine(ImVec2(sx, bp1.y), ImVec2(sx, sy), accent_col, 1.25f);
                        dl->AddRectFilled(bp0, bp1, IM_COL32(14, 17, 24, 220), 3.0f);
                        dl->AddRect(bp0, bp1, accent_col, 3.0f, 0, 1.0f);

                        // Стилизованная мини-голова Minecraft (волосы, лицо, глаза)
                        const ImVec2 h0(bp0.x + 4.0f, bp0.y + (pill_h - kHeadSz) * 0.5f);
                        const ImVec2 h1(h0.x + kHeadSz, h0.y + kHeadSz);
                        dl->AddRectFilled(h0, h1, IM_COL32(204, 158, 122, 255));
                        dl->AddRectFilled(h0, ImVec2(h1.x, h0.y + 3.5f), p.is_singleplayer ? IM_COL32(88, 56, 36, 255) : IM_COL32(52, 78, 112, 255));
                        dl->AddRectFilled(ImVec2(h0.x + 2.0f, h0.y + 5.0f), ImVec2(h0.x + 4.5f, h0.y + 7.2f), IM_COL32(42, 48, 72, 255));
                        dl->AddRectFilled(ImVec2(h1.x - 4.5f, h0.y + 5.0f), ImVec2(h1.x - 2.0f, h0.y + 7.2f), IM_COL32(42, 48, 72, 255));
                        dl->AddRect(h0, h1, IM_COL32(24, 24, 28, 220), 0.0f, 0, 1.0f);

                        dl->AddText(ImVec2(h1.x + 5.0f, bp0.y + (pill_h - ts.y) * 0.5f), IM_COL32(240, 244, 252, 255), tag_buf);
                    }
                    dl->PopClipRect();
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

                // Обновляем центр полотна для телепорта курсора в центр вьюпорта после бесконечного вращения
                state.viewport_center_x = canvas_pos.x + canvas_size.x * 0.5f;
                state.viewport_center_y = canvas_pos.y + canvas_size.y * 0.5f;

                // 2a. Вертикальная T-панель инструментов слева во вьюпорте (только в рабочей зоне «Редактирование»!)
                const bool is_editing_ws = (state.active_workspace == StudioWorkspace::Editing);
                const bool show_tpanel = is_editing_ws && (canvas_size.x > 260.0f && canvas_size.y > 260.0f);
                const ImVec2 tpanel_min(canvas_pos.x + 10.0f, canvas_pos.y + 10.0f);
                const ImVec2 tpanel_max(canvas_pos.x + 54.0f, canvas_pos.y + 324.0f);
                const bool over_tpanel = show_tpanel &&
                    io.MousePos.x >= tpanel_min.x && io.MousePos.x <= tpanel_max.x &&
                    io.MousePos.y >= tpanel_min.y && io.MousePos.y <= tpanel_max.y;

                // Интерактивная миникарта в правом нижнем углу 3D-вьюпорта (переключается клавишей M без модификаторов)
                const bool any_popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) ||
                    state.show_preferences_modal || state.show_mods_manager_modal ||
                    state.show_save_confirm_modal || state.show_obj_tex_conflict_modal ||
                    state.show_unsaved_close_tab_modal ||
                    state.show_unsaved_exit_modal || state.show_command_bar;
                if (!io.WantTextInput && !any_popup_open && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                    state.rebinding_key_action < 0 && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
                    state.show_3d_minimap = !state.show_3d_minimap;
                }
                const bool show_minimap = state.show_3d_minimap &&
                    renderer.map_2d_texture() != nullptr &&
                    state.map_2d_meta.valid &&
                    state.map_2d_meta.width > 0 && state.map_2d_meta.height > 0 &&
                    canvas_size.x > 520.0f && canvas_size.y > 340.0f;
                constexpr float kMiniSz = 160.0f;
                const ImVec2 mini_p0(canvas_end.x - kMiniSz - 12.0f, canvas_end.y - kMiniSz - 12.0f);
                const ImVec2 mini_p1(mini_p0.x + kMiniSz, mini_p0.y + kMiniSz);
                const bool over_minimap = show_minimap &&
                    io.MousePos.x >= mini_p0.x && io.MousePos.x <= mini_p1.x &&
                    io.MousePos.y >= mini_p0.y && io.MousePos.y <= mini_p1.y;

                // Плавающий бейдж «Обзор • инспекция и фильтры» убран по итогам QA, чтобы не закрывать сцену
                handle_viewport_camera_input(
                    state,
                    canvas_hovered && !over_tpanel && !over_minimap,
                    viewport_focused,
                    canvas_size.y,
                    dt_seconds);

                handle_viewport_3d_editing(
                    state,
                    colors,
                    canvas_pos,
                    canvas_size,
                    canvas_hovered && !over_tpanel && !over_minimap,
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

                // Вращающийся 3D-триэдр мировых осей X / Y / Z (поднимаем над миникартой, чтобы не было наложения!)
                if (canvas_size.x > 120.0f && canvas_size.y > 120.0f) {
                    const float triad_y = show_minimap ? (mini_p0.y - 36.0f) : (canvas_end.y - 42.0f);
                    draw_orientation_triad(
                        dl,
                        ImVec2(canvas_end.x - 42.0f, triad_y),
                        state.camera);
                }

                // 3. Компактный клик-сквозной HUD телеметрии с автоподбором ширины (не обрезает VRAM и не дёргается!)
                if (state.viewport_show_hud) {
                const auto scene_stats = renderer.scene_stats();
                const bool is_ortho = state.camera.is_ortho();
                const glm::dvec3 ref_pt = is_ortho ? state.camera.iso_target() : state.camera.position();

                // Компактный компас направления камеры (С / СВ / В / ЮВ / Ю / ЮЗ / З / СЗ)
                const glm::dvec3 hfwd = state.camera.horizontal_forward();
                const double heading_deg = std::fmod(std::atan2(hfwd.x, -hfwd.z) * (180.0 / 3.14159265358979323846) + 360.0, 360.0);
                static constexpr const char* kDirs[8] = {"С", "СВ", "В", "ЮВ", "Ю", "ЮЗ", "З", "СЗ"};
                const char* cardinal = kDirs[static_cast<int>(std::floor((heading_deg + 22.5) / 45.0)) & 7];

                char hud_line1[256]{};
                if (!is_ortho && state.camera_walk_physics) {
                    const char* walk_tag = state.walk_physics_frozen_loading
                        ? "[ХОДЬБА • ЗАГРУЗКА]"
                        : (state.walk_physics_over_void
                               ? "[ХОДЬБА • ПУСТОТА]"
                               : (state.settings.walk_through_doors ? "[ХОДЬБА • ДВЕРИ]" : "[ХОДЬБА]"));
                    std::snprintf(
                        hud_line1, sizeof(hud_line1),
                        "X:%.0f  Y:%.0f  Z:%.0f  |  %s %.0f°  |  Чанк (%d, %d)  |  %s",
                        ref_pt.x, ref_pt.y, ref_pt.z, cardinal, heading_deg,
                        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.x))),
                        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.z))),
                        walk_tag);
                } else {
                    std::snprintf(
                        hud_line1, sizeof(hud_line1),
                        "X:%.0f  Y:%.0f  Z:%.0f  |  %s %.0f°  |  Чанк (%d, %d)  |  %.0f бл/с",
                        ref_pt.x, ref_pt.y, ref_pt.z, cardinal, heading_deg,
                        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.x))),
                        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_pt.z))),
                        state.camera_speed);
                }

                char hud_line2[256]{};
                if (scene_stats.has_scene) {
                    const std::size_t total_tris =
                        scene_stats.opaque_triangles +
                        scene_stats.cutout_triangles +
                        scene_stats.translucent_triangles;
                    const double vram_mb =
                        static_cast<double>(scene_stats.gpu_geometry_bytes) / (1024.0 * 1024.0);
                    const std::size_t det_chunks = state.loaded_3d_detailed_chunks.empty()
                        ? scene_stats.chunk_count
                        : state.loaded_3d_detailed_chunks.size();
                    if (scene_stats.lod_bucket_count > 0) {
                        std::snprintf(
                            hud_line2, sizeof(hud_line2),
                            "Сцена: %zu дет. + %zu LOD(4×4) [%zu ч.] | %.1fk треуг. | VRAM %.1f МиБ",
                            det_chunks, scene_stats.lod_bucket_count, state.loaded_3d_chunks.size(),
                            static_cast<double>(total_tris) / 1000.0, vram_mb);
                    } else if (state.active_scene_batched_4x4) {
                        std::snprintf(
                            hud_line2, sizeof(hud_line2),
                            "Сцена: %zu ч. (%zu/%zu батчей 4×4) | %.1fk треуг. | VRAM %.1f МиБ",
                            det_chunks, scene_stats.visible_chunks_last_frame, scene_stats.chunk_count,
                            static_cast<double>(total_tris) / 1000.0, vram_mb);
                    } else {
                        std::snprintf(
                            hud_line2, sizeof(hud_line2),
                            "Сцена: %zu/%zu ч. | %.1fk треуг. | VRAM %.1f МиБ",
                            scene_stats.visible_chunks_last_frame, scene_stats.chunk_count,
                            static_cast<double>(total_tris) / 1000.0, vram_mb);
                    }
                } else {
                    std::snprintf(hud_line2, sizeof(hud_line2), "Нажмите «Вокруг камеры» для прогрузки 3D");
                }

                std::string hud_hover_line;
                if (state.hover_hit_3d.has_value() && !state.hover_block_label.empty()) {
                    const auto& hb = state.hover_hit_3d->block;
                    std::string biome_fmt;
                    if (!state.hover_biome_label.empty()) {
                        std::string_view bv(state.hover_biome_label);
                        if (bv.starts_with("minecraft:")) {
                            bv.remove_prefix(10);
                        }
                        if (bv == "the_void") {
                            biome_fmt = " | Биом: пустота (the_void)";
                        } else {
                            biome_fmt = " | Биом: " + std::string(bv);
                        }
                    }
                    std::string short_blk = state.hover_block_label;
                    if (short_blk.size() > 54) {
                        short_blk.resize(51);
                        short_blk += "...";
                    }
                    char hbuf[320]{};
                    std::snprintf(hbuf, sizeof(hbuf), "%s (%d, %d, %d)%s",
                                  short_blk.c_str(), hb.x, hb.y, hb.z, biome_fmt.c_str());
                    hud_hover_line = hbuf;
                }

                if (state.fonts.mono != nullptr) {
                    ImGui::PushFont(state.fonts.mono);
                }
                float req_text_w = std::max(
                    ImGui::CalcTextSize(hud_line1).x,
                    ImGui::CalcTextSize(hud_line2).x);
                if (!hud_hover_line.empty()) {
                    req_text_w = std::max(req_text_w, ImGui::CalcTextSize(hud_hover_line.c_str()).x);
                }
                if (state.fonts.mono != nullptr) {
                    ImGui::PopFont();
                }

                const float hud_x = canvas_pos.x + (show_tpanel ? 62.0f : 10.0f);
                const float hud_y = canvas_pos.y + 10.0f;
                const float max_hud_w = std::max(260.0f, canvas_end.x - hud_x - 16.0f);
                // Вычисляем реальную ширину текста + запас 24px, без обрезки «VRAM ...»
                static float s_hud_sticky_w = 560.0f;
                const float desired_w = std::max(560.0f, req_text_w + 24.0f);
                if (desired_w > s_hud_sticky_w) {
                    s_hud_sticky_w = desired_w;
                } else if (desired_w + 120.0f < s_hud_sticky_w) {
                    s_hud_sticky_w = std::max(560.0f, desired_w + 32.0f);
                }
                const float stable_hud_w = std::min(std::max(desired_w, s_hud_sticky_w), max_hud_w);
                ImGui::SetCursorScreenPos(ImVec2(hud_x, hud_y));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.10f, 0.12f, 0.80f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));
                if (ImGui::BeginChild(
                        "##ViewportTelemetryHud3D",
                        ImVec2(stable_hud_w, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                        ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse |
                            ImGuiWindowFlags_NoInputs)) {
                    if (state.fonts.mono != nullptr) {
                        ImGui::PushFont(state.fonts.mono);
                    }
                    ImGui::TextUnformatted(hud_line1);
                    ImGui::TextDisabled("%s", hud_line2);

                    if (const auto* act_layer = state.edit_layers.active_layer()) {
                        ImGui::TextColored(
                            colors.accent_hover,
                            "Слой: %s (%zu бл.%s)",
                            act_layer->name.c_str(),
                            act_layer->delta_count(),
                            act_layer->locked ? ", ЗАБЛОК." : (act_layer->visible ? "" : ", СКРЫТ"));
                    }

                    if (!hud_hover_line.empty()) {
                        ImGui::TextColored(colors.accent, "%s", hud_hover_line.c_str());
                    }
                    if (state.dragging_selection_face >= 0 || state.hovered_selection_face >= 0) {
                        const int f = (state.dragging_selection_face >= 0)
                            ? state.dragging_selection_face
                            : state.hovered_selection_face;
                        ImGui::TextColored(
                            colors.status_ok,
                            "%s — тяните ЛКМ для изменения размера области",
                            selection_face_label(f));
                    }
                    if (state.fonts.mono != nullptr) {
                        ImGui::PopFont();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
                } // if (state.viewport_show_hud)

                // Интерактивная миникарта в правом нижнем углу (клик телепортирует камеру по XZ, M — скрыть)
                if (show_minimap) {
                    const double bpp = static_cast<double>(std::max(1, state.map_2d_meta.blocks_per_pixel));
                    const double mx0 = static_cast<double>(state.map_2d_meta.origin_block_x());
                    const double mz0 = static_cast<double>(state.map_2d_meta.origin_block_z());
                    const double mw = static_cast<double>(state.map_2d_meta.width) * bpp;
                    const double mh = static_cast<double>(state.map_2d_meta.height) * bpp;
                    const double view_span = 256.0;
                    const double half_span = view_span * 0.5;
                    const glm::dvec3 ref_pt = state.camera.reference_origin();
                    const double vx0 = ref_pt.x - half_span;
                    const double vz0 = ref_pt.z - half_span;
                    const double vx1 = ref_pt.x + half_span;
                    const double vz1 = ref_pt.z + half_span;

                    dl->AddRectFilled(ImVec2(mini_p0.x - 2.0f, mini_p0.y - 2.0f),
                                      ImVec2(mini_p1.x + 2.0f, mini_p1.y + 2.0f),
                                      IM_COL32(16, 18, 22, 232), 4.0f);
                    dl->PushClipRect(mini_p0, mini_p1, true);
                    const double dx0 = std::max(vx0, mx0);
                    const double dz0 = std::max(vz0, mz0);
                    const double dx1 = std::min(vx1, mx0 + mw);
                    const double dz1 = std::min(vz1, mz0 + mh);
                    auto mm_w2s = [&](double wx, double wz) -> ImVec2 {
                        return ImVec2(
                            mini_p0.x + static_cast<float>((wx - vx0) / view_span) * kMiniSz,
                            mini_p0.y + static_cast<float>((wz - vz0) / view_span) * kMiniSz);
                    };
                    if (dx1 > dx0 && dz1 > dz0 && mw > 0.0 && mh > 0.0) {
                        const ImVec2 u0(static_cast<float>((dx0 - mx0) / mw), static_cast<float>((dz0 - mz0) / mh));
                        const ImVec2 u1(static_cast<float>((dx1 - mx0) / mw), static_cast<float>((dz1 - mz0) / mh));
                        ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
                        if (pio.DrawCallback_SetSamplerNearest != nullptr) {
                            dl->AddCallback(pio.DrawCallback_SetSamplerNearest, nullptr);
                        }
                        dl->AddImage(
                            static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(renderer.map_2d_texture())),
                            mm_w2s(dx0, dz0), mm_w2s(dx1, dz1), u0, u1);
                        if (pio.DrawCallback_SetSamplerLinear != nullptr) {
                            dl->AddCallback(pio.DrawCallback_SetSamplerLinear, nullptr);
                        }
                    }
                    // Выделенная область на миникарте
                    const auto [slo, shi] = state.normalized_selection();
                    dl->AddRect(mm_w2s(static_cast<double>(slo.x), static_cast<double>(slo.z)),
                                mm_w2s(static_cast<double>(shi.x + 1), static_cast<double>(shi.z + 1)),
                                ImGui::ColorConvertFloat4ToU32(colors.accent), 0.0f, 0, 1.4f);
                    // Маркер камеры + стрелка направления взгляда
                    const ImVec2 cc(mini_p0.x + kMiniSz * 0.5f, mini_p0.y + kMiniSz * 0.5f);
                    const glm::dvec3 fwd = state.camera.horizontal_forward();
                    const ImVec2 tip(cc.x + static_cast<float>(fwd.x) * 10.0f, cc.y + static_cast<float>(fwd.z) * 10.0f);
                    dl->AddLine(cc, tip, IM_COL32(255, 220, 90, 255), 2.0f);
                    dl->AddCircleFilled(cc, 3.5f, IM_COL32(255, 255, 255, 255));
                    dl->PopClipRect();
                    dl->AddRect(ImVec2(mini_p0.x - 1.0f, mini_p0.y - 1.0f),
                                ImVec2(mini_p1.x + 1.0f, mini_p1.y + 1.0f),
                                ImGui::ColorConvertFloat4ToU32(colors.border), 4.0f, 0, 1.0f);
                    dl->AddText(ImVec2(mini_p0.x + 5.0f, mini_p0.y + 3.0f), IM_COL32(255, 255, 255, 190), "Карта (M)");

                    if (canvas_hovered && !any_popup_open && over_minimap && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        const double tx = vx0 + (static_cast<double>(io.MousePos.x - mini_p0.x) / kMiniSz) * view_span;
                        const double tz = vz0 + (static_cast<double>(io.MousePos.y - mini_p0.y) / kMiniSz) * view_span;
                        state.camera.translate_world(glm::dvec3(tx - ref_pt.x, 0.0, tz - ref_pt.z));
                        state.camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
                        state.map_2d_view.center_x = tx;
                        state.map_2d_view.center_z = tz;
                        state.camera_interaction_active = true;
                    } else if (canvas_hovered && !any_popup_open && over_minimap) {
                        ImGui::SetTooltip("Клик — перенести камеру (M — скрыть)");
                    }
                }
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

            // 3c. Интерактивная командная палитра во вьюпорте (живые подсказки, Tab-дополнение и выбор игроков!)
            if (state.show_command_bar && canvas_size.x > 280.0f && canvas_size.y > 200.0f) {
                struct CmdHint {
                    const char* prefix;
                    const char* usage;
                    const char* desc;
                };
                static constexpr CmdHint kCmdHints[] = {
                    {"/tp ",      "/tp <x> <y> <z> | /tp <x> <z>", "Телепорт камеры к координатам"},
                    {"/tp spawn", "/tp spawn",                     "Перейти к точке спавна мира"},
                    {"/gm fly",   "/gm fly",                       "Режим свободного полёта камеры"},
                    {"/gm walk",  "/gm walk",                      "Режим ходьбы с физикой и гравитацией"},
                    {"/border ",  "/border <размер>",              "Задать размер границы мира (World Border)"},
                    {"/load",     "/load",                         "Прогрузить 3D вокруг текущей камеры"},
                    {"/help",     "/help",                         "Показать список всех доступных команд"},
                };

                const std::string cur_in = state.command_bar_input;
                const bool show_tp_targets =
                    cur_in.starts_with("/tp") || cur_in == "/" || cur_in.empty();

                std::vector<const CmdHint*> matched_hints;
                for (const auto& h : kCmdHints) {
                    if (cur_in.empty() || cur_in == "/" ||
                        std::string_view(h.usage).find(cur_in) != std::string_view::npos ||
                        std::string_view(h.prefix).starts_with(cur_in)) {
                        matched_hints.push_back(&h);
                    }
                }

                const float cmd_w = std::min(680.0f, canvas_size.x - 24.0f);
                const float line_h = ImGui::GetTextLineHeightWithSpacing();
                const float frame_h = ImGui::GetFrameHeight();
                const float pad_y = 10.0f;
                const float hist_h = state.command_bar_output.empty()
                    ? 0.0f
                    : (static_cast<float>(std::min<std::size_t>(state.command_bar_output.size(), 4ULL)) * line_h + 6.0f);
                const float sugg_h = matched_hints.empty()
                    ? 0.0f
                    : (static_cast<float>(std::min<std::size_t>(matched_hints.size(), 5ULL)) * (line_h + 2.0f) + 6.0f);
                const float targets_h = show_tp_targets ? (frame_h + 8.0f) : 0.0f;
                const float cmd_h = std::min(340.0f, pad_y * 2.0f + hist_h + sugg_h + targets_h + frame_h + 18.0f);

                ImGui::SetCursorScreenPos(ImVec2(canvas_pos.x + 12.0f, canvas_end.y - cmd_h - 42.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.96f));
                ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, pad_y));
                if (ImGui::BeginChild(
                        "##ViewportCommandBar",
                        ImVec2(cmd_w, cmd_h),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                    // 1. Журнал последних ответов консоли (если есть)
                    if (hist_h > 0.0f) {
                        if (ImGui::BeginChild("##CmdHistoryScroll", ImVec2(0.0f, hist_h), ImGuiChildFlags_None)) {
                            for (const auto& line : state.command_bar_output) {
                                ImGui::TextColored(colors.text_muted, "%s", line.c_str());
                            }
                            ImGui::SetScrollHereY(1.0f);
                        }
                        ImGui::EndChild();
                        ImGui::Separator();
                    }

                    // 2. Интерактивный выбор целей / игроков мира (1 клик для телепорта!)
                    if (show_tp_targets) {
                        ImGui::TextDisabled("Быстрый ТП:");
                        ImGui::SameLine(0.0f, 6.0f);
                        if (state.world_spawn.has_value()) {
                            if (ImGui::SmallButton("Спавн##CmdTpSpawn")) {
                                state.execute_console_command("/tp spawn");
                            }
                            ImGui::SameLine(0.0f, 4.0f);
                        }
                        if (ImGui::SmallButton("Выделение##CmdTpSel")) {
                            const auto [slo, shi] = state.normalized_selection();
                            state.execute_console_command(
                                "/tp " + std::to_string((slo.x + shi.x) / 2) + " " +
                                std::to_string(shi.y + 4) + " " + std::to_string((slo.z + shi.z) / 2));
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("0, 0##CmdTpOrigin")) {
                            state.execute_console_command("/tp 0 0");
                        }
                        for (std::size_t pi = 0; pi < state.world_players.size() && pi < 5; ++pi) {
                            const auto& pl = state.world_players[pi];
                            ImGui::SameLine(0.0f, 4.0f);
                            const std::string pbtn = pl.display_name() + "##CmdTpPl_" + std::to_string(pi);
                            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
                            if (ImGui::SmallButton(pbtn.c_str())) {
                                state.teleport_to_player(pi);
                            }
                            ImGui::PopStyleColor();
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("Телепорт к игроку %s (%.0f, %.0f, %.0f)",
                                                  pl.display_name().c_str(), pl.x, pl.y, pl.z);
                            }
                        }
                    }

                    // 3. Кликабельные подсказки команд (Tab дополняет первую!)
                    if (sugg_h > 0.0f) {
                        if (ImGui::BeginChild("##CmdSuggestionsList", ImVec2(0.0f, sugg_h), ImGuiChildFlags_Borders)) {
                            const std::size_t lim = std::min<std::size_t>(matched_hints.size(), 5ULL);
                            for (std::size_t si = 0; si < lim; ++si) {
                                const auto* h = matched_hints[si];
                                ImGui::PushID(static_cast<int>(si));
                                if (ImGui::Selectable(h->usage, si == 0, ImGuiSelectableFlags_None, ImVec2(240.0f, 0.0f))) {
                                    state.command_bar_input = h->prefix;
                                    state.focus_command_bar_input = true;
                                    if (std::string_view(h->prefix).back() != ' ') {
                                        state.execute_console_command(state.command_bar_input);
                                        state.command_bar_input = "/";
                                    }
                                }
                                ImGui::SameLine(250.0f);
                                ImGui::TextDisabled("%s", h->desc);
                                ImGui::PopID();
                            }
                        }
                        ImGui::EndChild();
                    }

                    // 4. Поле ввода команды + Tab-автодополнение через ImGui CallbackCompletion
                    char cmd_buf[256];
                    std::snprintf(cmd_buf, sizeof(cmd_buf), "%s", state.command_bar_input.c_str());
                    if (state.focus_command_bar_input) {
                        ImGui::SetKeyboardFocusHere();
                        state.focus_command_bar_input = false;
                    }
                    const char* tab_completion_prefix = matched_hints.empty() ? nullptr : matched_hints.front()->prefix;
                    auto cmd_tab_cb = [](ImGuiInputTextCallbackData* data) -> int {
                        if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {
                            const char* pref = static_cast<const char*>(data->UserData);
                            if (pref != nullptr) {
                                data->DeleteChars(0, data->BufTextLen);
                                data->InsertChars(0, pref);
                            }
                        }
                        return 0;
                    };
                    ImGui::SetNextItemWidth(-96.0f);
                    const bool enter_pressed = ImGui::InputText(
                        "##CmdInput",
                        cmd_buf,
                        sizeof(cmd_buf),
                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion,
                        cmd_tab_cb,
                        const_cast<char*>(tab_completion_prefix));
                    if (enter_pressed) {
                        state.command_bar_input = cmd_buf;
                        state.execute_console_command(state.command_bar_input);
                        state.command_bar_input = "/";
                        state.focus_command_bar_input = true;
                    } else {
                        state.command_bar_input = cmd_buf;
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::Button("Выполнить##RunCmd", ImVec2(66.0f, 0.0f))) {
                        state.execute_console_command(state.command_bar_input);
                        state.command_bar_input = "/";
                        state.focus_command_bar_input = true;
                    }
                    ImGui::SameLine(0.0f, 3.0f);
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
                    const auto& hkb = state.settings.keys;
                    const char* k_focus = key_display_name(hkb.focus_selection);
                    const char* k_mode  = key_display_name(hkb.cycle_viewport_mode);
                    const char* k_eye   = key_display_name(hkb.tool_eyedropper);
                    const char* k_del   = key_display_name(hkb.delete_selection);
                    const char* k_walk  = key_display_name(hkb.toggle_walk_physics);
                    const char* k_bsm   = key_display_name(hkb.brush_smaller);
                    const char* k_blg   = key_display_name(hkb.brush_larger);
                    int k_up_code = hkb.fly_up;
                    int k_dn_code = hkb.fly_down;
                    if (state.settings.swap_qe_vertical &&
                        k_up_code == static_cast<int>(ImGuiKey_E) &&
                        k_dn_code == static_cast<int>(ImGuiKey_Q)) {
                        k_up_code = static_cast<int>(ImGuiKey_Q);
                        k_dn_code = static_cast<int>(ImGuiKey_E);
                    }
                    const char* k_up = key_display_name(k_up_code);
                    const char* k_dn = key_display_name(k_dn_code);

                    if (state.viewport_mode == ViewportMode::Map2D) {
                        ImGui::TextDisabled(
                            "ЛКМ: выделить область (+Shift: по чанкам) | ПКМ/СКМ: панорама | Колесо: зум к курсору | %s: фокус | %s: режим | %s",
                            k_focus,
                            k_mode,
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
                            "ЛКМ: кисть (+Shift: стереть) | %s / %s: радиус (%d) | %s / Shift+СКМ: пипетка | ПКМ: камера | %s: режим | %s (%ux%u)",
                            k_bsm,
                            k_blg,
                            state.brush_radius,
                            k_eye,
                            k_mode,
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else if (state.viewport_mode == ViewportMode::TopDownOrtho3D ||
                               state.viewport_mode == ViewportMode::IsometricIndev) {
                        ImGui::TextDisabled(
                            "ЛКМ: курсор | Alt+ЛКМ: блок | %s/X: сломать | %s: пипетка | ПКМ/СКМ: панорама | Q/E: 90° | %s: режим | %s (%ux%u)",
                            k_del,
                            k_eye,
                            k_mode,
                            state.active_gpu_driver.c_str(),
                            renderer.target_width(),
                            renderer.target_height());
                    } else {
                        ImGui::TextDisabled(
                            "WASD + %s(вверх)/%s(вниз) + Shift(x%.1f) | %s: ходьба | %s: фокус | Alt+ЛКМ: блок | Ctrl+,: настройки | %s (%ux%u)",
                            k_up,
                            k_dn,
                            state.settings.camera_sprint_multiplier,
                            k_walk,
                            k_focus,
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
