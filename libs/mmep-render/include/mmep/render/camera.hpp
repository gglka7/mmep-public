// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/world/coords.hpp"

#include <glm/glm.hpp>

#include <cmath>
#include <string_view>

namespace mmep::render {

enum class CameraMode {
    Perspective    = 0, // Свободная 3D-перспектива (бесконечный Reverse-Z)
    IsometricOrtho = 1, // Ортографическая изометрия в стиле ранних Indev-рендеров
    TopDownOrtho   = 2, // Строго вертикальная ортографическая 3D-проекция сверху
};

[[nodiscard]] std::string_view camera_mode_label(CameraMode mode) noexcept;

struct Ray64 {
    glm::dvec3 origin{0.0, 0.0, 0.0};
    glm::dvec3 direction{0.0, 0.0, -1.0};
};

// 64-битная camera-relative камера.
// Все мировые позиции хранятся в double; на GPU уходят только малые смещения (origin - reference_origin).
class Camera {
public:
    // Классический истинный изометрический наклон: -atan(1 / sqrt(2)) ~= -35.2643897 deg
    static constexpr double kTrueIsometricPitchDeg = -35.264389682754654;

    Camera() = default;

    [[nodiscard]] CameraMode mode() const noexcept { return mode_; }
    [[nodiscard]] bool is_ortho() const noexcept { return mode_ != CameraMode::Perspective; }
    void set_mode(CameraMode new_mode) noexcept;
    void toggle_mode() noexcept;

    // Точка опоры для camera-relative вычислений (eye в перспективе, target в орто-режимах)
    [[nodiscard]] glm::dvec3 reference_origin() const noexcept;
    [[nodiscard]] glm::dvec3 position() const noexcept;
    [[nodiscard]] glm::dvec3 iso_target() const noexcept { return iso_target_; }

    [[nodiscard]] double yaw_deg() const noexcept { return yaw_deg_; }
    [[nodiscard]] double pitch_deg() const noexcept { return pitch_deg_; }
    [[nodiscard]] double top_down_yaw_deg() const noexcept { return top_down_yaw_deg_; }
    [[nodiscard]] float fov_y_deg() const noexcept { return fov_y_deg_; }
    [[nodiscard]] float near_plane() const noexcept { return near_plane_; }
    [[nodiscard]] double ortho_height() const noexcept { return ortho_height_; }

    void set_fov_y_deg(float deg) noexcept;
    void set_ortho_height(double blocks_tall) noexcept;
    void set_top_down_yaw_deg(double deg) noexcept;
    void set_position(const glm::dvec3& world_eye) noexcept {
        if (std::isfinite(world_eye.x) && std::isfinite(world_eye.y) && std::isfinite(world_eye.z)) {
            eye_ = world_eye;
        }
    }
    void set_iso_target(const glm::dvec3& target) noexcept {
        if (std::isfinite(target.x) && std::isfinite(target.y) && std::isfinite(target.z)) {
            iso_target_ = target;
        }
    }
    void set_yaw_pitch_deg(double yaw, double pitch) noexcept;
    void set_mode_raw(CameraMode new_mode) noexcept { mode_ = new_mode; }
    void translate_world(const glm::dvec3& delta) noexcept;

    [[nodiscard]] glm::dvec3 forward() const noexcept;
    [[nodiscard]] glm::dvec3 right() const noexcept;
    [[nodiscard]] glm::dvec3 up() const noexcept;
    [[nodiscard]] glm::dvec3 horizontal_forward() const noexcept;

    // Управление камерой
    void look_delta(double dx_deg, double dy_deg) noexcept;
    void move_local(double forward_delta, double right_delta, double up_delta) noexcept;
    void pan_screen(double dx_pixels, double dy_pixels, float viewport_height_px) noexcept;
    void zoom_ortho(double wheel_steps) noexcept;
    void rotate_iso_90(int quarter_turns) noexcept;
    void snap_to_indev_isometric() noexcept;

    // Наводит камеру на мировой бокс [min_pos..max_pos] с удобным обзором
    void focus_box(world::BlockPos min_pos, world::BlockPos max_pos) noexcept;
    // Точно вписывает все 8 углов мирового бокса в кадр орто-проекции (Indev / TopDown) с заданным aspect и отступом
    void fit_box_ortho(
        world::BlockPos min_pos,
        world::BlockPos max_pos,
        float aspect,
        double margin = 1.08) noexcept;

    // Матрицы для SDL_GPU (Y-up NDC, Reverse-Z depth [1.0 near .. 0.0 far])
    [[nodiscard]] glm::mat4 view_relative() const noexcept;
    [[nodiscard]] glm::mat4 projection(float aspect) const noexcept;
    [[nodiscard]] glm::mat4 view_projection_relative(float aspect) const noexcept;

    // Генерирует 64-битный луч в мировых координатах из NDC [-1..1] (для DDA raycast)
    [[nodiscard]] Ray64 screen_ray(float ndc_x, float ndc_y, float aspect) const noexcept;

private:
    CameraMode mode_ = CameraMode::Perspective;

    // Перспективная позиция
    glm::dvec3 eye_{24.0, 96.0, 24.0};

    // Центр обзора и масштаб для ортографических режимов (IsometricOrtho / TopDownOrtho)
    glm::dvec3 iso_target_{0.0, 72.0, 0.0};
    double ortho_height_ = 48.0; // Видимая высота области в блоках
    double ortho_half_depth_ = 4096.0;

    // Углы Эйлера (градусы): yaw вокруг +Y, pitch [-89..+89]
    double yaw_deg_ = -135.0;
    double pitch_deg_ = kTrueIsometricPitchDeg;
    // Поворот вида сверху вокруг оси Y (0 deg -> Север -Z вверх, Восток +X вправо)
    double top_down_yaw_deg_ = 0.0;

    float fov_y_deg_ = 65.0f;
    float near_plane_ = 0.1f;
};

} // namespace mmep::render
