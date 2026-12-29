// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "codec_geom_helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace mmep::mod_codecs::detail {

struct FaceAxes {
    DirOffset right;
    DirOffset down; // +V direction on the face
};

[[nodiscard]] inline constexpr FaceAxes face_tangent_axes(assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::North: return {{-1, 0, 0}, {0, -1, 0}};
        case assets::Direction::South: return {{ 1, 0, 0}, {0, -1, 0}};
        case assets::Direction::West:  return {{ 0, 0, 1}, {0, -1, 0}};
        case assets::Direction::East:  return {{ 0, 0,-1}, {0, -1, 0}};
        case assets::Direction::Up:    return {{ 1, 0, 0}, {0,  0, 1}};
        case assets::Direction::Down:  return {{ 1, 0, 0}, {0,  0,-1}};
    }
    return {{1, 0, 0}, {0, -1, 0}};
}

[[nodiscard]] inline constexpr int positive_mod(std::int64_t v, int m) noexcept {
    if (m <= 1) return 0;
    const std::int64_t r = v % static_cast<std::int64_t>(m);
    return static_cast<int>((r < 0) ? (r + m) : r);
}

struct Neighbor8 {
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
    bool up_left = false;
    bool up_right = false;
    bool down_left = false;
    bool down_right = false;
};

template <typename MatchFn>
[[nodiscard]] inline Neighbor8 sample_neighbor8(
    std::int32_t x,
    std::int32_t y,
    std::int32_t z,
    assets::Direction dir,
    MatchFn&& match_fn) {
    Neighbor8 nb{};
    const auto axes = face_tangent_axes(dir);
    const auto rx = axes.right.dx, ry = axes.right.dy, rz = axes.right.dz;
    const auto dx = axes.down.dx,  dy = axes.down.dy,  dz = axes.down.dz;
    nb.right = match_fn(x + rx, y + ry, z + rz);
    nb.left  = match_fn(x - rx, y - ry, z - rz);
    nb.down  = match_fn(x + dx, y + dy, z + dz);
    nb.up    = match_fn(x - dx, y - dy, z - dz);
    if (nb.up && nb.left)    nb.up_left    = match_fn(x - rx - dx, y - ry - dy, z - rz - dz);
    if (nb.up && nb.right)   nb.up_right   = match_fn(x + rx - dx, y + ry - dy, z + rz - dz);
    if (nb.down && nb.left)  nb.down_left  = match_fn(x - rx + dx, y - ry + dy, z - rz + dz);
    if (nb.down && nb.right) nb.down_right = match_fn(x + rx + dx, y + ry + dy, z + rz + dz);
    return nb;
}

// Canonical 8-bit connected-texture bitmask (corners only matter when both adjacent cardinals connect).
// Bit layout: U=0x01, R=0x02, D=0x04, L=0x08, UR=0x10, DR=0x20, DL=0x40, UL=0x80.
[[nodiscard]] inline constexpr std::uint8_t canonical_ctm_mask8(const Neighbor8& n) noexcept {
    std::uint8_t m = 0;
    if (n.up)    m |= 0x01U;
    if (n.right) m |= 0x02U;
    if (n.down)  m |= 0x04U;
    if (n.left)  m |= 0x08U;
    if (n.up && n.right && n.up_right)     m |= 0x10U;
    if (n.down && n.right && n.down_right) m |= 0x20U;
    if (n.down && n.left && n.down_left)   m |= 0x40U;
    if (n.up && n.left && n.up_left)       m |= 0x80U;
    return m;
}

