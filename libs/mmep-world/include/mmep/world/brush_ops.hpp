// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace mmep::world {

enum class BrushShape : std::uint8_t {
    Cube   = 0,
    Sphere = 1,
};

struct BrushMask {
    bool only_air = false;             // Затрагивать только воздух
    bool only_non_air = false;         // Затрагивать только невоздушные блоки
    bool clip_to_box = false;          // Ограничить действие рамкой [clip_min..clip_max]
    BlockPos clip_min{0, 0, 0};
    BlockPos clip_max{0, 0, 0};
    std::optional<std::string> target_block_id; // Заменять только конкретный ID блока
};

struct BrushResult {
    EditStats stats;
    bool has_dirty_bounds = false;
    BlockPos dirty_min{0, 0, 0};
    BlockPos dirty_max{0, 0, 0};
};

// Кубическая или сферическая кисть заполнения/стирания (при fill_state == kAirStateId).
// Уважает открытую транзакцию WorldSession или автоматически оборачивает операцию в COW-транзакцию.
[[nodiscard]] io::Result<BrushResult> apply_shape_brush(
    WorldSession& session,
    BlockPos center,
    BrushShape shape,
    int radius,
    RuntimeStateId fill_state,
    const BrushMask& mask = {});

// 3D-кисть сглаживания рельефа (клеточный фильтр 26-соседей: сглаживает пики/ямы, сохраняя ровную плоскость).
[[nodiscard]] io::Result<BrushResult> apply_smooth_brush(
    WorldSession& session,
    BlockPos center,
    int radius,
    int iterations = 1,
    const BrushMask& mask = {});

// Кисть покраски биома (3D-сфера или полный вертикальный столбец [col_min_y..col_max_y]).
[[nodiscard]] io::Result<BrushResult> apply_biome_brush(
    WorldSession& session,
    BlockPos center,
    int radius,
    BiomeId target_biome,
    bool full_column = true,
    std::int32_t col_min_y = -64,
    std::int32_t col_max_y = 319,
    const BrushMask& mask = {});

} // namespace mmep::world
