// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/render/camera.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace mmep::render {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

double wrap_angle_deg(double deg) noexcept {
    double wrapped = std::fmod(deg, 360.0);
    if (wrapped > 180.0) {
        wrapped -= 360.0;
    } else if (wrapped <= -180.0) {
        wrapped += 360.0;
    }
    return wrapped;
}

} // namespace

std::string_view camera_mode_label(CameraMode mode) noexcept {
    switch (mode) {
        case CameraMode::Perspective:    return "Перспектива";
        case CameraMode::IsometricOrtho: return "2.5D Indev";
        case CameraMode::TopDownOrtho:   return "Орто Сверху";
    }
    return "Перспектива";
}

void Camera::set_mode(CameraMode new_mode) noexcept {
    if (mode_ == new_mode) {
        return;
    }

    const bool was_persp = (mode_ == CameraMode::Perspective);
    auto sync_iso_target_from_eye = [&]() {
        const glm::dvec3 fwd = forward();
        const glm::dvec3 to_existing = iso_target_ - eye_;
        const double existing_dist = glm::length(to_existing);
        // Если камера по-прежнему смотрит на текущий iso_target_ (например после focus_box), сохраняем его точно
        if (existing_dist > 0.5 && existing_dist < 1024.0 &&
            glm::dot(to_existing / existing_dist, fwd) > 0.995 &&
            iso_target_.y >= -64.0 && iso_target_.y <= 320.0) {
            return;
        }
        // Пересекаем луч взгляда с рабочей плоскостью рельефа (не даём iso_target_ зависать на Y=1300+,
        // иначе в 2.5D-изометрии координаты X/Z разъезжаются на +1280 блоков от видимого центра карты!)
        const double ground_y = std::clamp(iso_target_.y, -32.0, 160.0);
        if (fwd.y < -0.05 && eye_.y > ground_y + 1.0) {
            const double t = std::clamp((ground_y - eye_.y) / fwd.y, 4.0, 8192.0);
            iso_target_ = eye_ + fwd * t;
            iso_target_.y = ground_y;
            return;
        }
        iso_target_ = eye_ + fwd * std::clamp(ortho_height_ * 0.75, 4.0, 128.0);
        iso_target_.y = std::clamp(iso_target_.y, -64.0, 320.0);
    };

    if (new_mode == CameraMode::IsometricOrtho) {
        if (was_persp) {
            sync_iso_target_from_eye();
        }
        mode_ = CameraMode::IsometricOrtho;
        snap_to_indev_isometric();
    } else if (new_mode == CameraMode::TopDownOrtho) {
        if (was_persp) {
            sync_iso_target_from_eye();
        }
        mode_ = CameraMode::TopDownOrtho;
    } else {
        // Возвращаемся в перспективу на комфортной дистанции от iso_target_ по 3D-углам yaw/pitch
        mode_ = CameraMode::Perspective;
        const double dist = std::clamp(ortho_height_ * 0.90, 8.0, 1024.0);
        eye_ = iso_target_ - forward() * dist;
    }
}

void Camera::toggle_mode() noexcept {
    switch (mode_) {
        case CameraMode::Perspective:
            set_mode(CameraMode::TopDownOrtho);
            break;
        case CameraMode::TopDownOrtho:
            set_mode(CameraMode::IsometricOrtho);
            break;
        case CameraMode::IsometricOrtho:
            set_mode(CameraMode::Perspective);
            break;
    }
}

glm::dvec3 Camera::reference_origin() const noexcept {
    return (mode_ == CameraMode::Perspective) ? eye_ : iso_target_;
}

glm::dvec3 Camera::position() const noexcept {
    if (mode_ == CameraMode::Perspective) {
        return eye_;
    }
    return iso_target_ - forward() * std::clamp(ortho_height_ * 1.5, 32.0, 16384.0);
}

void Camera::set_yaw_pitch_deg(double yaw, double pitch) noexcept {
    if (std::isfinite(yaw)) {
        yaw_deg_ = wrap_angle_deg(yaw);
    }
    if (std::isfinite(pitch)) {
        pitch_deg_ = std::clamp(pitch, -89.0, 89.0);
    }
}

void Camera::set_fov_y_deg(float deg) noexcept {
    if (std::isfinite(deg)) {
        fov_y_deg_ = std::clamp(deg, 30.0f, 150.0f);
    }
}

void Camera::set_ortho_height(double blocks_tall) noexcept {
    if (std::isfinite(blocks_tall)) {
        ortho_height_ = std::clamp(blocks_tall, 2.0, 16384.0);
    }
}

