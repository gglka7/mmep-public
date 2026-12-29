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
    if (tex.frame_width <= 0 || tex.frame_height <= 0) {
        return;
    }
    const std::uint64_t pixel_count_u64 =
        static_cast<std::uint64_t>(tex.frame_width) * static_cast<std::uint64_t>(tex.frame_height);
    if (pixel_count_u64 == 0 || pixel_count_u64 > tex.rgba_first_frame.size() / 4ULL) {
        return;
    }
    const std::size_t pixel_count = static_cast<std::size_t>(pixel_count_u64);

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
    for (unsigned char ch : sv) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch + ('a' - 'A')));
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

constexpr int kMaxPngWidth = 16384;
constexpr int kMaxPngHeight = 65536;
constexpr std::uint64_t kMaxPngPixels = 16ULL * 1024ULL * 1024ULL; // 64 MiB RGBA cap per texture

using RawImagePtr = std::unique_ptr<unsigned char, void(*)(void*)>;

io::Result<RawImagePtr> decode_rgba_image_bounded(
    std::string_view id,
    std::span<const std::uint8_t> image_bytes,
    int& out_w,
    int& out_h) {
    out_w = 0;
    out_h = 0;
    if (image_bytes.empty()) {
        return io::make_error("Empty image buffer for texture: " + std::string(id));
    }
    if (image_bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return io::make_error("Image buffer too large for texture: " + std::string(id));
    }

    const bool is_webp =
        image_bytes.size() >= 12 &&
        std::memcmp(image_bytes.data(), "RIFF", 4) == 0 &&
        std::memcmp(image_bytes.data() + 8, "WEBP", 4) == 0;

    int w = 0;
    int h = 0;
    if (is_webp) {
        int info_w = 0;
        int info_h = 0;
        if (!WebPGetInfo(image_bytes.data(), image_bytes.size(), &info_w, &info_h)) {
            return io::make_error("Invalid WebP header for texture: " + std::string(id));
        }
        if (info_w <= 0 || info_h <= 0 || info_w > kMaxPngWidth || info_h > kMaxPngHeight ||
            static_cast<std::uint64_t>(info_w) * static_cast<std::uint64_t>(info_h) > kMaxPngPixels) {
            return io::make_error(
                "WebP dimensions exceed safety limits (" + std::to_string(info_w) + "x" +
                std::to_string(info_h) + ") for texture: " + std::string(id));
        }
        uint8_t* webp_rgba = WebPDecodeRGBA(image_bytes.data(), image_bytes.size(), &w, &h);
        if (webp_rgba == nullptr || w <= 0 || h <= 0 || w > kMaxPngWidth || h > kMaxPngHeight ||
            static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxPngPixels) {
            if (webp_rgba != nullptr) {
                WebPFree(webp_rgba);
            }
            return io::make_error("Failed to decode WebP texture: " + std::string(id));
        }
        out_w = w;
        out_h = h;
        return RawImagePtr(webp_rgba, [](void* p) { WebPFree(p); });
    }

    int info_w = 0;
    int info_h = 0;
    int info_comp = 0;
    if (!stbi_info_from_memory(
            image_bytes.data(),
            static_cast<int>(image_bytes.size()),
            &info_w,
            &info_h,
            &info_comp)) {
        return io::make_error("Invalid image header for texture: " + std::string(id));
    }
    if (info_w <= 0 || info_h <= 0 || info_w > kMaxPngWidth || info_h > kMaxPngHeight ||
        static_cast<std::uint64_t>(info_w) * static_cast<std::uint64_t>(info_h) > kMaxPngPixels) {
        return io::make_error(
            "Image dimensions exceed safety limits (" + std::to_string(info_w) + "x" +
            std::to_string(info_h) + ") for texture: " + std::string(id));
    }

    int channels = 0;
    unsigned char* stbi_rgba = stbi_load_from_memory(
        image_bytes.data(),
        static_cast<int>(image_bytes.size()),
        &w,
        &h,
        &channels,
        4);
    if (!stbi_rgba || w <= 0 || h <= 0 || w > kMaxPngWidth || h > kMaxPngHeight ||
        static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxPngPixels) {
        if (stbi_rgba != nullptr) {
            stbi_image_free(stbi_rgba);
        }
        return io::make_error("Failed to decode image texture: " + std::string(id));
    }
    out_w = w;
    out_h = h;
    return RawImagePtr(stbi_rgba, &stbi_image_free);
}