// Maps 8-bit canonical mask to standard Fusion / OptiFine 8x8 (47-tile) grid.
[[nodiscard]] inline constexpr std::pair<int, int> fusion_full_8x8_tile(std::uint8_t mask) noexcept {
    switch (mask) {
        case 0x00: return {0, 0};
        case 0x02: return {1, 0};
        case 0x0A: return {2, 0};
        case 0x08: return {3, 0};
        case 0x04: return {0, 1};
        case 0x05: return {0, 2};
        case 0x01: return {0, 3};
        case 0x06: return {4, 0};
        case 0x26: return {1, 1};
        case 0x0C: return {5, 0};
        case 0x4C: return {3, 1};
        case 0x03: return {4, 1};
        case 0x13: return {1, 3};
        case 0x09: return {5, 1};
        case 0x89: return {3, 3};
        case 0x0E: return {6, 0};
        case 0x2E: return {6, 1};
        case 0x4E: return {7, 1};
        case 0x6E: return {2, 1};
        case 0x0B: return {6, 2};
        case 0x1B: return {6, 3};
        case 0x8B: return {7, 3};
        case 0x9B: return {2, 3};
        case 0x07: return {4, 2};
        case 0x17: return {4, 3};
        case 0x27: return {5, 3};
        case 0x37: return {1, 2};
        case 0x0D: return {5, 2};
        case 0x8D: return {4, 4};
        case 0x4D: return {5, 4};
        case 0xCD: return {3, 2};
        case 0xFF: return {2, 2};
        case 0x0F: return {7, 0};
        case 0x1F: return {6, 4};
        case 0x2F: return {7, 4};
        case 0x4F: return {6, 5};
        case 0x8F: return {7, 5};
        case 0x3F: return {4, 5};
        case 0x6F: return {5, 5};
        case 0xCF: return {0, 4};
        case 0x9F: return {1, 4};
        case 0x5F: return {2, 4};
        case 0xAF: return {3, 4};
        case 0x7F: return {0, 5};
        case 0xBF: return {1, 5};
        case 0xDF: return {2, 5};
        case 0xEF: return {3, 5};
        default:   return {0, 0};
    }
}

// Maps 8-bit canonical mask to Create's 8x8 OMNIDIRECTIONAL spritesheet (*_connected.png, 128x128).
[[nodiscard]] inline constexpr std::pair<int, int> create_omni_8x8_tile(std::uint8_t mask) noexcept {
    // Pure cardinal combinations (no diagonal corners connected) sit in the top-left 4x4 block:
    // tx = (U ? 1 : 0) | (D ? 2 : 0), ty = (L ? 1 : 0) | (R ? 2 : 0).
    if ((mask & 0xF0U) == 0) {
        const int tx = ((mask & 0x01U) ? 1 : 0) + ((mask & 0x04U) ? 2 : 0);
        const int ty = ((mask & 0x08U) ? 1 : 0) + ((mask & 0x02U) ? 2 : 0);
        return {tx, ty};
    }
    switch (mask) {
        // L-corners with inner diagonal connected
        case 0x89: return {4, 1}; // U+L+UL
        case 0x4C: return {5, 1}; // D+L+DL
        case 0x13: return {4, 2}; // U+R+UR
        case 0x26: return {5, 2}; // D+R+DR
        // T-junctions
        case 0x4D: return {0, 4}; // U+D+L+DL
        case 0x8D: return {1, 4}; // U+D+L+UL
        case 0xCD: return {2, 4}; // U+D+L+UL+DL
        case 0x27: return {0, 5}; // U+D+R+DR
        case 0x17: return {1, 5}; // U+D+R+UR
        case 0x37: return {2, 5}; // U+D+R+UR+DR
        case 0x8B: return {0, 6}; // U+L+R+UL
        case 0x1B: return {1, 6}; // U+L+R+UR
        case 0x9B: return {2, 6}; // U+L+R+UL+UR
        case 0x4E: return {0, 7}; // D+L+R+DL
        case 0x2E: return {1, 7}; // D+L+R+DR
        case 0x6E: return {2, 7}; // D+L+R+DL+DR
        // All 4 cardinals + diagonal combinations
        case 0x1F: return {4, 3}; // +UR
        case 0x8F: return {5, 3}; // +UL
        case 0x9F: return {6, 3}; // +UL+UR
        case 0x4F: return {3, 4}; // +DL
        case 0x5F: return {4, 4}; // +UR+DL
        case 0xCF: return {5, 4}; // +UL+DL
        case 0xDF: return {6, 4}; // +UL+UR+DL
        case 0x2F: return {3, 5}; // +DR
        case 0x3F: return {4, 5}; // +UR+DR
        case 0xAF: return {5, 5}; // +UL+DR
        case 0xBF: return {6, 5}; // +UL+UR+DR
        case 0x6F: return {3, 6}; // +DL+DR
        case 0x7F: return {4, 6}; // +UR+DL+DR
        case 0xEF: return {5, 6}; // +UL+DL+DR
        case 0xFF: return {6, 6}; // all 8 connected (open interior)
        default:   return {0, 0};
    }
}