void Camera::set_top_down_yaw_deg(double deg) noexcept {
    if (std::isfinite(deg)) {
        top_down_yaw_deg_ = wrap_angle_deg(deg);
    }
}

void Camera::translate_world(const glm::dvec3& delta) noexcept {
    if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z)) {
        return;
    }
    if (mode_ == CameraMode::Perspective) {
        eye_ += delta;
    } else {
        iso_target_ += delta;
    }
}

glm::dvec3 Camera::forward() const noexcept {
    if (mode_ == CameraMode::TopDownOrtho) {
        return glm::dvec3(0.0, -1.0, 0.0);
    }
    const double yaw = yaw_deg_ * kDegToRad;
    const double pitch = pitch_deg_ * kDegToRad;
    const double cp = std::cos(pitch);
    return glm::normalize(glm::dvec3(
        cp * std::cos(yaw),
        std::sin(pitch),
        cp * std::sin(yaw)));
}

glm::dvec3 Camera::right() const noexcept {
    if (mode_ == CameraMode::TopDownOrtho) {
        const double a = top_down_yaw_deg_ * kDegToRad;
        return glm::dvec3(std::cos(a), 0.0, std::sin(a));
    }
    const glm::dvec3 fwd = forward();
    const glm::dvec3 world_up(0.0, 1.0, 0.0);
    const glm::dvec3 r = glm::cross(fwd, world_up);
    const double len = glm::length(r);
    if (len < 1e-6) {
        return glm::dvec3(1.0, 0.0, 0.0);
    }
    return r / len;
}

glm::dvec3 Camera::up() const noexcept {
    if (mode_ == CameraMode::TopDownOrtho) {
        const double a = top_down_yaw_deg_ * kDegToRad;
        return glm::dvec3(std::sin(a), 0.0, -std::cos(a));
    }
    return glm::normalize(glm::cross(right(), forward()));
}

glm::dvec3 Camera::horizontal_forward() const noexcept {
    if (mode_ == CameraMode::TopDownOrtho) {
        return up();
    }
    const double yaw = yaw_deg_ * kDegToRad;
    return glm::normalize(glm::dvec3(std::cos(yaw), 0.0, std::sin(yaw)));
}

void Camera::look_delta(double dx_deg, double dy_deg) noexcept {
    if (!std::isfinite(dx_deg) || !std::isfinite(dy_deg)) {
        return;
    }
    if (mode_ == CameraMode::TopDownOrtho) {
        top_down_yaw_deg_ = wrap_angle_deg(top_down_yaw_deg_ + dx_deg);
        return;
    }
    yaw_deg_ = wrap_angle_deg(yaw_deg_ + dx_deg);
    pitch_deg_ = std::clamp(pitch_deg_ + dy_deg, -89.0, 89.0);
}

void Camera::move_local(double forward_delta, double right_delta, double up_delta) noexcept {
    if (!std::isfinite(forward_delta) || !std::isfinite(right_delta) || !std::isfinite(up_delta)) {
        return;
    }
    if (mode_ == CameraMode::Perspective) {
        const glm::dvec3 delta =
            forward() * forward_delta +
            right() * right_delta +
            glm::dvec3(0.0, up_delta, 0.0);
        eye_ += delta;
    } else {
        // В орто-режимах WASD перемещает точку фокуса по горизонтальной плоскости мира
        const glm::dvec3 delta =
            horizontal_forward() * forward_delta +
            right() * right_delta +
            glm::dvec3(0.0, up_delta, 0.0);
        iso_target_ += delta;
    }
}

void Camera::pan_screen(double dx_pixels, double dy_pixels, float viewport_height_px) noexcept {
    if (!std::isfinite(dx_pixels) || !std::isfinite(dy_pixels) || !std::isfinite(viewport_height_px)) {
        return;
    }
    const double vh = std::max(1.0, static_cast<double>(viewport_height_px));
    const double world_per_pixel =
        is_ortho()
            ? (ortho_height_ / vh)
            : (0.04 * std::max(1.0, ortho_height_ / 32.0));

    if (mode_ == CameraMode::IsometricOrtho) {
        // В 2.5D-изометрии панорамируем строго по горизонтальной плоскости карты,
        // чтобы iso_target_.y не улетал в небо (Y=600+) и прогрузка всегда шла по центру экрана!
        const double sin_pitch = std::max(0.25, std::abs(std::sin(pitch_deg_ * kDegToRad)));
        const glm::dvec3 shift =
            right() * (-dx_pixels * world_per_pixel) +
            horizontal_forward() * (dy_pixels * world_per_pixel / sin_pitch);
        iso_target_ += shift;
        return;
    }

    const glm::dvec3 shift =
        right() * (-dx_pixels * world_per_pixel) +
        up() * (dy_pixels * world_per_pixel);

    if (is_ortho()) {
        iso_target_ += shift;
    } else {
        eye_ += shift;
    }
}

