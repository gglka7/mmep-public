// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/render/voxel_raycast.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace mmep::render {
namespace {

bool is_pure_fluid_id(std::string_view id) noexcept {
    return id == "minecraft:water" ||
           id == "minecraft:lava" ||
           id == "minecraft:bubble_column";
}

glm::ivec3 axis_entry_normal(int axis, const glm::dvec3& dir) noexcept {
    if (axis == 0) {
        return glm::ivec3(dir.x > 0.0 ? -1 : 1, 0, 0);
    }
    if (axis == 1) {
        return glm::ivec3(0, dir.y > 0.0 ? -1 : 1, 0);
    }
    if (axis == 2) {
        return glm::ivec3(0, 0, dir.z > 0.0 ? -1 : 1);
    }
    // Если луч стартовал строго внутри невоздушного блока
    const double ax = std::fabs(dir.x);
    const double ay = std::fabs(dir.y);
    const double az = std::fabs(dir.z);
    if (ay >= ax && ay >= az) {
        return glm::ivec3(0, dir.y > 0.0 ? -1 : 1, 0);
    }
    if (ax >= az) {
        return glm::ivec3(dir.x > 0.0 ? -1 : 1, 0, 0);
    }
    return glm::ivec3(0, 0, dir.z > 0.0 ? -1 : 1);
}

} // namespace

std::optional<VoxelHit> raycast_voxels_dda(
    const Ray64& ray,
    world::BlockPos box_min,
    world::BlockPos box_max,
    const VoxelSolidPredicate& probe,
    const RaycastOptions& options) {
    if (!probe) {
        return std::nullopt;
    }

    if (!std::isfinite(ray.origin.x) || !std::isfinite(ray.origin.y) || !std::isfinite(ray.origin.z) ||
        !std::isfinite(ray.direction.x) || !std::isfinite(ray.direction.y) || !std::isfinite(ray.direction.z) ||
        !std::isfinite(options.max_distance)) {
        return std::nullopt;
    }

    const double dir_len = glm::length(ray.direction);
    if (!std::isfinite(dir_len) || dir_len < 1e-12) {
        return std::nullopt;
    }
    const glm::dvec3 dir = ray.direction / dir_len;

    const world::BlockPos lo{
        std::min(box_min.x, box_max.x),
        std::min(box_min.y, box_max.y),
        std::min(box_min.z, box_max.z),
    };
    const world::BlockPos hi{
        std::max(box_min.x, box_max.x),
        std::max(box_min.y, box_max.y),
        std::max(box_min.z, box_max.z),
    };

    const double bmin[3] = {
        static_cast<double>(lo.x),
        static_cast<double>(lo.y),
        static_cast<double>(lo.z),
    };
    const double bmax[3] = {
        static_cast<double>(hi.x) + 1.0,
        static_cast<double>(hi.y) + 1.0,
        static_cast<double>(hi.z) + 1.0,
    };
    const double orig[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const double d[3] = {dir.x, dir.y, dir.z};

    // 1. Точное пересечение луча с AABB [lo .. hi+1] методом slab
    double t_min = 0.0;
    double t_max = std::max(0.0, options.max_distance);
    int entry_axis = -1;

    for (int i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1e-12) {
            if (orig[i] < bmin[i] || orig[i] >= bmax[i]) {
                return std::nullopt;
            }
        } else {
            const double inv = 1.0 / d[i];
            double t0 = (bmin[i] - orig[i]) * inv;
            double t1 = (bmax[i] - orig[i]) * inv;
            if (t0 > t1) {
                std::swap(t0, t1);
            }
            if (t0 > t_min) {
                t_min = t0;
                entry_axis = i;
            }
            t_max = std::min(t_max, t1);
            if (t_min > t_max) {
                return std::nullopt;
            }
        }
    }

    // 2. Стартовый воксель на границе входа (или в точке origin, если камера уже внутри бокса)
    constexpr double kEps = 1e-6;
    const double t_probe = (entry_axis >= 0) ? std::min(t_min + kEps, (t_min + t_max) * 0.5) : t_min;
    const glm::dvec3 p_start = ray.origin + dir * t_probe;

    std::int32_t vx = std::clamp(static_cast<std::int32_t>(std::floor(p_start.x)), lo.x, hi.x);
    std::int32_t vy = std::clamp(static_cast<std::int32_t>(std::floor(p_start.y)), lo.y, hi.y);
    std::int32_t vz = std::clamp(static_cast<std::int32_t>(std::floor(p_start.z)), lo.z, hi.z);

    const std::int32_t step_x = (dir.x > 1e-12) ? 1 : (dir.x < -1e-12 ? -1 : 0);
    const std::int32_t step_y = (dir.y > 1e-12) ? 1 : (dir.y < -1e-12 ? -1 : 0);
    const std::int32_t step_z = (dir.z > 1e-12) ? 1 : (dir.z < -1e-12 ? -1 : 0);

    const double inf = std::numeric_limits<double>::infinity();
    auto init_tmax = [&](std::int32_t v, std::int32_t step, double o, double dv) noexcept -> double {
        if (step == 0) {
            return inf;
        }
        const double boundary = static_cast<double>(step > 0 ? (v + 1) : v);
        return (boundary - o) / dv;
    };

    double t_max_x = init_tmax(vx, step_x, ray.origin.x, dir.x);
    double t_max_y = init_tmax(vy, step_y, ray.origin.y, dir.y);
    double t_max_z = init_tmax(vz, step_z, ray.origin.z, dir.z);

    const double t_delta_x = (step_x != 0) ? std::fabs(1.0 / dir.x) : inf;
    const double t_delta_y = (step_y != 0) ? std::fabs(1.0 / dir.y) : inf;
    const double t_delta_z = (step_z != 0) ? std::fabs(1.0 / dir.z) : inf;

    double t_cur = t_min;
    glm::ivec3 hit_normal = axis_entry_normal(entry_axis, dir);
    const int limit = std::max(1, options.max_steps);

    // 3. Основной цикл Amanatides & Woo 3D DDA
    for (int step = 0; step < limit; ++step) {
        if (vx >= lo.x && vx <= hi.x &&
            vy >= lo.y && vy <= hi.y &&
            vz >= lo.z && vz <= hi.z) {
            const world::BlockPos cur_pos{vx, vy, vz};
            if (auto sid = probe(cur_pos); sid.has_value()) {
                VoxelHit hit{};
                hit.block = cur_pos;
                hit.face_normal = hit_normal;
                hit.adjacent = world::BlockPos{
                    vx + hit_normal.x,
                    vy + hit_normal.y,
                    vz + hit_normal.z,
                };
                hit.distance = std::max(0.0, t_cur);
                hit.state_id = *sid;
                return hit;
            }
        }

        if (t_max_x <= t_max_y && t_max_x <= t_max_z) {
            t_cur = t_max_x;
            vx += step_x;
            t_max_x += t_delta_x;
            hit_normal = glm::ivec3(-step_x, 0, 0);
            if ((step_x > 0 && vx > hi.x) || (step_x < 0 && vx < lo.x)) {
                break;
            }
        } else if (t_max_y <= t_max_z) {
            t_cur = t_max_y;
            vy += step_y;
            t_max_y += t_delta_y;
            hit_normal = glm::ivec3(0, -step_y, 0);
            if ((step_y > 0 && vy > hi.y) || (step_y < 0 && vy < lo.y)) {
                break;
            }
        } else {
            t_cur = t_max_z;
            vz += step_z;
            t_max_z += t_delta_z;
            hit_normal = glm::ivec3(0, 0, -step_z);
            if ((step_z > 0 && vz > hi.z) || (step_z < 0 && vz < lo.z)) {
                break;
            }
        }

        if (t_cur > t_max + kEps) {
            break;
        }
    }

    return std::nullopt;
}

