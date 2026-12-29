// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "texture_atlas_packer.hpp"
#include "mmep/export/png_encode.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mmep::exporter::detail {
namespace {

int next_pow2(int v) noexcept {
    int p = 1;
    while (p < v && p < 16384) {
        p <<= 1;
    }
    return p;
}

void blit_pixel(
    std::vector<std::uint8_t>& dst,
    int dst_w,
    int dst_x,
    int dst_y,
    const std::uint8_t* src_px) noexcept {
    const std::size_t off =
        (static_cast<std::size_t>(dst_y) * static_cast<std::size_t>(dst_w) +
         static_cast<std::size_t>(dst_x)) * 4ULL;
    std::memcpy(dst.data() + off, src_px, 4);
}

} // namespace

std::uint32_t fnv1a_32(std::string_view sv) noexcept {
    std::uint32_t h = 2166136261U;
    for (unsigned char c : sv) {
        h ^= static_cast<std::uint32_t>(c);
        h *= 16777619U;
    }
    return h;
}

std::string sanitize_identifier(std::string_view raw, std::string_view fallback) {
    if (raw.empty()) {
        return std::string(fallback);
    }
    std::string out;
    out.reserve(raw.size());
    for (char ch : raw) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '_') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

namespace {

bool is_windows_reserved_stem(std::string_view stem) noexcept {
    if (stem.empty() || stem.size() > 4) return false;
    char u[5] = {};
    for (std::size_t i = 0; i < stem.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(stem[i]);
        u[i] = static_cast<char>((c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c);
    }
    const std::string_view sv(u, stem.size());
    if (sv == "CON" || sv == "PRN" || sv == "AUX" || sv == "NUL") return true;
    if (sv.size() == 4 && (sv.starts_with("COM") || sv.starts_with("LPT")) &&
        sv[3] >= '1' && sv[3] <= '9') {
        return true;
    }
    return false;
}

} // namespace

std::string sanitize_png_filename(std::string_view raw) {
    if (raw.empty()) {
        return "mmep_missing.png";
    }
    std::string stem;
    stem.reserve(std::min<std::size_t>(raw.size(), 96) + 16);
    for (char ch : raw) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '_' || ch == '-') {
            stem.push_back(ch);
        } else {
            stem.push_back('_');
        }
    }
    if (stem.size() > 96) {
        char hbuf[16];
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x", fnv1a_32(raw));
        stem.resize(84);
        stem.append(hbuf);
    }
    if (is_windows_reserved_stem(stem)) {
        stem.insert(0, "tex_");
    }
    stem.append(".png");
    return stem;
}

std::string percent_encode_uri_component(std::string_view s) {
    std::string encoded;
    encoded.reserve(s.size() * 2);
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (unsigned char c : s) {
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            encoded.push_back(static_cast<char>(c));
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[(c >> 4U) & 0x0FU]);
            encoded.push_back(kHex[c & 0x0FU]);
        }
    }
    return encoded;
}

std::string make_material_base_name(std::string_view raw_tex_id, assets::AlphaClass bucket, bool tinted) {
    std::string out = sanitize_identifier(raw_tex_id, "mmep_missing");
    if (bucket == assets::AlphaClass::Cutout) {
        out.append("_cutout");
    } else if (bucket == assets::AlphaClass::Translucent) {
        out.append("_blend");
    } else {
        out.append("_opaque");
    }
    if (tinted) {
        out.append("_tinted");
    }
    return out;
}

float srgb_u8_to_linear_f32(std::uint8_t c) noexcept {
    if (c == 0) return 0.0f;
    if (c == 255) return 1.0f;
    const double s = static_cast<double>(c) / 255.0;
    const double lin = (s <= 0.04045)
        ? (s / 12.92)
        : std::pow((s + 0.055) / 1.055, 2.4);
    return static_cast<float>(std::clamp(lin, 0.0, 1.0));
}