void Camera::zoom_ortho(double wheel_steps) noexcept {
    if (!std::isfinite(wheel_steps)) {
        return;
    }
    if (is_ortho()) {
        const double factor = std::pow(0.86, wheel_steps);
        set_ortho_height(ortho_height_ * factor);
    } else {
        eye_ += forward() * (wheel_steps * 4.0);
    }
}

void Camera::rotate_iso_90(int quarter_turns) noexcept {
    if (mode_ == CameraMode::TopDownOrtho) {
        const double snapped = std::round(top_down_yaw_deg_ / 90.0) * 90.0;
        top_down_yaw_deg_ = wrap_angle_deg(snapped + static_cast<double>(quarter_turns) * 90.0);
        return;
    }
    // Выравниваем к ближайшему 45 + 90*k и поворачиваем на quarter_turns * 90 deg
    const double shifted = std::round((yaw_deg_ - 45.0) / 90.0) * 90.0 + 45.0;
    yaw_deg_ = wrap_angle_deg(shifted + static_cast<double>(quarter_turns) * 90.0);
    if (mode_ == CameraMode::IsometricOrtho) {
        pitch_deg_ = kTrueIsometricPitchDeg;
    }
}

void Camera::snap_to_indev_isometric() noexcept {
    // Классический 45-градусный диагональный ракурс + истинный наклон -35.264 deg
    const double snapped_yaw = std::round((yaw_deg_ - 45.0) / 90.0) * 90.0 + 45.0;
    yaw_deg_ = wrap_angle_deg(snapped_yaw);
    pitch_deg_ = kTrueIsometricPitchDeg;
}

void Camera::focus_box(world::BlockPos min_pos, world::BlockPos max_pos) noexcept {
    const double lo_x = static_cast<double>(std::min(min_pos.x, max_pos.x));
    const double lo_y = static_cast<double>(std::min(min_pos.y, max_pos.y));
    const double lo_z = static_cast<double>(std::min(min_pos.z, max_pos.z));
    const double hi_x = static_cast<double>(std::max(min_pos.x, max_pos.x) + 1);
    const double hi_y = static_cast<double>(std::max(min_pos.y, max_pos.y) + 1);
    const double hi_z = static_cast<double>(std::max(min_pos.z, max_pos.z) + 1);

    const glm::dvec3 center(
        (lo_x + hi_x) * 0.5,
        (lo_y + hi_y) * 0.5,
        (lo_z + hi_z) * 0.5);
    const glm::dvec3 extent(hi_x - lo_x, hi_y - lo_y, hi_z - lo_z);
    const double radius = std::max(4.0, glm::length(extent) * 0.5);

    iso_target_ = center;
    if (mode_ == CameraMode::TopDownOrtho) {
        const double max_xz = std::max({8.0, extent.x, extent.z});
        set_ortho_height(max_xz * 1.35);
    } else {
        set_ortho_height(radius * 2.2);
    }

    // Позицию eye_ всегда вычисляем по 3D-углам yaw/pitch, чтобы перспектива смотрела точно на center
    const double yaw = yaw_deg_ * kDegToRad;
    const double pitch = pitch_deg_ * kDegToRad;
    const double cp = std::cos(pitch);
    const glm::dvec3 persp_fwd = glm::normalize(glm::dvec3(
        cp * std::cos(yaw),
        std::sin(pitch),
        cp * std::sin(yaw)));
    eye_ = center - persp_fwd * (radius * 2.1);
}