std::optional<VoxelHit> raycast_world_box(
    world::WorldSession& session,
    const Ray64& ray,
    world::BlockPos box_min,
    world::BlockPos box_max,
    const RaycastOptions& options) {
    world::ChunkPos cached_cpos{std::numeric_limits<std::int32_t>::min(), 0};
    std::shared_ptr<const world::ChunkData> cached_chunk;
    const auto& interner = session.block_interner();

    auto probe = [&](world::BlockPos pos) -> std::optional<world::RuntimeStateId> {
        const world::ChunkPos cpos{
            world::block_to_chunk(pos.x),
            world::block_to_chunk(pos.z),
        };
        if (cpos != cached_cpos) {
            cached_cpos = cpos;
            if (options.allowed_chunks != nullptr && !options.allowed_chunks->contains(cpos)) {
                cached_chunk.reset();
            } else if (options.cached_chunks_only) {
                cached_chunk = session.find_loaded_chunk_shared(cpos);
            } else {
                auto chunk_res = session.get_chunk_shared(cpos);
                cached_chunk = (chunk_res && chunk_res.value()) ? std::move(chunk_res.value()) : nullptr;
            }
        }
        if (!cached_chunk) {
            return std::nullopt;
        }

        const world::RuntimeStateId sid = cached_chunk->get_block(
            world::block_local_in_section(pos.x),
            pos.y,
            world::block_local_in_section(pos.z));
        if (sid == world::kAirStateId) {
            return std::nullopt;
        }
        const auto& st = interner.get(sid);
        if (st.is_air()) {
            return std::nullopt;
        }
        if (!options.include_fluids && is_pure_fluid_id(st.id)) {
            return std::nullopt;
        }
        return sid;
    };

    return raycast_voxels_dda(ray, box_min, box_max, probe, options);
}

} // namespace mmep::render
