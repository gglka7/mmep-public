// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/texture_registry.hpp"

#include <nlohmann/json.hpp>
#include <webp/decode.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#include <stb_image.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <memory>

namespace mmep::assets {
namespace {

std::string normalize_texture_id(std::string_view raw) {
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    return "minecraft:" + std::string(raw);
}

void analyze_pixels(DecodedTexture& tex) noexcept {
    const std::size_t pixel_count =
        static_cast<std::size_t>(tex.frame_width) * static_cast<std::size_t>(tex.frame_height);
    if (pixel_count == 0 || tex.rgba_first_frame.size() < pixel_count * 4) {
        return;
    }

    bool has_cutout = false;
    bool has_translucent = false;
    std::uint64_t sum_r = 0;
    std::uint64_t sum_g = 0;
    std::uint64_t sum_b = 0;
    std::uint64_t sum_a = 0;
    std::uint64_t sum_chroma = 0;
    std::uint64_t visible_pixels = 0;

    for (std::size_t i = 0; i < pixel_count; ++i) {
        const std::uint8_t r = tex.rgba_first_frame[i * 4 + 0];
        const std::uint8_t g = tex.rgba_first_frame[i * 4 + 1];
        const std::uint8_t b = tex.rgba_first_frame[i * 4 + 2];
        const std::uint8_t a = tex.rgba_first_frame[i * 4 + 3];

        sum_a += a;
        if (a < 16) {
            has_cutout = true;
        } else if (a <= 239) {
            has_translucent = true;
        }
        if (a >= 16) {
            sum_r += r;
            sum_g += g;
            sum_b += b;
            const std::uint8_t cmax = std::max({r, g, b});
            const std::uint8_t cmin = std::min({r, g, b});
            sum_chroma += static_cast<std::uint64_t>(cmax - cmin);
            ++visible_pixels;
        }
    }

    if (has_translucent) {
        tex.alpha_class = AlphaClass::Translucent;
    } else if (has_cutout) {
        tex.alpha_class = AlphaClass::Cutout;
    } else {
        tex.alpha_class = AlphaClass::Opaque;
    }

    if (visible_pixels > 0) {
        tex.average_rgba = {
            static_cast<std::uint8_t>(sum_r / visible_pixels),
            static_cast<std::uint8_t>(sum_g / visible_pixels),
            static_cast<std::uint8_t>(sum_b / visible_pixels),
            static_cast<std::uint8_t>(sum_a / pixel_count)
        };
        // Average per-pixel RGB spread <= 14 distinguishes grayscale biome-tinted textures
        // from pre-colored autumn/blossom modded leaves (orange, gold, red, pink, blue, green).
        tex.is_grayscale = (sum_chroma <= visible_pixels * 14ULL);
    } else {
        tex.average_rgba = {0, 0, 0, 0};
        tex.is_grayscale = true;
    }
}

std::string to_lower_ascii_str(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

void parse_sprite_sheet_mcmeta(
    const nlohmann::json& j,
    int w,
    int h,
    DecodedTexture& tex) {
    if (!j.is_object() || w <= 0 || h <= 0) {
        return;
    }
    // 1. Fusion mod spritesheet metadata (used by Rechiseled, Connected Glass, Iden Decor, etc.)
    if (j.contains("fusion") && j["fusion"].is_object()) {
        const auto& fj = j["fusion"];
        const std::string ftype = (fj.contains("type") && fj["type"].is_string())
            ? to_lower_ascii_str(fj["type"].get<std::string>())
            : std::string{};
        const std::string layout = (fj.contains("layout") && fj["layout"].is_string())
            ? to_lower_ascii_str(fj["layout"].get<std::string>())
            : std::string{};
        int cols = 1;
        int rows = 1;
        SpriteSheetKind kind = SpriteSheetKind::None;

        if (ftype == "connecting" || ftype == "fusion:connecting") {
            kind = SpriteSheetKind::FusionConnecting;
            if (layout == "pieced") {
                if (w >= h * 5 && (w % 5) == 0) {
                    cols = 5; rows = 1;
                } else if (w == h && (w % 4) == 0 && w >= 64) {
                    cols = 4; rows = 4;
                }
            } else if (layout == "horizontal") {
                if (w >= h * 4 && (w % 4) == 0) {
                    cols = 4; rows = 1;
                }
            } else if (layout == "vertical") {
                if (h >= w * 4 && (h % 4) == 0) {
                    cols = 1; rows = 4;
                }
            } else if (layout == "simple") {
                if (w == h && (w % 4) == 0 && w >= 32) {
                    cols = 4; rows = 4;
                }
            } else if (layout == "compact") {
                if (w >= h * 5 && (w % 5) == 0) {
                    cols = 5; rows = 1;
                } else if (w == h && (w % 8) == 0 && w >= 64) {
                    cols = 8; rows = 8;
                }
            } else {
                // "full" or default Fusion connecting sheet
                if (w == h && (w % 8) == 0 && w >= 64) {
                    cols = 8; rows = 8;
                } else if (w == h && (w % 4) == 0 && w >= 32) {
                    cols = 4; rows = 4;
                } else if (w >= h * 5 && (w % 5) == 0) {
                    cols = 5; rows = 1;
                } else if (w >= h * 4 && (w % 4) == 0) {
                    cols = 4; rows = 1;
                } else if (h >= w * 4 && (h % 4) == 0) {
                    cols = 1; rows = 4;
                }
            }
        } else if (ftype == "random" || ftype == "fusion:random") {
            kind = SpriteSheetKind::FusionRandom;
            if (fj.contains("rows") && fj["rows"].is_number_integer()) {
                rows = static_cast<int>(std::clamp<std::int64_t>(fj["rows"].get<std::int64_t>(), 1, 16));
            }
            if (fj.contains("columns") && fj["columns"].is_number_integer()) {
                cols = static_cast<int>(std::clamp<std::int64_t>(fj["columns"].get<std::int64_t>(), 1, 16));
            }
            if (cols == 1 && rows == 1 && w == h && w >= 32 && (w % 16) == 0) {
                cols = std::min(8, w / 16);
                rows = cols;
            }
        }

        if (kind != SpriteSheetKind::None && (cols > 1 || rows > 1) &&
            (w % cols) == 0 && (h % rows) == 0) {
            tex.sprite_sheet.kind = kind;
            tex.sprite_sheet.cols = cols;
            tex.sprite_sheet.rows = rows;
            tex.sprite_sheet.layout = layout;
            tex.frame_width = w / cols;
            tex.frame_height = h / rows;
        }
        return;
    }

    // 2. CTM mod spritesheet metadata (used by Chisel, etc.)
    if (j.contains("ctm") && j["ctm"].is_object()) {
        const auto& cj = j["ctm"];
        const std::string ctype = (cj.contains("type") && cj["type"].is_string())
            ? to_lower_ascii_str(cj["type"].get<std::string>())
            : std::string{};
        if (cj.contains("proxy") && cj["proxy"].is_string()) {
            tex.sprite_sheet.ctm_proxy_texture = cj["proxy"].get<std::string>();
        } else if (cj.contains("textures") && cj["textures"].is_array() && !cj["textures"].empty() &&
                   cj["textures"][0].is_string()) {
            tex.sprite_sheet.ctm_proxy_texture = cj["textures"][0].get<std::string>();
        }

        int extra_size = 0;
        if (cj.contains("extra") && cj["extra"].is_object()) {
            const auto& ex = cj["extra"];
            if (ex.contains("size") && ex["size"].is_number_integer()) {
                extra_size = static_cast<int>(std::clamp<std::int64_t>(ex["size"].get<std::int64_t>(), 1, 16));
            }
        }

        int cols = 1;
        int rows = 1;
        SpriteSheetKind kind = SpriteSheetKind::None;
        if (ctype == "ctmh" || ctype == "sctm" || ctype == "ar") {
            kind = SpriteSheetKind::CtmHorizontal;
            if (w == h && (w % 2) == 0 && w >= 32) {
                cols = 2; rows = 2;
            } else if (w >= h * 4 && (w % 4) == 0) {
                cols = 4; rows = 1;
            }
        } else if (ctype == "pillar" || ctype == "ctmv") {
            kind = SpriteSheetKind::CtmVertical;
            if (h >= w * 4 && (h % 4) == 0) {
                cols = 1; rows = 4;
            } else if (w == h && (w % 2) == 0 && w >= 32) {
                cols = 2; rows = 2;
            }
        } else if (ctype == "pattern" || ctype == "r" || ctype == "random") {
            kind = (ctype == "pattern") ? SpriteSheetKind::CtmPattern : SpriteSheetKind::CtmRandom;
            auto is_pow2 = [](int v) noexcept { return v > 0 && (v & (v - 1)) == 0; };
            int sz = 1;
            if (extra_size > 1 && (w % extra_size) == 0 && (h % extra_size) == 0 &&
                (is_pow2(w / extra_size) || (w % 16) != 0)) {
                sz = extra_size;
            } else if (w == h && w >= 32 && (w % 16) == 0) {
                // Guard against mismatched extra.size on non-power-of-2 tile divisions (e.g. 48x48 with size=2 -> 3x3 of 16x16)
                sz = std::min(8, w / 16);
            } else if (extra_size > 1 && (w % extra_size) == 0 && (h % extra_size) == 0) {
                sz = extra_size;
            }
            cols = sz; rows = sz;
        } else if (ctype == "ctm") {
            kind = SpriteSheetKind::CtmSimple;
            if (w == h && (w % 2) == 0 && w >= 32) {
                cols = 2; rows = 2;
            }
        } else if (!tex.sprite_sheet.ctm_proxy_texture.empty()) {
            kind = SpriteSheetKind::CtmProxy;
        }

        if (kind != SpriteSheetKind::None) {
            tex.sprite_sheet.kind = kind;
            tex.sprite_sheet.layout = ctype;
            if ((cols > 1 || rows > 1) && (w % cols) == 0 && (h % rows) == 0) {
                tex.sprite_sheet.cols = cols;
                tex.sprite_sheet.rows = rows;
                tex.frame_width = w / cols;
                tex.frame_height = h / rows;
            }
        }
    }
}

} // namespace

std::string_view alpha_class_name(AlphaClass cls) noexcept {
    switch (cls) {
        case AlphaClass::Opaque:      return "opaque";
        case AlphaClass::Cutout:      return "cutout";
        case AlphaClass::Translucent: return "translucent";
    }
    return "opaque";
}

io::Result<DecodedTexture> decode_png_texture(
    std::string id,
    std::span<const std::uint8_t> png_bytes,
    std::string_view mcmeta_json) {
    if (png_bytes.empty()) {
        return io::make_error("Empty PNG buffer for texture: " + id);
    }
    if (png_bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return io::make_error("PNG buffer too large for texture: " + id);
    }

    // Guard against image decompression bombs (e.g. 65536x65536 = 16 GiB RGBA) BEFORE allocating pixels!
    // Allows large HD textures and tall animated strips (up to 16384 wide, 65536 tall, 64M total pixels = 256 MiB).
    constexpr int kMaxPngWidth = 16384;
    constexpr int kMaxPngHeight = 65536;
    constexpr std::uint64_t kMaxPngPixels = 16ULL * 1024ULL * 1024ULL; // 64 MiB RGBA cap per texture

    const bool is_webp =
        png_bytes.size() >= 12 &&
        std::memcmp(png_bytes.data(), "RIFF", 4) == 0 &&
        std::memcmp(png_bytes.data() + 8, "WEBP", 4) == 0;

    int w = 0;
    int h = 0;
    using RawBufPtr = std::unique_ptr<unsigned char, void(*)(void*)>;
    RawBufPtr raw(nullptr, &std::free);

    if (is_webp) {
        int info_w = 0;
        int info_h = 0;
        if (!WebPGetInfo(png_bytes.data(), png_bytes.size(), &info_w, &info_h)) {
            return io::make_error("Invalid WebP header for texture: " + id);
        }
        if (info_w <= 0 || info_h <= 0 || info_w > kMaxPngWidth || info_h > kMaxPngHeight ||
            static_cast<std::uint64_t>(info_w) * static_cast<std::uint64_t>(info_h) > kMaxPngPixels) {
            return io::make_error(
                "WebP dimensions exceed safety limits (" + std::to_string(info_w) + "x" +
                std::to_string(info_h) + ") for texture: " + id);
        }
        uint8_t* webp_rgba = WebPDecodeRGBA(png_bytes.data(), png_bytes.size(), &w, &h);
        if (webp_rgba == nullptr || w <= 0 || h <= 0 || w > kMaxPngWidth || h > kMaxPngHeight ||
            static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxPngPixels) {
            if (webp_rgba != nullptr) {
                WebPFree(webp_rgba);
            }
            return io::make_error("Failed to decode WebP texture: " + id);
        }
        raw = RawBufPtr(webp_rgba, [](void* p) { WebPFree(p); });
    } else {
        int info_w = 0;
        int info_h = 0;
        int info_comp = 0;
        if (!stbi_info_from_memory(
                png_bytes.data(),
                static_cast<int>(png_bytes.size()),
                &info_w,
                &info_h,
                &info_comp)) {
            return io::make_error("Invalid image header for texture: " + id);
        }
        if (info_w <= 0 || info_h <= 0 || info_w > kMaxPngWidth || info_h > kMaxPngHeight ||
            static_cast<std::uint64_t>(info_w) * static_cast<std::uint64_t>(info_h) > kMaxPngPixels) {
            return io::make_error(
                "Image dimensions exceed safety limits (" + std::to_string(info_w) + "x" +
                std::to_string(info_h) + ") for texture: " + id);
        }

        int channels = 0;
        unsigned char* stbi_rgba = stbi_load_from_memory(
            png_bytes.data(),
            static_cast<int>(png_bytes.size()),
            &w,
            &h,
            &channels,
            4);
        if (!stbi_rgba || w <= 0 || h <= 0 || w > kMaxPngWidth || h > kMaxPngHeight ||
            static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxPngPixels) {
            if (stbi_rgba != nullptr) {
                stbi_image_free(stbi_rgba);
            }
            return io::make_error("Failed to decode image texture: " + id);
        }
        raw = RawBufPtr(stbi_rgba, &stbi_image_free);
    }

    DecodedTexture tex;
    tex.id = std::move(id);
    tex.full_width = w;
    tex.full_height = h;
    tex.frame_width = w;
    tex.frame_height = h;

    if (!mcmeta_json.empty()) {
        try {
            const auto j = nlohmann::json::parse(mcmeta_json, nullptr, false);
            if (j.is_object() && j.contains("animation") && j["animation"].is_object()) {
                const auto& anim = j["animation"];
                tex.animation.animated = true;
                if (anim.contains("frametime") && anim["frametime"].is_number_integer()) {
                    const auto ft = anim["frametime"].get<std::int64_t>();
                    tex.animation.frame_time = static_cast<int>(std::clamp<std::int64_t>(ft, 1, 100000));
                }
                if (anim.contains("interpolate") && anim["interpolate"].is_boolean()) {
                    tex.animation.interpolate = anim["interpolate"].get<bool>();
                }

                int req_w = 0;
                int req_h = 0;
                if (anim.contains("width") && anim["width"].is_number_integer()) {
                    const auto v = anim["width"].get<std::int64_t>();
                    if (v > 0 && v <= w) req_w = static_cast<int>(v);
                }
                if (anim.contains("height") && anim["height"].is_number_integer()) {
                    const auto v = anim["height"].get<std::int64_t>();
                    if (v > 0 && v <= h) req_h = static_cast<int>(v);
                }
                if (req_w > 0 && req_h > 0) {
                    tex.frame_width = req_w;
                    tex.frame_height = req_h;
                } else if (req_w > 0 && req_h == 0) {
                    tex.frame_width = req_w;
                    tex.frame_height = (h >= req_w && (h % req_w) == 0) ? req_w : std::min(h, req_w);
                } else if (req_h > 0 && req_w == 0) {
                    tex.frame_width = w;
                    tex.frame_height = req_h;
                } else if (h > w && (h % w) == 0) {
                    // Standard Minecraft vertical strip (e.g. 16x512 -> 32 frames of 16x16)
                    tex.frame_width = w;
                    tex.frame_height = w;
                }
                tex.animation.frame_count = std::max(1, h / std::max(1, tex.frame_height));
            } else if (j.is_object()) {
                parse_sprite_sheet_mcmeta(j, w, h, tex);
            }
        } catch (...) {
            // Fall back to vertical strip if animated strip had malformed .mcmeta
            if (h > w && (h % w) == 0) {
                tex.frame_width = w;
                tex.frame_height = w;
            }
        }
    }

    const std::size_t row_bytes = static_cast<std::size_t>(tex.frame_width) * 4;
    tex.rgba_first_frame.resize(row_bytes * static_cast<std::size_t>(tex.frame_height));
    for (int y = 0; y < tex.frame_height; ++y) {
        const std::size_t src_off = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4;
        const std::size_t dst_off = static_cast<std::size_t>(y) * row_bytes;
        std::memcpy(tex.rgba_first_frame.data() + dst_off, raw.get() + src_off, row_bytes);
    }
    raw.reset();

    analyze_pixels(tex);
    return tex;
}

TextureRegistry::TextureRegistry(const AssetVfs& vfs) : vfs_(vfs) {}
TextureRegistry::~TextureRegistry() = default;

void TextureRegistry::clear_cache() {
    std::lock_guard lock(mutex_);
    cache_.clear();
    procedural_sign_count_.store(0, std::memory_order_relaxed);
    procedural_head_count_.store(0, std::memory_order_relaxed);
    procedural_banner_count_.store(0, std::memory_order_relaxed);
}

io::Result<std::shared_ptr<const DecodedTexture>> TextureRegistry::load_texture(
    std::string_view raw_texture_id) {
    const std::string tex_id = normalize_texture_id(raw_texture_id);
    {
        std::lock_guard lock(mutex_);
        if (auto it = cache_.find(tex_id); it != cache_.end()) {
            return it->second;
        }
    }

    std::string png_path = resource_location_to_vfs_path(tex_id, "assets", "textures", ".png");
    auto png_bytes = vfs_.read_bytes(png_path);
    if (!png_bytes) {
        // Legacy 1.12-ported mods occasionally reference `<ns>:blocks/<name>` while the PNG lives under `block/`
        if (const auto pos = tex_id.find(":blocks/"); pos != std::string::npos) {
            const std::string modern_id = tex_id.substr(0, pos) + ":block/" + tex_id.substr(pos + 8);
            const std::string modern_path = resource_location_to_vfs_path(modern_id, "assets", "textures", ".png");
            if (auto fb_bytes = vfs_.read_bytes(modern_path)) {
                png_path = modern_path;
                png_bytes = std::move(fb_bytes);
            }
        }
    }
    if (!png_bytes) {
        return png_bytes.error();
    }

    std::string mcmeta_text;
    const std::string mcmeta_path = png_path + ".mcmeta";
    if (vfs_.exists(mcmeta_path)) {
        if (auto meta_res = vfs_.read_string(mcmeta_path)) {
            mcmeta_text = std::move(meta_res.value());
        }
    }

    auto decoded = decode_png_texture(tex_id, png_bytes.value(), mcmeta_text);
    if (!decoded) {
        return decoded.error();
    }

    auto ptr = std::make_shared<const DecodedTexture>(std::move(decoded.value()));
    std::lock_guard lock(mutex_);
    // Soft cap on cached non-procedural textures (~512 MiB) so browsing giant HD resource packs cannot OOM.
    // Procedural mmep:* textures (signs/heads/banners) are never evicted here; callers hold shared_ptr anyway.
    constexpr std::size_t kMaxCachedBytes = 512ULL * 1024ULL * 1024ULL;
    std::size_t total_bytes = 0;
    for (const auto& [k, v] : cache_) {
        if (v) total_bytes += v->rgba_first_frame.size();
    }
    if (total_bytes + ptr->rgba_first_frame.size() > kMaxCachedBytes) {
        for (auto it = cache_.begin();
             it != cache_.end() && total_bytes + ptr->rgba_first_frame.size() > kMaxCachedBytes; ) {
            if (!it->first.starts_with("mmep:")) {
                if (it->second) {
                    total_bytes -= it->second->rgba_first_frame.size();
                }
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
    cache_.emplace(tex_id, ptr);
    return ptr;
}

io::Result<std::shared_ptr<const DecodedTexture>> TextureRegistry::load_texture_tile(
    std::string_view raw_texture_id,
    int tile_x,
    int tile_y) {
    const std::string tex_id = normalize_texture_id(raw_texture_id);
    auto base_res = load_texture(tex_id);
    if (!base_res) {
        return base_res.error();
    }
    const auto& base = *base_res.value();
    const int cols = std::max(1, base.sprite_sheet.cols);
    const int rows = std::max(1, base.sprite_sheet.rows);
    const int tx = std::clamp(tile_x, 0, cols - 1);
    const int ty = std::clamp(tile_y, 0, rows - 1);
    if (tx == 0 && ty == 0) {
        return base_res;
    }

    const std::string tile_key = "mmep:tile/" + tex_id + "#" + std::to_string(tx) + "_" + std::to_string(ty);
    if (auto existing = find_cached_texture(tile_key)) {
        return existing;
    }

    const std::string png_path = resource_location_to_vfs_path(tex_id, "assets", "textures", ".png");
    auto png_bytes = vfs_.read_bytes(png_path);
    if (!png_bytes) {
        return base_res;
    }

    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* stbi_rgba = stbi_load_from_memory(
        png_bytes.value().data(),
        static_cast<int>(png_bytes.value().size()),
        &w,
        &h,
        &channels,
        4);
    if (!stbi_rgba || w <= 0 || h <= 0) {
        if (stbi_rgba) stbi_image_free(stbi_rgba);
        return base_res;
    }
    std::unique_ptr<unsigned char, void(*)(void*)> raw_guard(stbi_rgba, &stbi_image_free);

    const int tw = w / cols;
    const int th = h / rows;
    if (tw <= 0 || th <= 0 || (tx + 1) * tw > w || (ty + 1) * th > h) {
        return base_res;
    }

    std::vector<std::uint8_t> tile_rgba(static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL);
    const std::size_t row_bytes = static_cast<std::size_t>(tw) * 4ULL;
    for (int y = 0; y < th; ++y) {
        const std::size_t src_off =
            (static_cast<std::size_t>(ty * th + y) * static_cast<std::size_t>(w) +
             static_cast<std::size_t>(tx * tw)) * 4ULL;
        const std::size_t dst_off = static_cast<std::size_t>(y) * row_bytes;
        std::memcpy(tile_rgba.data() + dst_off, stbi_rgba + src_off, row_bytes);
    }

    return register_procedural_texture(tile_key, tw, th, std::move(tile_rgba));
}

io::Result<std::shared_ptr<const DecodedTexture>> TextureRegistry::load_quadrant_tile(
    std::string_view raw_base_id,
    std::string_view raw_sheet_id,
    int sheet_cols,
    int sheet_rows,
    std::array<std::pair<int, int>, 4> quad_tiles,
    std::string_view cache_tag) {
    const std::string base_id = normalize_texture_id(raw_base_id);
    const std::string sheet_id = normalize_texture_id(raw_sheet_id);
    const std::string qkey = "mmep:qtile/" + base_id + "#" + std::string(cache_tag);
    if (auto existing = find_cached_texture(qkey)) {
        return existing;
    }

    auto base_res = load_texture(base_id);
    if (!base_res) {
        return base_res.error();
    }
    const int cols = std::max(1, sheet_cols);
    const int rows = std::max(1, sheet_rows);

    const std::string sheet_png_path = resource_location_to_vfs_path(sheet_id, "assets", "textures", ".png");
    auto sheet_bytes = vfs_.read_bytes(sheet_png_path);
    if (!sheet_bytes) {
        return base_res;
    }

    int sw = 0, sh = 0, sch = 0;
    unsigned char* sheet_rgba = stbi_load_from_memory(
        sheet_bytes.value().data(),
        static_cast<int>(sheet_bytes.value().size()),
        &sw,
        &sh,
        &sch,
        4);
    if (!sheet_rgba || sw <= 0 || sh <= 0 || (sw % cols) != 0 || (sh % rows) != 0) {
        if (sheet_rgba) stbi_image_free(sheet_rgba);
        return base_res;
    }
    std::unique_ptr<unsigned char, void(*)(void*)> sheet_guard(sheet_rgba, &stbi_image_free);

    const int tw = sw / cols;
    const int th = sh / rows;
    if (tw < 2 || th < 2 || (tw % 2) != 0 || (th % 2) != 0) {
        return base_res;
    }
    const int hw = tw / 2;
    const int hh = th / 2;

    const auto& base = *base_res.value();
    const bool base_matches = (base.frame_width == tw && base.frame_height == th &&
                               base.rgba_first_frame.size() >= static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL);

    std::vector<std::uint8_t> out_rgba(static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL, 255);
    // Quadrants: 0=TL (0,0), 1=TR (hw,0), 2=BL (0,hh), 3=BR (hw,hh)
    const std::array<std::pair<int, int>, 4> q_offsets = {{{0, 0}, {hw, 0}, {0, hh}, {hw, hh}}};
    for (std::size_t qi = 0; qi < 4; ++qi) {
        const int ox = q_offsets[qi].first;
        const int oy = q_offsets[qi].second;
        const int tx = quad_tiles[qi].first;
        const int ty = quad_tiles[qi].second;
        const bool use_base = (tx < 0 || ty < 0) && base_matches;

        const int clamped_tx = std::clamp(tx, 0, cols - 1);
        const int clamped_ty = std::clamp(ty, 0, rows - 1);
        for (int y = 0; y < hh; ++y) {
            const int dy = oy + y;
            const std::size_t dst_off =
                (static_cast<std::size_t>(dy) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(ox)) * 4ULL;
            if (use_base) {
                const std::size_t src_off =
                    (static_cast<std::size_t>(dy) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(ox)) * 4ULL;
                std::memcpy(out_rgba.data() + dst_off, base.rgba_first_frame.data() + src_off,
                            static_cast<std::size_t>(hw) * 4ULL);
            } else {
                const int sx = clamped_tx * tw + ox;
                const int sy = clamped_ty * th + oy;
                const std::size_t src_off =
                    (static_cast<std::size_t>(sy) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(sx)) * 4ULL;
                std::memcpy(out_rgba.data() + dst_off, sheet_rgba + src_off,
                            static_cast<std::size_t>(hw) * 4ULL);
            }
        }
    }

    return register_procedural_texture(qkey, tw, th, std::move(out_rgba));
}

std::shared_ptr<const DecodedTexture> TextureRegistry::find_cached_texture(
    std::string_view raw_texture_id) const {
    const std::string tex_id = normalize_texture_id(raw_texture_id);
    std::lock_guard lock(mutex_);
    if (auto it = cache_.find(tex_id); it != cache_.end()) {
        return it->second;
    }
    return nullptr;
}

std::shared_ptr<const DecodedTexture> TextureRegistry::register_procedural_texture(
    std::string_view raw_texture_id,
    int width,
    int height,
    std::vector<std::uint8_t> rgba,
    std::optional<AlphaClass> forced_alpha) {
    const std::string tex_id = normalize_texture_id(raw_texture_id);
    {
        std::lock_guard lock(mutex_);
        if (auto it = cache_.find(tex_id); it != cache_.end()) {
            return it->second;
        }
    }
    DecodedTexture tex;
    tex.id = tex_id;
    tex.full_width = width;
    tex.full_height = height;
    tex.frame_width = width;
    tex.frame_height = height;
    tex.rgba_first_frame = std::move(rgba);
    analyze_pixels(tex);
    if (forced_alpha.has_value()) {
        tex.alpha_class = *forced_alpha;
    }
    auto ptr = std::make_shared<const DecodedTexture>(std::move(tex));
    std::lock_guard lock(mutex_);
    auto [it, inserted] = cache_.emplace(tex_id, ptr);
    return it->second;
}

std::size_t TextureRegistry::cached_count() const {
    std::lock_guard lock(mutex_);
    return cache_.size();
}

} // namespace mmep::assets