void Camera::fit_box_ortho(
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    float aspect,
    double margin) noexcept {
    const double safe_aspect = std::max(0.05, static_cast<double>(aspect));
    const double safe_margin = std::clamp(margin, 1.0, 2.0);

    const double lo_x = static_cast<double>(std::min(min_pos.x, max_pos.x));
    const double lo_y = static_cast<double>(std::min(min_pos.y, max_pos.y));
    const double lo_z = static_cast<double>(std::min(min_pos.z, max_pos.z));
    const double hi_x = static_cast<double>(std::max(min_pos.x, max_pos.x) + 1);
    const double hi_y = static_cast<double>(std::max(min_pos.y, max_pos.y) + 1);
    const double hi_z = static_cast<double>(std::max(min_pos.z, max_pos.z) + 1);

    const glm::dvec3 center(
        (lo_x + hi_x) * 0.5,
        (lo_y + hi_y) * 0.5,
        (lo_z + hi_z) * 0.5);
    const glm::dvec3 half_ext(
        (hi_x - lo_x) * 0.5,
        (hi_y - lo_y) * 0.5,
        (hi_z - lo_z) * 0.5);

    const glm::dvec3 r = right();
    const glm::dvec3 u = up();

    // Максимальная проекция полуразмеров AABB на оси экрана (экзактная огибающая всех 8 углов)
    const double proj_half_x =
        std::fabs(r.x) * half_ext.x + std::fabs(r.y) * half_ext.y + std::fabs(r.z) * half_ext.z;
    const double proj_half_y =
        std::fabs(u.x) * half_ext.x + std::fabs(u.y) * half_ext.y + std::fabs(u.z) * half_ext.z;

    const double req_h_from_y = 2.0 * proj_half_y;
    const double req_h_from_x = (2.0 * proj_half_x) / safe_aspect;

    iso_target_ = center;
    set_ortho_height(std::max(req_h_from_y, req_h_from_x) * safe_margin);
}

glm::mat4 Camera::view_relative() const noexcept {
    const glm::vec3 fwd = glm::vec3(forward());
    const glm::vec3 cam_up = glm::vec3(up());
    return glm::lookAtRH(glm::vec3(0.0f), fwd, cam_up);
}

glm::mat4 Camera::projection(float aspect) const noexcept {
    const float safe_aspect = (std::isfinite(aspect) && aspect > 0.05f) ? aspect : 1.0f;
    glm::mat4 p(0.0f);

    if (mode_ == CameraMode::Perspective) {
        // Бесконечная Reverse-Z перспектива (Y-up NDC, z_ndc = near / d in [1..0])
        const float f = 1.0f / std::tan(fov_y_deg_ * static_cast<float>(kDegToRad) * 0.5f);
        p[0][0] = f / safe_aspect;
        p[1][1] = f;
        p[2][3] = -1.0f;
        p[3][2] = near_plane_;
    } else {
        // Ортографическая Reverse-Z проекция: z_view in [-H, +H] -> z_ndc in [0.0, 1.0]
        const float half_h = static_cast<float>(ortho_height_ * 0.5);
        const float half_w = half_h * safe_aspect;
        const float half_d = static_cast<float>(std::max({ortho_half_depth_, ortho_height_ * 4.0, 16384.0}));
        p[0][0] = 1.0f / half_w;
        p[1][1] = 1.0f / half_h;
        p[2][2] = 0.5f / half_d;
        p[3][2] = 0.5f;
        p[3][3] = 1.0f;
    }

    return p;
}

glm::mat4 Camera::view_projection_relative(float aspect) const noexcept {
    return projection(aspect) * view_relative();
}

Ray64 Camera::screen_ray(float ndc_x, float ndc_y, float aspect) const noexcept {
    const float safe_aspect = (std::isfinite(aspect) && aspect > 0.05f) ? aspect : 1.0f;
    const double safe_nx = std::isfinite(ndc_x) ? static_cast<double>(ndc_x) : 0.0;
    const double safe_ny = std::isfinite(ndc_y) ? static_cast<double>(ndc_y) : 0.0;
    const glm::dvec3 fwd = forward();
    const glm::dvec3 r = right();
    const glm::dvec3 u = up();

    if (mode_ == CameraMode::Perspective) {
        const double tan_half_fov = std::tan(static_cast<double>(fov_y_deg_) * kDegToRad * 0.5);
        const glm::dvec3 dir = glm::normalize(
            fwd +
            r * (safe_nx * tan_half_fov * static_cast<double>(safe_aspect)) +
            u * (safe_ny * tan_half_fov));
        return Ray64{eye_, dir};
    }

    const double half_h = ortho_height_ * 0.5;
    const double half_w = half_h * static_cast<double>(safe_aspect);
    const double eff_half_d = std::max({ortho_half_depth_, ortho_height_ * 4.0, 16384.0});
    const glm::dvec3 origin =
        iso_target_ +
        r * (safe_nx * half_w) +
        u * (safe_ny * half_h) -
        fwd * eff_half_d;
    return Ray64{origin, fwd};
}

} // namespace mmep::render
