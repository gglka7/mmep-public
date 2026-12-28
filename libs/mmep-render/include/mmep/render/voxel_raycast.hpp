// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/render/camera.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <set>

namespace mmep::render {

struct VoxelHit {
    world::BlockPos block{0, 0, 0};     // Попавший блок
    world::BlockPos adjacent{0, 0, 0};  // Соседний блок со стороны вошедшей грани (для установки)
    glm::ivec3 face_normal{0, 1, 0};    // Внешняя нормаль грани (+-1 по X/Y/Z)
    double distance = 0.0;              // Расстояние вдоль луча от ray.origin
    world::RuntimeStateId state_id = world::kAirStateId;
};

struct RaycastOptions {
    double max_distance = 131072.0;
    bool include_fluids = true;
    int max_steps = 8192;
    // When true, never triggers disk .mca reads or LRU cache mutations (safe for 60 FPS hover raycast)
    bool cached_chunks_only = false;
    // Optional whitelist of currently displayed 3D chunks; skips unloaded chunks cleanly
    const std::set<world::ChunkPos>* allowed_chunks = nullptr;
};

using VoxelSolidPredicate = std::function<std::optional<world::RuntimeStateId>(world::BlockPos)>;

// 64-битный 3D DDA рейкаст (Amanatides & Woo) с отсечением по мировому AABB [box_min..box_max].
// Поддерживает как перспективные лучи, так и ортографические (начинающиеся за 2048 блоков).
[[nodiscard]] std::optional<VoxelHit> raycast_voxels_dda(
    const Ray64& ray,
    world::BlockPos box_min,
    world::BlockPos box_max,
    const VoxelSolidPredicate& probe,
    const RaycastOptions& options = {});

// Удобная обертка для рейкаста по блокам WorldSession внутри загруженного 3D-бокса.
[[nodiscard]] std::optional<VoxelHit> raycast_world_box(
    world::WorldSession& session,
    const Ray64& ray,
    world::BlockPos box_min,
    world::BlockPos box_max,
    const RaycastOptions& options = {});

} // namespace mmep::render