std::uint16_t srgb_u8_to_linear_u16(std::uint8_t c) noexcept {
    if (c == 0) return 0U;
    if (c == 255) return 65535U;
    const double s = static_cast<double>(c) / 255.0;
    const double lin = (s <= 0.04045)
        ? (s / 12.92)
        : std::pow((s + 0.055) / 1.055, 2.4);
    const long q = std::lround(std::clamp(lin, 0.0, 1.0) * 65535.0);
    return static_cast<std::uint16_t>(std::clamp<long>(q, 0L, 65535L));
}

std::vector<std::uint8_t> make_barrier_fallback_rgba() {
    std::vector<std::uint8_t> px(16ULL * 16ULL * 4ULL, 0U);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const float dx = static_cast<float>(x) - 7.5f;
            const float dy = static_cast<float>(y) - 7.5f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const bool ring = (r >= 5.2f && r <= 7.2f);
            const bool slash = (r <= 6.2f && std::fabs(dx - dy) <= 1.25f);
            if (ring || slash) {
                const std::size_t off =
                    (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
                px[off + 0] = 225U;
                px[off + 1] = 36U;
                px[off + 2] = 36U;
                px[off + 3] = 255U;
            }
        }
    }
    return px;
}

ResolvedTextureImage resolve_texture_image(
    const std::string& tex_id,
    assets::TextureRegistry& textures) {
    ResolvedTextureImage out;
    if (tex_id == "mmep:solid_fallback") {
        out.width = 16;
        out.height = 16;
        out.rgba.assign(16ULL * 16ULL * 4ULL, 255U);
        out.average_rgba = {255U, 255U, 255U, 255U};
        return out;
    }
    if (tex_id == "mmep:barrier_fallback") {
        out.width = 16;
        out.height = 16;
        out.rgba = make_barrier_fallback_rgba();
        out.average_rgba = {225U, 36U, 36U, 255U};
        return out;
    }
    if (!tex_id.empty() && tex_id != "mmep:missing") {
        if (auto loaded = textures.load_texture(tex_id)) {
            const auto& t = *loaded.value();
            if (t.frame_width > 0 && t.frame_height > 0 &&
                static_cast<std::uint64_t>(t.frame_width) * static_cast<std::uint64_t>(t.frame_height) <=
                    t.rgba_first_frame.size() / 4ULL) {
                out.width = t.frame_width;
                out.height = t.frame_height;
                out.rgba = t.rgba_first_frame;
                out.average_rgba = t.average_rgba;
                return out;
            }
        }
    }
    out.width = 16;
    out.height = 16;
    out.rgba = make_missing_checkerboard_rgba();
    out.average_rgba = {200U, 40U, 200U, 255U};
    return out;
}