// Maps 4-cardinal neighbors to Create's 4x4 RECTANGLE spritesheet (fluid_tank*, vault_*_{medium,large}, shingles).
// tx: 0=isolated H, 1=R only (left edge), 2=L+R (middle), 3=L only (right edge).
// ty: 0=D only (top edge), 1=U+D (middle), 2=U only (bottom edge), 3=isolated V.
[[nodiscard]] inline constexpr std::pair<int, int> create_rect_4x4_tile(const Neighbor8& n) noexcept {
    int tx = 0;
    if (n.left && n.right) tx = 2;
    else if (n.right)      tx = 1;
    else if (n.left)       tx = 3;
    int ty = 3;
    if (n.up && n.down)    ty = 1;
    else if (n.down)       ty = 0;
    else if (n.up)         ty = 2;
    return {tx, ty};
}

// Create 2x2 HORIZONTAL spritesheet (horizontal_framed_glass_connected, *_cut_layered_connected).
[[nodiscard]] inline constexpr std::pair<int, int> create_horiz_2x2_tile(const Neighbor8& n) noexcept {
    if (n.left && n.right) return {1, 0};
    if (n.right)           return {0, 1};
    if (n.left)            return {1, 1};
    return {0, 0};
}

// Create 2x2 VERTICAL spritesheet (*_window_connected).
[[nodiscard]] inline constexpr std::pair<int, int> create_vert_2x2_tile(const Neighbor8& n) noexcept {
    return {n.up ? 1 : 0, n.down ? 1 : 0};
}

// Selects per-quadrant tile indices for 4-quadrant 8-neighbor compositing (Fusion `pieced` 5x1 & Chisel `ctm` 2x2).
[[nodiscard]] inline constexpr std::array<std::pair<int, int>, 4> select_quadrant_tiles(
    const Neighbor8& n,
    bool is_pieced_5x1) noexcept {
    auto pick = [&](bool h, bool v, bool d) constexpr -> std::pair<int, int> {
        if (is_pieced_5x1) {
            if (!h && !v) return {0, 0};
            if (h && !v)  return {2, 0};
            if (!h && v)  return {3, 0};
            return d ? std::pair<int, int>{1, 0} : std::pair<int, int>{4, 0};
        }
        if (!h && !v) return {-1, -1};
        if (h && !v)  return {1, 0};
        if (!h && v)  return {0, 1};
        return d ? std::pair<int, int>{1, 1} : std::pair<int, int>{0, 0};
    };
    return {{
        pick(n.left,  n.up,   n.up_left),    // TL
        pick(n.right, n.up,   n.up_right),   // TR
        pick(n.left,  n.down, n.down_left),  // BL
        pick(n.right, n.down, n.down_right), // BR
    }};
}

// Athena 5-texture quadrant state index: 0=empty, 1=center, 2=horizontal, 3=vertical, 4=particle(inner corner).
[[nodiscard]] inline constexpr std::array<int, 4> select_athena_quadrants(const Neighbor8& n) noexcept {
    auto pick = [&](bool h, bool v, bool d) constexpr -> int {
        if (!h && !v) return 0; // empty
        if (h && !v)  return 2; // horizontal
        if (!h && v)  return 3; // vertical
        return d ? 1 : 4;       // center vs inner-corner (particle)
    };
    return {{
        pick(n.left,  n.up,   n.up_left),
        pick(n.right, n.up,   n.up_right),
        pick(n.left,  n.down, n.down_left),
        pick(n.right, n.down, n.down_right),
    }};
}

} // namespace mmep::mod_codecs::detail