io::Result<std::vector<std::uint8_t>> read_texture_bytes_with_fallback(
    const AssetVfs& vfs,
    const std::string& tex_id,
    std::string* out_resolved_path = nullptr) {
    std::string png_path = resource_location_to_vfs_path(tex_id, "assets", "textures", ".png");
    auto png_bytes = vfs.read_bytes(png_path);
    if (!png_bytes) {
        // Legacy 1.12-ported mods occasionally reference `<ns>:blocks/<name>` while the PNG lives under `block/`
        if (const auto pos = tex_id.find(":blocks/"); pos != std::string::npos) {
            const std::string modern_id = tex_id.substr(0, pos) + ":block/" + tex_id.substr(pos + 8);
            const std::string modern_path = resource_location_to_vfs_path(modern_id, "assets", "textures", ".png");
            if (auto fb_bytes = vfs.read_bytes(modern_path)) {
                png_path = modern_path;
                png_bytes = std::move(fb_bytes);
            }
        }
    }
    if (png_bytes && out_resolved_path != nullptr) {
        *out_resolved_path = std::move(png_path);
    }
    return png_bytes;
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
        int extra_width = 0;
        int extra_height = 0;
        if (cj.contains("extra") && cj["extra"].is_object()) {
            const auto& ex = cj["extra"];
            if (ex.contains("size") && ex["size"].is_number_integer()) {
                extra_size = static_cast<int>(std::clamp<std::int64_t>(ex["size"].get<std::int64_t>(), 1, 16));
            }
            if (ex.contains("width") && ex["width"].is_number_integer()) {
                extra_width = static_cast<int>(std::clamp<std::int64_t>(ex["width"].get<std::int64_t>(), 1, 16));
            }
            if (ex.contains("height") && ex["height"].is_number_integer()) {
                extra_height = static_cast<int>(std::clamp<std::int64_t>(ex["height"].get<std::int64_t>(), 1, 16));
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
            if ((extra_width > 0 || extra_height > 0) &&
                (extra_width != extra_height || extra_size == 0)) {
                const int rw = (extra_width > 0) ? extra_width : std::max(1, extra_size);
                const int rh = (extra_height > 0) ? extra_height : std::max(1, extra_size);
                if ((w % rw) == 0 && (h % rh) == 0) {
                    cols = rw;
                    rows = rh;
                }
            }
            if (cols == 1 && rows == 1) {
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
            }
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
    int w = 0;
    int h = 0;
    auto raw_res = decode_rgba_image_bounded(id, png_bytes, w, h);
    if (!raw_res) {
        return raw_res.error();
    }
    RawImagePtr raw = std::move(raw_res.value());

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
            }
            // Also parse CTM / Fusion metadata even when `animation` is present (e.g. animated CTM/Fusion blocks).
            if (j.is_object()) {
                parse_sprite_sheet_mcmeta(j, tex.frame_width, tex.frame_height, tex);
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

    std::string png_path;
    auto png_bytes = read_texture_bytes_with_fallback(vfs_, tex_id, &png_path);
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
    // Count ONLY non-procedural bytes here so procedural mmep:* entries cannot trigger disk-cache thrashing.
    constexpr std::size_t kMaxDiskCachedBytes = 512ULL * 1024ULL * 1024ULL;
    std::size_t disk_bytes = 0;
    for (const auto& [k, v] : cache_) {
        if (v && !k.starts_with("mmep:")) {
            disk_bytes += v->rgba_first_frame.size();
        }
    }
    if (disk_bytes + ptr->rgba_first_frame.size() > kMaxDiskCachedBytes) {
        for (auto it = cache_.begin();
             it != cache_.end() && disk_bytes + ptr->rgba_first_frame.size() > kMaxDiskCachedBytes; ) {
            if (!it->first.starts_with("mmep:")) {
                if (it->second) {
                    disk_bytes -= it->second->rgba_first_frame.size();
                }
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
    auto [it, inserted] = cache_.emplace(tex_id, std::move(ptr));
    (void)inserted;
    return it->second;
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

    auto png_bytes = read_texture_bytes_with_fallback(vfs_, tex_id);
    if (!png_bytes) {
        return base_res;
    }

    int w = 0;
    int h = 0;
    auto raw_res = decode_rgba_image_bounded(tex_id, png_bytes.value(), w, h);
    if (!raw_res) {
        return base_res;
    }
    const RawImagePtr raw_guard = std::move(raw_res.value());
    const unsigned char* stbi_rgba = raw_guard.get();

    // Respect first animation frame height when both animation and sprite_sheet are present
    const int src_w = std::min(w, std::max(1, base.frame_width * cols));
    const int src_h = std::min(h, std::max(1, base.frame_height * rows));
    const int tw = src_w / cols;
    const int th = src_h / rows;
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

    auto reg = register_procedural_texture(tile_key, tw, th, std::move(tile_rgba));
    return reg ? io::Result<std::shared_ptr<const DecodedTexture>>(std::move(reg)) : base_res;
}

io::Result<std::shared_ptr<const DecodedTexture>> TextureRegistry::load_grid_tile(
    std::string_view raw_sheet_id,
    int cols,
    int rows,
    int tile_x,
    int tile_y) {
    const std::string sheet_id = normalize_texture_id(raw_sheet_id);
    const int c = std::clamp(cols, 1, 64);
    const int r = std::clamp(rows, 1, 64);
    const int tx = std::clamp(tile_x, 0, c - 1);
    const int ty = std::clamp(tile_y, 0, r - 1);

    const std::string tile_key = "mmep:tile/" + sheet_id + "#g" +
                                 std::to_string(c) + "x" + std::to_string(r) + "_" +
                                 std::to_string(tx) + "_" + std::to_string(ty);
    if (auto existing = find_cached_texture(tile_key)) {
        return existing;
    }

    auto png_bytes = read_texture_bytes_with_fallback(vfs_, sheet_id);
    if (!png_bytes) {
        return png_bytes.error();
    }

    int w = 0;
    int h = 0;
    auto raw_res = decode_rgba_image_bounded(sheet_id, png_bytes.value(), w, h);
    if (!raw_res) {
        return raw_res.error();
    }
    const RawImagePtr raw_guard = std::move(raw_res.value());
    const unsigned char* rgba = raw_guard.get();

    if (w <= 0 || h <= 0 || (w % c) != 0 || (h % r) != 0) {
        return io::make_error("Grid dimensions do not divide sheet texture cleanly: " + sheet_id);
    }
    const int tw = w / c;
    const int th = h / r;
    if (tw <= 0 || th <= 0 || (tx + 1) * tw > w || (ty + 1) * th > h) {
        return io::make_error("Invalid grid tile coordinates for sheet texture: " + sheet_id);
    }

    std::vector<std::uint8_t> tile_rgba(
        static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL);
    const std::size_t row_bytes = static_cast<std::size_t>(tw) * 4ULL;
    for (int y = 0; y < th; ++y) {
        const std::size_t src_off =
            (static_cast<std::size_t>(ty * th + y) * static_cast<std::size_t>(w) +
             static_cast<std::size_t>(tx * tw)) * 4ULL;
        const std::size_t dst_off = static_cast<std::size_t>(y) * row_bytes;
        std::memcpy(tile_rgba.data() + dst_off, rgba + src_off, row_bytes);
    }

    auto reg = register_procedural_texture(tile_key, tw, th, std::move(tile_rgba));
    if (!reg) {
        return io::make_error("Failed to register grid tile texture: " + tile_key);
    }
    return reg;
}

io::Result<std::shared_ptr<const DecodedTexture>> TextureRegistry::load_multi_quadrant_tile(
    std::array<std::string_view, 4> quad_texture_ids,
    std::string_view cache_tag) {
    std::array<std::string, 4> norm_ids;
    for (std::size_t i = 0; i < 4; ++i) {
        norm_ids[i] = normalize_texture_id(quad_texture_ids[i]);
    }
    if (norm_ids[0] == norm_ids[1] && norm_ids[0] == norm_ids[2] && norm_ids[0] == norm_ids[3]) {
        return load_texture(norm_ids[0]);
    }

    std::string sig = norm_ids[0] + "|" + norm_ids[1] + "|" + norm_ids[2] + "|" + norm_ids[3];
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char ch : sig) {
        h ^= static_cast<std::uint64_t>(ch);
        h *= 1099511628211ULL;
    }
    char hexbuf[17];
    std::snprintf(hexbuf, sizeof(hexbuf), "%016llx", static_cast<unsigned long long>(h));
    std::string qkey = "mmep:qtile/multi#";
    qkey.append(cache_tag);
    qkey.push_back('@');
    qkey.append(hexbuf);
    if (auto existing = find_cached_texture(qkey)) {
        return existing;
    }

    std::array<std::shared_ptr<const DecodedTexture>, 4> decs{};
    int tw = 0;
    int th = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        auto r = load_texture(norm_ids[i]);
        if (!r) {
            return r.error();
        }
        decs[i] = r.value();
        if (tw == 0 && decs[i]->frame_width >= 2 && decs[i]->frame_height >= 2) {
            tw = decs[i]->frame_width;
            th = decs[i]->frame_height;
        }
    }
    if (tw < 2 || th < 2 || (tw % 2) != 0 || (th % 2) != 0) {
        return decs[0];
    }
    const int hw = tw / 2;
    const int hh = th / 2;
    std::vector<std::uint8_t> out_rgba(
        static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL, 255);
    const std::array<std::pair<int, int>, 4> q_offsets = {{{0, 0}, {hw, 0}, {0, hh}, {hw, hh}}};
    for (std::size_t qi = 0; qi < 4; ++qi) {
        const auto& src = *decs[qi];
        const int sw = src.frame_width;
        const int sh = src.frame_height;
        if (sw <= 0 || sh <= 0 ||
            src.rgba_first_frame.size() < static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh) * 4ULL) {
            return decs[0];
        }
        const int ox = q_offsets[qi].first;
        const int oy = q_offsets[qi].second;
        for (int y = 0; y < hh; ++y) {
            const int dy = oy + y;
            const std::size_t dst_row =
                (static_cast<std::size_t>(dy) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(ox)) * 4ULL;
            if (sw == tw && sh == th) {
                std::memcpy(out_rgba.data() + dst_row, src.rgba_first_frame.data() + dst_row,
                            static_cast<std::size_t>(hw) * 4ULL);
            } else {
                const int sy = std::clamp((dy * sh) / th, 0, sh - 1);
                for (int x = 0; x < hw; ++x) {
                    const int dx = ox + x;
                    const int sx = std::clamp((dx * sw) / tw, 0, sw - 1);
                    const std::size_t s_off =
                        (static_cast<std::size_t>(sy) * static_cast<std::size_t>(sw) +
                         static_cast<std::size_t>(sx)) * 4ULL;
                    std::memcpy(out_rgba.data() + dst_row + static_cast<std::size_t>(x) * 4ULL,
                                src.rgba_first_frame.data() + s_off, 4ULL);
                }
            }
        }
    }

    auto reg = register_procedural_texture(qkey, tw, th, std::move(out_rgba));
    return reg ? io::Result<std::shared_ptr<const DecodedTexture>>(std::move(reg))
               : io::Result<std::shared_ptr<const DecodedTexture>>(decs[0]);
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
    const int cols = std::max(1, sheet_cols);
    const int rows = std::max(1, sheet_rows);

    // Include sheet_id, grid dimensions, and all 4 quadrant coordinates via a 64-bit FNV-1a hash
    // so distinct sheets/layouts never collide while preserving the bounded "mmep:qtile/<base>#<tag>" prefix.
    std::string qsig = sheet_id + "|" + std::to_string(cols) + "x" + std::to_string(rows) + "|";
    for (std::size_t qi = 0; qi < 4; ++qi) {
        if (qi > 0) qsig.push_back(';');
        qsig += std::to_string(quad_tiles[qi].first) + "," + std::to_string(quad_tiles[qi].second);
    }
    std::uint64_t qh = 14695981039346656037ULL;
    for (unsigned char ch : qsig) {
        qh ^= static_cast<std::uint64_t>(ch);
        qh *= 1099511628211ULL;
    }
    char qhex[17];
    std::snprintf(qhex, sizeof(qhex), "%016llx", static_cast<unsigned long long>(qh));
    std::string qkey = "mmep:qtile/" + base_id + "#";
    qkey.append(cache_tag);
    qkey.push_back('@');
    qkey.append(qhex);
    if (auto existing = find_cached_texture(qkey)) {
        return existing;
    }

    auto base_res = load_texture(base_id);
    if (!base_res) {
        return base_res.error();
    }

    auto sheet_bytes = read_texture_bytes_with_fallback(vfs_, sheet_id);
    if (!sheet_bytes) {
        return base_res;
    }

    int sw = 0, sh = 0;
    auto sheet_res = decode_rgba_image_bounded(sheet_id, sheet_bytes.value(), sw, sh);
    if (!sheet_res) {
        return base_res;
    }
    const RawImagePtr sheet_guard = std::move(sheet_res.value());
    const unsigned char* sheet_rgba = sheet_guard.get();
    if (sw <= 0 || sh <= 0 || (sw % cols) != 0 || (sh % rows) != 0) {
        return base_res;
    }

    const int tw = sw / cols;
    const int th = sh / rows;
    if (tw < 2 || th < 2 || (tw % 2) != 0 || (th % 2) != 0) {
        return base_res;
    }
    const int hw = tw / 2;
    const int hh = th / 2;

    const auto& base = *base_res.value();
    const bool base_has_pixels =
        base.frame_width > 0 && base.frame_height > 0 &&
        base.rgba_first_frame.size() >=
            static_cast<std::size_t>(base.frame_width) * static_cast<std::size_t>(base.frame_height) * 4ULL;
    const bool base_matches = base_has_pixels && base.frame_width == tw && base.frame_height == th;

    std::vector<std::uint8_t> out_rgba(static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4ULL, 255);
    // Quadrants: 0=TL (0,0), 1=TR (hw,0), 2=BL (0,hh), 3=BR (hw,hh)
    const std::array<std::pair<int, int>, 4> q_offsets = {{{0, 0}, {hw, 0}, {0, hh}, {hw, hh}}};
    for (std::size_t qi = 0; qi < 4; ++qi) {
        const int ox = q_offsets[qi].first;
        const int oy = q_offsets[qi].second;
        const int tx = quad_tiles[qi].first;
        const int ty = quad_tiles[qi].second;
        const bool want_base = (tx < 0 || ty < 0);
        if (want_base && !base_has_pixels) {
            return base_res;
        }

        const int clamped_tx = std::clamp(tx, 0, cols - 1);
        const int clamped_ty = std::clamp(ty, 0, rows - 1);
        for (int y = 0; y < hh; ++y) {
            const int dy = oy + y;
            const std::size_t dst_off =
                (static_cast<std::size_t>(dy) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(ox)) * 4ULL;
            if (want_base && base_matches) {
                const std::size_t src_off =
                    (static_cast<std::size_t>(dy) * static_cast<std::size_t>(tw) + static_cast<std::size_t>(ox)) * 4ULL;
                std::memcpy(out_rgba.data() + dst_off, base.rgba_first_frame.data() + src_off,
                            static_cast<std::size_t>(hw) * 4ULL);
            } else if (want_base) {
                // Resample base quadrant nearest-neighbor when base pack resolution differs from CTM sheet
                const int by = std::clamp((dy * base.frame_height) / th, 0, base.frame_height - 1);
                for (int x = 0; x < hw; ++x) {
                    const int dx = ox + x;
                    const int bx = std::clamp((dx * base.frame_width) / tw, 0, base.frame_width - 1);
                    const std::size_t s_off =
                        (static_cast<std::size_t>(by) * static_cast<std::size_t>(base.frame_width) +
                         static_cast<std::size_t>(bx)) * 4ULL;
                    const std::size_t d_off = dst_off + static_cast<std::size_t>(x) * 4ULL;
                    std::memcpy(out_rgba.data() + d_off, base.rgba_first_frame.data() + s_off, 4ULL);
                }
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

    auto reg = register_procedural_texture(qkey, tw, th, std::move(out_rgba));
    return reg ? io::Result<std::shared_ptr<const DecodedTexture>>(std::move(reg)) : base_res;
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
    std::optional<AlphaClass> forced_alpha,
    bool* out_inserted) {
    if (out_inserted != nullptr) {
        *out_inserted = false;
    }
    if (width <= 0 || height <= 0 || width > kMaxPngWidth || height > kMaxPngHeight ||
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) > kMaxPngPixels) {
        return nullptr;
    }
    const std::size_t req_bytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4ULL;
    if (rgba.size() < req_bytes) {
        return nullptr;
    }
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
    // Bound procedural cache memory (256 MiB for reproducible tile/qtile entries, 256 MiB hard safety cap overall)
    // so HD CTM/Fusion sheets cannot grow unboundedly; callers already hold shared_ptr<const DecodedTexture>.
    constexpr std::size_t kMaxTileProceduralBytes = 256ULL * 1024ULL * 1024ULL;
    constexpr std::size_t kMaxAllProceduralBytes = 512ULL * 1024ULL * 1024ULL;
    auto is_evictable_tile_key = [](std::string_view k) noexcept {
        return k.starts_with("mmep:tile/") || k.starts_with("mmep:qtile/");
    };
    std::size_t tile_bytes = 0;
    std::size_t all_proc_bytes = 0;
    for (const auto& [k, v] : cache_) {
        if (!v || !k.starts_with("mmep:")) continue;
        const std::size_t sz = v->rgba_first_frame.size();
        all_proc_bytes += sz;
        if (is_evictable_tile_key(k)) {
            tile_bytes += sz;
        }
    }
    if (is_evictable_tile_key(tex_id) && tile_bytes + ptr->rgba_first_frame.size() > kMaxTileProceduralBytes) {
        for (auto it = cache_.begin();
             it != cache_.end() && tile_bytes + ptr->rgba_first_frame.size() > kMaxTileProceduralBytes; ) {
            if (is_evictable_tile_key(it->first)) {
                const std::size_t sz = it->second ? it->second->rgba_first_frame.size() : 0;
                tile_bytes -= sz;
                all_proc_bytes -= sz;
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (all_proc_bytes + ptr->rgba_first_frame.size() > kMaxAllProceduralBytes) {
        for (auto it = cache_.begin();
             it != cache_.end() && all_proc_bytes + ptr->rgba_first_frame.size() > kMaxAllProceduralBytes; ) {
            if (it->first.starts_with("mmep:")) {
                if (it->second) {
                    all_proc_bytes -= it->second->rgba_first_frame.size();
                }
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
    auto [it, inserted] = cache_.emplace(tex_id, std::move(ptr));
    if (out_inserted != nullptr) {
        *out_inserted = inserted;
    }
    return it->second;
}

std::size_t TextureRegistry::cached_count() const {
    std::lock_guard lock(mutex_);
    return cache_.size();
}

} // namespace mmep::assets