io::Result<PackedAtlasResult> pack_rgba_atlas(
    std::vector<AtlasTileInput> tiles,
    std::size_t key_table_size,
    int gutter_px) {
    gutter_px = std::clamp(gutter_px, 0, 8);

    PackedAtlasResult atlas;
    atlas.tiles_by_key.resize(key_table_size);

    if (tiles.empty()) {
        atlas.width = 16;
        atlas.height = 16;
        atlas.rgba = make_missing_checkerboard_rgba();
        return atlas;
    }

    constexpr int kMaxAtlasDim = 16384;
    std::uint64_t total_area = 0;
    int max_tile_w = 16;
    for (const auto& tile : tiles) {
        if (tile.width <= 0 || tile.height <= 0 ||
            tile.width > kMaxAtlasDim || tile.height > kMaxAtlasDim) {
            return io::make_error("Invalid texture tile dimensions for atlas packing");
        }
        const std::uint64_t req_bytes =
            static_cast<std::uint64_t>(tile.width) * static_cast<std::uint64_t>(tile.height) * 4ULL;
        if (tile.rgba.size() < req_bytes) {
            return io::make_error("Texture tile RGBA buffer smaller than width*height*4");
        }
        const int pw = tile.width + 2 * gutter_px;
        const int ph = tile.height + 2 * gutter_px;
        total_area += static_cast<std::uint64_t>(pw) * static_cast<std::uint64_t>(ph);
        max_tile_w = std::max(max_tile_w, pw);
    }

    std::sort(tiles.begin(), tiles.end(), [](const AtlasTileInput& a, const AtlasTileInput& b) {
        if (a.height != b.height) return a.height > b.height;
        if (a.width != b.width) return a.width > b.width;
        return a.key_id < b.key_id;
    });

    if (max_tile_w > kMaxAtlasDim) {
        return io::make_error("Single texture tile exceeds 16384px texture atlas limit");
    }

    const int est_side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(total_area) * 1.25)));
    int atlas_w = std::clamp(next_pow2(std::max(est_side, max_tile_w)), 64, 8192);
    if (atlas_w < max_tile_w) {
        atlas_w = next_pow2(max_tile_w);
    }

    std::vector<std::pair<int, int>> placed(tiles.size(), {0, 0});
    auto pack_shelves = [&](int width_limit) -> int {
        int cur_x = 0;
        int cur_y = 0;
        int shelf_h = 0;
        for (std::size_t i = 0; i < tiles.size(); ++i) {
            const int pw = tiles[i].width + 2 * gutter_px;
            const int ph = tiles[i].height + 2 * gutter_px;
            if (pw > width_limit) {
                return kMaxAtlasDim + 1;
            }
            if (cur_x + pw > width_limit) {
                cur_x = 0;
                cur_y += shelf_h;
                shelf_h = 0;
            }
            if (cur_y > kMaxAtlasDim - ph) {
                return kMaxAtlasDim + 1;
            }
            placed[i] = {cur_x + gutter_px, cur_y + gutter_px};
            cur_x += pw;
            shelf_h = std::max(shelf_h, ph);
        }
        return cur_y + shelf_h;
    };

    int required_h = pack_shelves(atlas_w);
    if (required_h > kMaxAtlasDim && atlas_w < kMaxAtlasDim) {
        atlas_w = kMaxAtlasDim;
        required_h = pack_shelves(atlas_w);
    }
    if (atlas_w > kMaxAtlasDim || required_h > kMaxAtlasDim) {
        return io::make_error("Packed texture atlas exceeds 16384x16384 limit");
    }

    const int atlas_h = next_pow2(std::max(16, required_h));
    if (atlas_w > kMaxAtlasDim || atlas_h > kMaxAtlasDim || atlas_h < required_h) {
        return io::make_error("Packed texture atlas exceeds 16384x16384 limit");
    }

    atlas.width = atlas_w;
    atlas.height = atlas_h;
    atlas.rgba.assign(
        static_cast<std::size_t>(atlas_w) * static_cast<std::size_t>(atlas_h) * 4ULL, 0U);

    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const auto& tile = tiles[i];
        const int ax = placed[i].first;
        const int ay = placed[i].second;
        if (ax - gutter_px < 0 ||
            ay - gutter_px < 0 ||
            ax + tile.width + gutter_px > atlas.width ||
            ay + tile.height + gutter_px > atlas.height) {
            return io::make_error("Packed texture tile exceeds allocated atlas bounds");
        }
        for (int dy = -gutter_px; dy < tile.height + gutter_px; ++dy) {
            const int sy = std::clamp(dy, 0, tile.height - 1);
            for (int dx = -gutter_px; dx < tile.width + gutter_px; ++dx) {
                const int sx = std::clamp(dx, 0, tile.width - 1);
                const std::size_t src_off =
                    (static_cast<std::size_t>(sy) * static_cast<std::size_t>(tile.width) +
                     static_cast<std::size_t>(sx)) * 4ULL;
                blit_pixel(atlas.rgba, atlas.width, ax + dx, ay + dy, tile.rgba.data() + src_off);
            }
        }
        if (tile.key_id < atlas.tiles_by_key.size()) {
            atlas.tiles_by_key[tile.key_id] = PackedAtlasTile{
                tile.key_id, tile.width, tile.height, ax, ay
            };
        }
    }

    return atlas;
}

} // namespace mmep::exporter::detail
