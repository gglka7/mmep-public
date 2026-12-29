// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mesher/world_mesher.hpp"
#include "mesher_extras.hpp"
#include "mmep/assets/block_visuals.hpp"
#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>

namespace mmep::mesher {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kInv16 = 1.0f / 16.0f;
constexpr float kOverlayEpsilon = 0.001f;

using Vec3 = std::array<float, 3>;
using Vec2 = std::array<float, 2>;

struct BannerPatternLayer {
    std::string pattern_name;
    std::string color_name;
};

std::string_view dye_id_to_color_name(int dye_id) noexcept {
    static constexpr std::array<std::string_view, 16> kDyes = {
        "white", "orange", "magenta", "light_blue",
        "yellow", "lime", "pink", "gray",
        "light_gray", "cyan", "purple", "blue",
        "brown", "green", "red", "black",
    };
    if (dye_id >= 0 && dye_id < 16) {
        return kDyes[static_cast<std::size_t>(dye_id)];
    }
    return "white";
}

std::array<std::uint8_t, 4> dye_color_rgba(std::string_view c) noexcept {
    if (c == "white")      return {249, 255, 254, 255};
    if (c == "orange")     return {249, 128, 29, 255};
    if (c == "magenta")    return {199, 78, 189, 255};
    if (c == "light_blue") return {58, 179, 218, 255};
    if (c == "yellow")     return {254, 216, 61, 255};
    if (c == "lime")       return {128, 199, 31, 255};
    if (c == "pink")       return {243, 139, 170, 255};
    if (c == "gray")       return {71, 79, 82, 255};
    if (c == "light_gray") return {157, 157, 151, 255};
    if (c == "cyan")       return {22, 156, 156, 255};
    if (c == "purple")     return {137, 50, 184, 255};
    if (c == "blue")       return {60, 68, 170, 255};
    if (c == "brown")      return {131, 84, 50, 255};
    if (c == "green")      return {94, 124, 22, 255};
    if (c == "red")        return {176, 46, 38, 255};
    if (c == "black")      return {29, 29, 33, 255};
    return {240, 240, 240, 255};
}

std::string normalize_banner_pattern_name(std::string_view raw) {
    if (raw.starts_with("minecraft:")) {
        raw.remove_prefix(10);
    }
    struct CodeMap { std::string_view code; std::string_view name; };
    static constexpr CodeMap kCodes[] = {
        {"b",   "base"},
        {"bs",  "stripe_bottom"},
        {"ts",  "stripe_top"},
        {"ls",  "stripe_left"},
        {"rs",  "stripe_right"},
        {"cs",  "stripe_center"},
        {"ms",  "stripe_middle"},
        {"drs", "stripe_downright"},
        {"dls", "stripe_downleft"},
        {"ss",  "small_stripes"},
        {"cr",  "cross"},
        {"sc",  "straight_cross"},
        {"ld",  "diagonal_left"},
        {"rud", "diagonal_right"},
        {"lud", "diagonal_up_left"},
        {"rd",  "diagonal_up_right"},
        {"vh",  "half_vertical"},
        {"vhr", "half_vertical_right"},
        {"hh",  "half_horizontal"},
        {"hhb", "half_horizontal_bottom"},
        {"bl",  "square_bottom_left"},
        {"br",  "square_bottom_right"},
        {"tl",  "square_top_left"},
        {"tr",  "square_top_right"},
        {"bt",  "triangle_bottom"},
        {"tt",  "triangle_top"},
        {"bts", "triangles_bottom"},
        {"tts", "triangles_top"},
        {"mc",  "circle"},
        {"mr",  "rhombus"},
        {"bo",  "border"},
        {"cbo", "curly_border"},
        {"bri", "bricks"},
        {"gra", "gradient"},
        {"gru", "gradient_up"},
        {"cre", "creeper"},
        {"sku", "skull"},
        {"flo", "flower"},
        {"moj", "mojang"},
        {"glb", "globe"},
        {"pig", "piglin"},
        {"flw", "flow"},
        {"gus", "guster"},
    };
    for (const auto& m : kCodes) {
        if (raw == m.code) {
            return std::string(m.name);
        }
    }
    return std::string(raw);
}

std::vector<BannerPatternLayer> decode_banner_patterns_from_nbt(const world::RawBlockEntity& be) {
    std::vector<BannerPatternLayer> layers;
    if (be.raw_nbt.empty()) {
        return layers;
    }
    auto parsed = nbt::parse_nbt_raw(be.raw_nbt);
    if (!parsed) {
        return layers;
    }
    const auto* comp = parsed.value().tag.as_compound();
    if (comp == nullptr) {
        return layers;
    }

    constexpr std::size_t kMaxLayers = 24;
    // MC 1.20.5+ / 1.21.x / 26.x: "patterns" list of { pattern: string|{asset_id}, color: string }
    if (const auto* modern = comp->get_list("patterns")) {
        for (const auto& item : modern->items) {
            if (layers.size() >= kMaxLayers) break;
            const auto* entry = item.as_compound();
            if (entry == nullptr) continue;
            std::string pat;
            if (const auto* ps = entry->get_string("pattern")) {
                pat = *ps;
            } else if (const auto* pc = entry->get_compound("pattern")) {
                if (const auto* aid = pc->get_string("asset_id")) {
                    pat = *aid;
                }
            }
            if (pat.empty()) continue;
            std::string col = "white";
            if (const auto* cs = entry->get_string("color"); cs != nullptr && !cs->empty()) {
                col = *cs;
            } else if (auto ci = entry->get_int("color")) {
                col = std::string(dye_id_to_color_name(*ci));
            }
            layers.push_back(BannerPatternLayer{normalize_banner_pattern_name(pat), std::move(col)});
        }
    }
    // MC <= 1.20.4: "Patterns" list of { Pattern: code, Color: int 0..15 }
    if (layers.empty()) {
        if (const auto* legacy = comp->get_list("Patterns")) {
            for (const auto& item : legacy->items) {
                if (layers.size() >= kMaxLayers) break;
                const auto* entry = item.as_compound();
                if (entry == nullptr) continue;
                const auto* ps = entry->get_string("Pattern");
                if (ps == nullptr || ps->empty()) continue;
                const int ci = entry->get_int("Color").value_or(0);
                layers.push_back(BannerPatternLayer{
                    normalize_banner_pattern_name(*ps),
                    std::string(dye_id_to_color_name(ci)),
                });
            }
        }
    }
    return layers;
}

std::array<std::string, 4> decode_decorated_pot_sherds_from_nbt(const world::RawBlockEntity& be) {
    // Order: [back, left, right, front]
    std::array<std::string, 4> sherds{};
    if (be.raw_nbt.empty()) {
        return sherds;
    }
    auto parsed = nbt::parse_nbt_raw(be.raw_nbt);
    if (!parsed) {
        return sherds;
    }
    const auto* comp = parsed.value().tag.as_compound();
    if (comp == nullptr) {
        return sherds;
    }
    const auto* list = comp->get_list("sherds");
    if (list == nullptr) {
        list = comp->get_list("shards");
    }
    if (list == nullptr) {
        return sherds;
    }
    for (std::size_t i = 0; i < 4 && i < list->items.size(); ++i) {
        if (const auto* s = list->items[i].as_string()) {
            sherds[i] = *s;
        }
    }
    return sherds;
}

std::string resolve_sherd_texture_id(
    std::string_view item_id,
    assets::TextureRegistry& textures) {
    constexpr std::string_view kFallback = "minecraft:entity/decorated_pot/decorated_pot_side";
    if (item_id.empty() || item_id == "minecraft:brick" || item_id == "brick") {
        return std::string(kFallback);
    }
    std::string_view name = item_id;
    if (name.starts_with("minecraft:")) {
        name.remove_prefix(10);
    }
    if (name.ends_with("_pottery_sherd")) {
        name.remove_suffix(14);
    } else if (name.ends_with("_pottery_shard")) {
        name.remove_suffix(14);
    }
    if (!name.empty()) {
        const std::string cand =
            "minecraft:entity/decorated_pot/" + std::string(name) + "_pottery_pattern";
        if (textures.load_texture(cand).ok()) {
            return cand;
        }
    }
    return std::string(kFallback);
}

std::string bake_composited_banner_texture(
    std::string_view color_name,
    const std::array<std::uint8_t, 4>& base_col,
    const std::vector<BannerPatternLayer>& layers,
    const std::string& cloth_base_tex,
    assets::TextureRegistry& textures) {
    std::string sig;
    sig.reserve(64 + layers.size() * 24);
    sig.append(color_name.substr(0, 64));
    for (const auto& l : layers) {
        sig.push_back('|');
        sig.append(std::string_view(l.pattern_name).substr(0, 64));
        sig.push_back(':');
        sig.append(std::string_view(l.color_name).substr(0, 32));
    }
    std::uint64_t key_hash = 14695981039346656037ULL;
    for (unsigned char c : sig) {
        key_hash ^= static_cast<std::uint64_t>(c);
        key_hash *= 1099511628211ULL;
    }
    char hex_buf[17];
    std::snprintf(hex_buf, sizeof(hex_buf), "%016llx", static_cast<unsigned long long>(key_hash));
    const std::string key = std::string("mmep:banner/") + hex_buf;
    if (textures.find_cached_texture(key) != nullptr) {
        return key;
    }
    constexpr std::size_t kMaxProceduralBanners = 256;
    if (textures.procedural_banner_count() >= kMaxProceduralBanners) {
        return cloth_base_tex;
    }

    auto base_res = textures.load_texture(cloth_base_tex);
    if (!base_res || base_res.value() == nullptr) {
        return cloth_base_tex;
    }
    const auto& bt = *base_res.value();
    const int w = std::max(1, bt.frame_width);
    const int h = std::max(1, bt.frame_height);
    if (bt.rgba_first_frame.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL) {
        return cloth_base_tex;
    }

    std::vector<std::uint8_t> canvas(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL, 0);
    std::vector<std::uint8_t> opaque_mask(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    // Tint base banner cloth with base dye color; pre-fill transparent border texels with base dye RGB
    // so AlphaClass::Opaque + mipmapping never produces jagged black seams around banner edges.
    for (std::size_t p = 0; p < opaque_mask.size(); ++p) {
        const std::size_t i = p * 4ULL;
        const std::uint8_t ba = bt.rgba_first_frame[i + 3];
        if (ba >= 16U) {
            const float br = bt.rgba_first_frame[i + 0] / 255.0f;
            const float bg = bt.rgba_first_frame[i + 1] / 255.0f;
            const float bb = bt.rgba_first_frame[i + 2] / 255.0f;
            canvas[i + 0] = static_cast<std::uint8_t>(std::clamp(br * base_col[0], 0.0f, 255.0f));
            canvas[i + 1] = static_cast<std::uint8_t>(std::clamp(bg * base_col[1], 0.0f, 255.0f));
            canvas[i + 2] = static_cast<std::uint8_t>(std::clamp(bb * base_col[2], 0.0f, 255.0f));
            canvas[i + 3] = 255U;
            opaque_mask[p] = 1;
        } else {
            canvas[i + 0] = base_col[0];
            canvas[i + 1] = base_col[1];
            canvas[i + 2] = base_col[2];
            canvas[i + 3] = 255U;
        }
    }

    // Alpha-composite every NBT banner pattern in exact bottom-to-top painter's order
    for (const auto& layer : layers) {
        std::string pat_tex = "minecraft:entity/banner/" + layer.pattern_name;
        auto pat_res = textures.load_texture(pat_tex);
        if (!pat_res) {
            if (layer.pattern_name == "diagonal_up_left") {
                pat_res = textures.load_texture("minecraft:entity/banner/diagonal_left_mirror");
            } else if (layer.pattern_name == "diagonal_up_right") {
                pat_res = textures.load_texture("minecraft:entity/banner/diagonal_right_mirror");
            }
        }
        if (!pat_res || pat_res.value() == nullptr) {
            continue;
        }
        const auto& pt = *pat_res.value();
        if (pt.frame_width <= 0 || pt.frame_height <= 0 || pt.rgba_first_frame.empty()) {
            continue;
        }
        const auto pcol = dye_color_rgba(layer.color_name);
        for (int y = 0; y < h; ++y) {
            const int sy = (pt.frame_height == h) ? y : (y * pt.frame_height / h);
            for (int x = 0; x < w; ++x) {
                const int sx = (pt.frame_width == w) ? x : (x * pt.frame_width / w);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(pt.frame_width) +
                                        static_cast<std::size_t>(sx)) * 4ULL;
                const std::size_t p = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                      static_cast<std::size_t>(x);
                const std::size_t di = p * 4ULL;
                const float sa = pt.rgba_first_frame[si + 3] / 255.0f;
                if (sa <= 0.004f) {
                    continue;
                }
                const float sr = (pt.rgba_first_frame[si + 0] / 255.0f) * pcol[0];
                const float sg = (pt.rgba_first_frame[si + 1] / 255.0f) * pcol[1];
                const float sb = (pt.rgba_first_frame[si + 2] / 255.0f) * pcol[2];
                const float inv_sa = 1.0f - sa;
                canvas[di + 0] = static_cast<std::uint8_t>(std::clamp(sr * sa + canvas[di + 0] * inv_sa, 0.0f, 255.0f));
                canvas[di + 1] = static_cast<std::uint8_t>(std::clamp(sg * sa + canvas[di + 1] * inv_sa, 0.0f, 255.0f));
                canvas[di + 2] = static_cast<std::uint8_t>(std::clamp(sb * sa + canvas[di + 2] * inv_sa, 0.0f, 255.0f));
                canvas[di + 3] = 255U;
                if (sa >= 0.5f) {
                    opaque_mask[p] = 1;
                }
            }
        }
    }

    // 2-pass RGB dilation from cloth pixels into any originally transparent border texels
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<std::uint8_t> next_canvas = canvas;
        std::vector<std::uint8_t> next_mask = opaque_mask;
        bool any = false;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::size_t p = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
                if (opaque_mask[p]) continue;
                std::uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= h) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= w) continue;
                        const std::size_t np = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) + static_cast<std::size_t>(nx);
                        if (opaque_mask[np]) {
                            sr += canvas[np * 4ULL + 0];
                            sg += canvas[np * 4ULL + 1];
                            sb += canvas[np * 4ULL + 2];
                            ++cnt;
                        }
                    }
                }
                if (cnt > 0) {
                    next_canvas[p * 4ULL + 0] = static_cast<std::uint8_t>((sr + cnt / 2U) / cnt);
                    next_canvas[p * 4ULL + 1] = static_cast<std::uint8_t>((sg + cnt / 2U) / cnt);
                    next_canvas[p * 4ULL + 2] = static_cast<std::uint8_t>((sb + cnt / 2U) / cnt);
                    next_canvas[p * 4ULL + 3] = 255U;
                    next_mask[p] = 1;
                    any = true;
                }
            }
        }
        canvas.swap(next_canvas);
        opaque_mask.swap(next_mask);
        if (!any) break;
    }

    bool inserted = false;
    if (textures.register_procedural_texture(key, w, h, std::move(canvas), assets::AlphaClass::Opaque, &inserted) != nullptr &&
        inserted) {
        textures.increment_procedural_banner_count();
    }
    return key;
}

// CPU-composites exact same-box Opaque base + Cutout/Translucent overlays (e.g. grass_block_side + grass_block_side_overlay,
// and modded *_grass_block variants) into ONE single cached Opaque texture for Blender GLB/OBJ exports.
// Eliminates 100% of distant coplanar Z-fighting at any Blender Clip Start/End and halves grass-side triangles!
std::string bake_composited_overlay_texture(
    std::string_view base_tex,
    std::array<std::uint8_t, 4> base_col,
    const std::vector<std::pair<std::string, std::array<std::uint8_t, 4>>>& overlays,
    assets::TextureRegistry& textures) {
    if (base_tex.empty() || overlays.empty()) {
        return {};
    }
    auto q4 = [](std::uint8_t v) noexcept -> std::uint8_t {
        if (v >= 254U) return 255U;
        const int s = (static_cast<int>(v) + 2) / 4 * 4;
        return static_cast<std::uint8_t>(std::clamp(s, 0, 255));
    };
    const std::array<std::uint8_t, 4> qb{q4(base_col[0]), q4(base_col[1]), q4(base_col[2]), 255U};

    // Deterministic 64-bit FNV-1a key over base texture, quantized base tint, and all overlay layers
    std::uint64_t h = 14695981039346656037ULL;
    auto mix_str = [&](std::string_view sv) noexcept {
        for (unsigned char c : sv) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        h ^= 0xFFU;
        h *= 1099511628211ULL;
    };
    auto mix_rgb = [&](const std::array<std::uint8_t, 4>& c) noexcept {
        for (int k = 0; k < 3; ++k) {
            h ^= c[static_cast<std::size_t>(k)];
            h *= 1099511628211ULL;
        }
    };
    mix_str(base_tex);
    mix_rgb(qb);
    std::vector<std::array<std::uint8_t, 4>> qovs;
    qovs.reserve(overlays.size());
    for (const auto& [otex, ocol] : overlays) {
        const std::array<std::uint8_t, 4> qo{q4(ocol[0]), q4(ocol[1]), q4(ocol[2]), 255U};
        qovs.push_back(qo);
        mix_str(otex);
        mix_rgb(qo);
    }
    char key_buf[40];
    std::snprintf(key_buf, sizeof(key_buf), "mmep:ovcomp_%016llx", static_cast<unsigned long long>(h));
    const std::string key(key_buf);
    if (textures.load_texture(key).ok()) {
        return key;
    }

    auto base_res = textures.load_texture(base_tex);
    if (!base_res || base_res.value() == nullptr) {
        return {};
    }
    const auto& bt = *base_res.value();
    if (bt.frame_width <= 0 || bt.frame_height <= 0 || bt.rgba_first_frame.empty() ||
        bt.alpha_class != assets::AlphaClass::Opaque) {
        return {};
    }

    int w = bt.frame_width;
    int h_px = bt.frame_height;
    std::vector<std::shared_ptr<const assets::DecodedTexture>> loaded_ovs;
    loaded_ovs.reserve(overlays.size());
    for (const auto& [otex, ocol] : overlays) {
        (void)ocol;
        auto ov_res = textures.load_texture(otex);
        if (!ov_res || ov_res.value() == nullptr ||
            ov_res.value()->frame_width <= 0 || ov_res.value()->frame_height <= 0 ||
            ov_res.value()->rgba_first_frame.empty()) {
            return {};
        }
        w = std::max(w, ov_res.value()->frame_width);
        h_px = std::max(h_px, ov_res.value()->frame_height);
        loaded_ovs.push_back(ov_res.value());
    }
    if (w > 512 || h_px > 512) {
        return {};
    }

    std::vector<std::uint8_t> canvas(static_cast<std::size_t>(w) * static_cast<std::size_t>(h_px) * 4ULL, 255U);
    const float br_mul = static_cast<float>(qb[0]) / 255.0f;
    const float bg_mul = static_cast<float>(qb[1]) / 255.0f;
    const float bb_mul = static_cast<float>(qb[2]) / 255.0f;
    for (int y = 0; y < h_px; ++y) {
        const int sy = (bt.frame_height == h_px) ? y : (y * bt.frame_height / h_px);
        for (int x = 0; x < w; ++x) {
            const int sx = (bt.frame_width == w) ? x : (x * bt.frame_width / w);
            const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(bt.frame_width) +
                                    static_cast<std::size_t>(sx)) * 4ULL;
            const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)) * 4ULL;
            canvas[di + 0] = static_cast<std::uint8_t>(std::clamp(bt.rgba_first_frame[si + 0] * br_mul + 0.5f, 0.0f, 255.0f));
            canvas[di + 1] = static_cast<std::uint8_t>(std::clamp(bt.rgba_first_frame[si + 1] * bg_mul + 0.5f, 0.0f, 255.0f));
            canvas[di + 2] = static_cast<std::uint8_t>(std::clamp(bt.rgba_first_frame[si + 2] * bb_mul + 0.5f, 0.0f, 255.0f));
            canvas[di + 3] = 255U;
        }
    }

    for (std::size_t oi = 0; oi < loaded_ovs.size(); ++oi) {
        const auto& ot = *loaded_ovs[oi];
        const auto& qo = qovs[oi];
        const float or_mul = static_cast<float>(qo[0]) / 255.0f;
        const float og_mul = static_cast<float>(qo[1]) / 255.0f;
        const float ob_mul = static_cast<float>(qo[2]) / 255.0f;
        const bool cutout_test = (ot.alpha_class == assets::AlphaClass::Cutout);
        for (int y = 0; y < h_px; ++y) {
            const int sy = (ot.frame_height == h_px) ? y : (y * ot.frame_height / h_px);
            for (int x = 0; x < w; ++x) {
                const int sx = (ot.frame_width == w) ? x : (x * ot.frame_width / w);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(ot.frame_width) +
                                        static_cast<std::size_t>(sx)) * 4ULL;
                const std::uint8_t oa = ot.rgba_first_frame[si + 3];
                if (cutout_test) {
                    if (oa < 128U) continue;
                    const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                            static_cast<std::size_t>(x)) * 4ULL;
                    canvas[di + 0] = static_cast<std::uint8_t>(std::clamp(ot.rgba_first_frame[si + 0] * or_mul + 0.5f, 0.0f, 255.0f));
                    canvas[di + 1] = static_cast<std::uint8_t>(std::clamp(ot.rgba_first_frame[si + 1] * og_mul + 0.5f, 0.0f, 255.0f));
                    canvas[di + 2] = static_cast<std::uint8_t>(std::clamp(ot.rgba_first_frame[si + 2] * ob_mul + 0.5f, 0.0f, 255.0f));
                    canvas[di + 3] = 255U;
                } else {
                    if (oa == 0U) continue;
                    const float sa = static_cast<float>(oa) / 255.0f;
                    const float inv_sa = 1.0f - sa;
                    const float sr = ot.rgba_first_frame[si + 0] * or_mul;
                    const float sg = ot.rgba_first_frame[si + 1] * og_mul;
                    const float sb = ot.rgba_first_frame[si + 2] * ob_mul;
                    const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                            static_cast<std::size_t>(x)) * 4ULL;
                    canvas[di + 0] = static_cast<std::uint8_t>(std::clamp(sr * sa + canvas[di + 0] * inv_sa + 0.5f, 0.0f, 255.0f));
                    canvas[di + 1] = static_cast<std::uint8_t>(std::clamp(sg * sa + canvas[di + 1] * inv_sa + 0.5f, 0.0f, 255.0f));
                    canvas[di + 2] = static_cast<std::uint8_t>(std::clamp(sb * sa + canvas[di + 2] * inv_sa + 0.5f, 0.0f, 255.0f));
                    canvas[di + 3] = 255U;
                }
            }
        }
    }

    if (textures.register_procedural_texture(key, w, h_px, std::move(canvas), assets::AlphaClass::Opaque) == nullptr) {
        return {};
    }
    return key;
}

bool is_connectable_fence_id(std::string_view id) noexcept {
    return id.ends_with("_fence") && !id.ends_with("fence_gate");
}

bool is_connectable_wall_id(std::string_view id) noexcept {
    return id.ends_with("_wall") && !id.ends_with("_banner") && !id.ends_with("_sign") && !id.ends_with("_torch");
}

struct DirOffset {
    int dx;
    int dy;
    int dz;
};

DirOffset direction_offset(assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::Down:  return {0, -1, 0};
        case assets::Direction::Up:    return {0, 1, 0};
        case assets::Direction::North: return {0, 0, -1};
        case assets::Direction::South: return {0, 0, 1};
        case assets::Direction::West:  return {-1, 0, 0};
        case assets::Direction::East:  return {1, 0, 0};
    }
    return {0, 1, 0};
}

assets::Direction rotate_direction_x_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Up:    return assets::Direction::North;
        case assets::Direction::North: return assets::Direction::Down;
        case assets::Direction::Down:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::Up;
        default: return d;
    }
}

assets::Direction rotate_direction_y_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::North: return assets::Direction::East;
        case assets::Direction::East:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::West;
        case assets::Direction::West:  return assets::Direction::North;
        default: return d;
    }
}

assets::Direction rotate_direction_z_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Up:   return assets::Direction::East;
        case assets::Direction::East: return assets::Direction::Down;
        case assets::Direction::Down: return assets::Direction::West;
        case assets::Direction::West: return assets::Direction::Up;
        default: return d;
    }
}

assets::Direction rotate_direction(assets::Direction dir, int rot_x, int rot_y, int rot_z = 0) noexcept {
    const int steps_x = ((rot_x / 90) % 4 + 4) % 4;
    const int steps_y = ((rot_y / 90) % 4 + 4) % 4;
    const int steps_z = ((rot_z / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_x; ++i) {
        dir = rotate_direction_x_cw(dir);
    }
    for (int i = 0; i < steps_y; ++i) {
        dir = rotate_direction_y_cw(dir);
    }
    for (int i = 0; i < steps_z; ++i) {
        dir = rotate_direction_z_cw(dir);
    }
    return dir;
}

Vec3 rotate_point_element(Vec3 p, const assets::ElementRotation& rot) noexcept {
    const float ox = rot.origin[0] * kInv16;
    const float oy = rot.origin[1] * kInv16;
    const float oz = rot.origin[2] * kInv16;

    float x = p[0] - ox;
    float y = p[1] - oy;
    float z = p[2] - oz;

    if (rot.is_euler) {
        // MC 1.21.11+/26.x multi-axis Euler rotation (degrees around X, then Y, then Z)
        if (std::fabs(rot.euler_deg[0]) > 1e-5f) {
            const float rad = rot.euler_deg[0] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float ny = y * c - z * s;
            const float nz = y * s + z * c;
            y = ny;
            z = nz;
        }
        if (std::fabs(rot.euler_deg[1]) > 1e-5f) {
            const float rad = rot.euler_deg[1] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float nx = x * c + z * s;
            const float nz = -x * s + z * c;
            x = nx;
            z = nz;
        }
        if (std::fabs(rot.euler_deg[2]) > 1e-5f) {
            const float rad = rot.euler_deg[2] * (kPi / 180.0f);
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            const float nx = x * c - y * s;
            const float ny = x * s + y * c;
            x = nx;
            y = ny;
        }
        return {x + ox, y + oy, z + oz};
    }

    const float rad = rot.angle * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float max_cs = std::max(std::fabs(c), std::fabs(s));
    const float scale = (rot.rescale && max_cs > 1e-4f) ? (1.0f / max_cs) : 1.0f;

    float rx = x;
    float ry = y;
    float rz = z;
    if (rot.axis == 'x') {
        ry = (y * c - z * s) * scale;
        rz = (y * s + z * c) * scale;
    } else if (rot.axis == 'y') {
        rx = (x * c + z * s) * scale;
        rz = (-x * s + z * c) * scale;
    } else if (rot.axis == 'z') {
        rx = (x * c - y * s) * scale;
        ry = (x * s + y * c) * scale;
    }

    return {rx + ox, ry + oy, rz + oz};
}

Vec3 rotate_point_variant(Vec3 p, int rot_x, int rot_y, int rot_z = 0) noexcept {
    float x = p[0] - 0.5f;
    float y = p[1] - 0.5f;
    float z = p[2] - 0.5f;

    const int steps_x = ((rot_x / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_x; ++i) {
        const float ny = z;
        const float nz = -y;
        y = ny;
        z = nz;
    }

    const int steps_y = ((rot_y / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_y; ++i) {
        const float nx = -z;
        const float nz = x;
        x = nx;
        z = nz;
    }

    const int steps_z = ((rot_z / 90) % 4 + 4) % 4;
    for (int i = 0; i < steps_z; ++i) {
        const float nx = y;
        const float ny = -x;
        x = nx;
        y = ny;
    }

    return {x + 0.5f, y + 0.5f, z + 0.5f};
}

Vec3 compute_quad_normal(const Vec3& a, const Vec3& b, const Vec3& c) noexcept {
    const float ux = b[0] - a[0];
    const float uy = b[1] - a[1];
    const float uz = b[2] - a[2];
    const float vx = c[0] - a[0];
    const float vy = c[1] - a[1];
    const float vz = c[2] - a[2];
    const float nx = uy * vz - uz * vy;
    const float ny = uz * vx - ux * vz;
    const float nz = ux * vy - uy * vx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= 1e-6f) {
        return {0.0f, 1.0f, 0.0f};
    }
    return {nx / len, ny / len, nz / len};
}

std::array<Vec3, 4> build_face_corners(
    const Vec3& lo,
    const Vec3& hi,
    assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::Up:
            return {{{lo[0], hi[1], lo[2]}, {lo[0], hi[1], hi[2]}, {hi[0], hi[1], hi[2]}, {hi[0], hi[1], lo[2]}}};
        case assets::Direction::Down:
            return {{{lo[0], lo[1], hi[2]}, {lo[0], lo[1], lo[2]}, {hi[0], lo[1], lo[2]}, {hi[0], lo[1], hi[2]}}};
        case assets::Direction::North:
            return {{{hi[0], hi[1], lo[2]}, {hi[0], lo[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], hi[1], lo[2]}}};
        case assets::Direction::South:
            return {{{lo[0], hi[1], hi[2]}, {lo[0], lo[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], hi[1], hi[2]}}};
        case assets::Direction::West:
            return {{{lo[0], hi[1], lo[2]}, {lo[0], lo[1], lo[2]}, {lo[0], lo[1], hi[2]}, {lo[0], hi[1], hi[2]}}};
        case assets::Direction::East:
            return {{{hi[0], hi[1], hi[2]}, {hi[0], lo[1], hi[2]}, {hi[0], lo[1], lo[2]}, {hi[0], hi[1], lo[2]}}};
    }
    return {};
}

std::array<Vec2, 4> build_face_uvs(const std::array<float, 4>& uv16, int rotation_deg) noexcept {
    const float u0 = uv16[0] * kInv16;
    const float v0 = uv16[1] * kInv16;
    const float u1 = uv16[2] * kInv16;
    const float v1 = uv16[3] * kInv16;

    // Order corresponds to: Top-Left, Bottom-Left, Bottom-Right, Top-Right
    std::array<Vec2, 4> coords = {{{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}}};
    const int steps = ((rotation_deg / 90) % 4 + 4) % 4;
    if (steps == 0) {
        return coords;
    }
    std::array<Vec2, 4> rotated{};
    for (int i = 0; i < 4; ++i) {
        rotated[static_cast<std::size_t>(i)] = coords[static_cast<std::size_t>((i + steps) % 4)];
    }
    return rotated;
}

float dot3(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void apply_uvlock_to_face_uvs(
    std::array<Vec2, 4>& uvs,
    assets::Direction base_dir,
    int rot_x,
    int rot_y,
    int rot_z) noexcept {
    if (rot_x == 0 && rot_y == 0 && rot_z == 0) {
        return;
    }
    const auto world_dir = rotate_direction(base_dir, rot_x, rot_y, rot_z);
    const auto unit_base = build_face_corners({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, base_dir);
    std::array<Vec3, 4> rot_c{};
    for (std::size_t i = 0; i < 4; ++i) {
        rot_c[i] = rotate_point_variant(unit_base[i], rot_x, rot_y, rot_z);
    }
    const Vec3 e_u{
        rot_c[3][0] - rot_c[0][0],
        rot_c[3][1] - rot_c[0][1],
        rot_c[3][2] - rot_c[0][2],
    };
    const Vec3 e_v{
        rot_c[1][0] - rot_c[0][0],
        rot_c[1][1] - rot_c[0][1],
        rot_c[1][2] - rot_c[0][2],
    };

    const auto unit_world = build_face_corners({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, world_dir);
    const Vec3 u_ax{
        unit_world[3][0] - unit_world[0][0],
        unit_world[3][1] - unit_world[0][1],
        unit_world[3][2] - unit_world[0][2],
    };
    const Vec3 v_ax{
        unit_world[1][0] - unit_world[0][0],
        unit_world[1][1] - unit_world[0][1],
        unit_world[1][2] - unit_world[0][2],
    };

    const float p_u = dot3(e_u, u_ax);
    const float p_v = dot3(e_u, v_ax);
    const float q_u = dot3(e_v, u_ax);
    const float q_v = dot3(e_v, v_ax);

    for (auto& uv : uvs) {
        const float du = uv[0] - 0.5f;
        const float dv = uv[1] - 0.5f;
        uv[0] = 0.5f + du * p_u + dv * q_u;
        uv[1] = 0.5f + du * p_v + dv * q_v;
    }
}

bool is_glass_pane_or_bars(std::string_view id) noexcept {
    return id.ends_with("glass_pane") || id == "minecraft:iron_bars" || id.ends_with("_bars");
}

bool is_genuinely_translucent_block(std::string_view id) noexcept {
    return id.find("stained_glass") != std::string_view::npos ||
           id == "minecraft:ice" ||
           id == "minecraft:frosted_ice" ||
           id == "minecraft:tinted_glass" ||
           id == "minecraft:slime_block" ||
           id == "minecraft:honey_block" ||
           id == "minecraft:nether_portal" ||
           id == "minecraft:water";
}

assets::Direction opposite_direction(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Down:  return assets::Direction::Up;
        case assets::Direction::Up:    return assets::Direction::Down;
        case assets::Direction::North: return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::North;
        case assets::Direction::West:  return assets::Direction::East;
        case assets::Direction::East:  return assets::Direction::West;
    }
    return assets::Direction::Up;
}

bool is_negative_axis_dir(assets::Direction d) noexcept {
    return d == assets::Direction::Down ||
           d == assets::Direction::North ||
           d == assets::Direction::West;
}

enum class FluidKind : std::uint8_t { None, Water, Lava };

FluidKind detect_fluid_kind(const world::BlockState& st) noexcept {
    if (st.id == "minecraft:water") {
        return FluidKind::Water;
    }
    if (st.id == "minecraft:lava") {
        return FluidKind::Lava;
    }
    if (st.id == "minecraft:seagrass" || st.id == "minecraft:tall_seagrass" ||
        st.id == "minecraft:kelp" || st.id == "minecraft:kelp_plant" ||
        st.id == "minecraft:bubble_column") {
        return FluidKind::Water;
    }
    if (auto it = st.properties.find("waterlogged"); it != st.properties.end() && it->second == "true") {
        return FluidKind::Water;
    }
    return FluidKind::None;
}

using TintKind = assets::BlockTintKind;

int parse_small_int_prop(const world::BlockState& st, std::string_view key, int fallback = 0) noexcept {
    auto it = st.properties.find(std::string(key));
    if (it == st.properties.end() || it->second.empty()) {
        return fallback;
    }
    int val = 0;
    for (char ch : it->second) {
        if (ch < '0' || ch > '9') {
            return fallback;
        }
        val = val * 10 + (ch - '0');
        if (val > 255) {
            return fallback;
        }
    }
    return val;
}

bool is_skipped_technical_block(std::string_view id, const MeshOptions& options) noexcept {
    if (id == "minecraft:barrier") {
        return !options.show_barrier_blocks;
    }
    if (options.adapters != nullptr && options.adapters->is_hidden_technical_block(id)) {
        return true;
    }
    return assets::is_invisible_technical_block(id);
}

int facing_rot_y_deg(const world::BlockState& st) noexcept {
    auto it = st.properties.find("facing");
    if (it == st.properties.end()) {
        return 0;
    }
    if (it->second == "east")  return 90;
    if (it->second == "south") return 180;
    if (it->second == "west")  return 270;
    return 0;
}

bool contains_ci_ascii(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    auto it = std::search(
        haystack.begin(),
        haystack.end(),
        needle.begin(),
        needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

bool is_block_hidden_by_filter(const world::BlockState& st, const MeshOptions& options) noexcept {
    if (options.hide_plants && assets::is_plant_or_foliage_block(st.id)) {
        return true;
    }
    if (options.hide_stone_and_deepslate &&
        (st.id == "minecraft:stone" ||
         st.id == "minecraft:deepslate" ||
         st.id == "minecraft:andesite" ||
         st.id == "minecraft:diorite" ||
         st.id == "minecraft:granite" ||
         st.id == "minecraft:tuff" ||
         st.id == "minecraft:netherrack" ||
         st.id == "minecraft:end_stone")) {
        return true;
    }
    if (!options.excluded_block_ids.empty() && options.excluded_block_ids.contains(st.id)) {
        return true;
    }
    if (!options.only_block_substring.empty() &&
        !contains_ci_ascii(st.id, options.only_block_substring)) {
        return true;
    }
    return false;
}

std::array<std::uint8_t, 4> procedural_fallback_block_color(
    const world::BlockState& st,
    bool& out_use_biome_tint,
    TintKind& out_tint) noexcept {
    bool snowy = false;
    if (auto it = st.properties.find("snowy"); it != st.properties.end() && it->second == "true") {
        snowy = true;
    }
    return assets::procedural_fallback_block_color(st.id, snowy, out_use_biome_tint, out_tint);
}

std::uint8_t block_emissive_level(const world::BlockState& st) noexcept {
    const std::string_view id = st.id;
    auto is_lit = [&]() noexcept -> bool {
        auto it = st.properties.find("lit");
        return it != st.properties.end() && it->second == "true";
    };
    if (id == "minecraft:lava" ||
        id == "minecraft:glowstone" ||
        id == "minecraft:sea_lantern" ||
        id == "minecraft:shroomlight" ||
        id == "minecraft:jack_o_lantern" ||
        id == "minecraft:beacon" ||
        id == "minecraft:conduit" ||
        id == "minecraft:fire" ||
        id == "minecraft:lantern" ||
        id == "minecraft:ochre_froglight" ||
        id == "minecraft:verdant_froglight" ||
        id == "minecraft:pearlescent_froglight" ||
        id == "minecraft:end_gateway") {
        return 15U;
    }
    if (id == "minecraft:torch" ||
        id == "minecraft:wall_torch" ||
        id == "minecraft:end_rod" ||
        id == "minecraft:lava_cauldron") {
        return 14U;
    }
    if ((id == "minecraft:campfire" || id == "minecraft:redstone_lamp" ||
         id == "minecraft:furnace" || id == "minecraft:blast_furnace" ||
         id == "minecraft:smoker" || id.ends_with("copper_bulb")) && is_lit()) {
        return 14U;
    }
    if (id == "minecraft:soul_torch" ||
        id == "minecraft:soul_wall_torch" ||
        id == "minecraft:soul_lantern" ||
        id == "minecraft:soul_fire" ||
        (id == "minecraft:soul_campfire" && is_lit()) ||
        id == "minecraft:nether_portal" ||
        id == "minecraft:crying_obsidian") {
        return 10U;
    }
    if (id == "minecraft:magma_block" ||
        id == "minecraft:glow_lichen" ||
        id == "minecraft:amethyst_cluster" ||
        ((id == "minecraft:redstone_torch" || id == "minecraft:redstone_wall_torch") && is_lit())) {
        return 8U;
    }
    if (id == "minecraft:respawn_anchor") {
        if (auto it = st.properties.find("charges"); it != st.properties.end() && it->second != "0") {
            return 12U;
        }
    }
    return 0U;
}

// 256-bit (16x16 texel grid) face occlusion mask for hole-free partial-block culling (slabs, carpets, stairs).
// Canonical 2D coordinates on opposite touching faces match identically:
//   Down/Up: (u=X, v=Z)   North/South: (u=X, v=Y)   West/East: (u=Z, v=Y)
struct FaceMask256 {
    std::array<std::uint64_t, 4> bits{0, 0, 0, 0};

    [[nodiscard]] bool empty() const noexcept {
        return (bits[0] | bits[1] | bits[2] | bits[3]) == 0ULL;
    }
    void set_all() noexcept {
        bits = {~0ULL, ~0ULL, ~0ULL, ~0ULL};
    }
    void set_rect(int u0, int v0, int u1, int v1) noexcept {
        const int cu0 = std::clamp(u0, 0, 16);
        const int cv0 = std::clamp(v0, 0, 16);
        const int cu1 = std::clamp(u1, 0, 16);
        const int cv1 = std::clamp(v1, 0, 16);
        if (cu1 <= cu0 || cv1 <= cv0) return;
        const std::uint16_t row_bits = static_cast<std::uint16_t>(
            ((1U << static_cast<unsigned>(cu1 - cu0)) - 1U) << static_cast<unsigned>(cu0));
        for (int v = cv0; v < cv1; ++v) {
            const std::size_t word = static_cast<std::size_t>(v >> 2);
            const unsigned shift = static_cast<unsigned>((v & 3) * 16);
            bits[word] |= static_cast<std::uint64_t>(row_bits) << shift;
        }
    }
    void or_with(const FaceMask256& o) noexcept {
        bits[0] |= o.bits[0];
        bits[1] |= o.bits[1];
        bits[2] |= o.bits[2];
        bits[3] |= o.bits[3];
    }
    [[nodiscard]] bool is_covered_by(const FaceMask256& occ) const noexcept {
        return ((bits[0] & ~occ.bits[0]) |
                (bits[1] & ~occ.bits[1]) |
                (bits[2] & ~occ.bits[2]) |
                (bits[3] & ~occ.bits[3])) == 0ULL;
    }
};

struct BlockFaceMasks {
    std::array<FaceMask256, 6> faces{};
};

// Computes the 16x16 boundary coverage mask of an axis-aligned quad lying on the block boundary for `world_dir`.
// Returns false if the quad does not lie strictly on the block boundary plane.
bool compute_quad_boundary_mask(
    const std::array<Vec3, 4>& corners,
    assets::Direction world_dir,
    bool conservative_inward,
    FaceMask256& out_mask) noexcept {
    constexpr float kPlaneEps = 1.5e-3f;
    float u_min = 16.0f, u_max = 0.0f;
    float v_min = 16.0f, v_max = 0.0f;

    for (const auto& p : corners) {
        float plane_err = 0.0f;
        float u = 0.0f;
        float v = 0.0f;
        switch (world_dir) {
            case assets::Direction::Down:
                plane_err = std::fabs(p[1]);
                u = p[0] * 16.0f; v = p[2] * 16.0f;
                break;
            case assets::Direction::Up:
                plane_err = std::fabs(p[1] - 1.0f);
                u = p[0] * 16.0f; v = p[2] * 16.0f;
                break;
            case assets::Direction::North:
                plane_err = std::fabs(p[2]);
                u = p[0] * 16.0f; v = p[1] * 16.0f;
                break;
            case assets::Direction::South:
                plane_err = std::fabs(p[2] - 1.0f);
                u = p[0] * 16.0f; v = p[1] * 16.0f;
                break;
            case assets::Direction::West:
                plane_err = std::fabs(p[0]);
                u = p[2] * 16.0f; v = p[1] * 16.0f;
                break;
            case assets::Direction::East:
                plane_err = std::fabs(p[0] - 1.0f);
                u = p[2] * 16.0f; v = p[1] * 16.0f;
                break;
        }
        if (plane_err > kPlaneEps) {
            return false;
        }
        u_min = std::min(u_min, u);
        u_max = std::max(u_max, u);
        v_min = std::min(v_min, v);
        v_max = std::max(v_max, v);
    }

    if (!conservative_inward &&
        (u_min < -1e-3f || u_max > 16.0f + 1e-3f || v_min < -1e-3f || v_max > 16.0f + 1e-3f)) {
        // Oversized modded block faces overhanging outside [0..16] cannot be occluded by a single 1x1 neighbor
        return false;
    }

    int iu0 = 0, iu1 = 0, iv0 = 0, iv1 = 0;
    if (conservative_inward) {
        iu0 = static_cast<int>(std::ceil(u_min - 1e-3f));
        iu1 = static_cast<int>(std::floor(u_max + 1e-3f));
        iv0 = static_cast<int>(std::ceil(v_min - 1e-3f));
        iv1 = static_cast<int>(std::floor(v_max + 1e-3f));
    } else {
        iu0 = static_cast<int>(std::floor(u_min + 1e-3f));
        iu1 = static_cast<int>(std::ceil(u_max - 1e-3f));
        iv0 = static_cast<int>(std::floor(v_min + 1e-3f));
        iv1 = static_cast<int>(std::ceil(v_max - 1e-3f));
    }
    out_mask = FaceMask256{};
    out_mask.set_rect(iu0, iv0, iu1, iv1);
    return !out_mask.empty();
}

struct BatchKey {
    std::uint32_t texture_index = 0;
    assets::AlphaClass bucket = assets::AlphaClass::Opaque;
    std::uint32_t block_type_index = 0;

    [[nodiscard]] friend bool operator==(const BatchKey&, const BatchKey&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const BatchKey&, const BatchKey&) noexcept = default;
};

class BatchCollector {
public:
    BatchCollector(assets::TextureRegistry& textures, MeshResult& out, bool track_block_types = false)
        : textures_(textures), out_(out), track_block_types_(track_block_types) {}

    void set_active_block_type(std::string_view block_id) {
        if (!track_block_types_) {
            active_block_type_idx_ = 0;
            return;
        }
        const std::string key = block_id.empty() ? std::string("mmep:unknown") : std::string(block_id);
        if (auto it = block_type_to_index_.find(key); it != block_type_to_index_.end()) {
            active_block_type_idx_ = it->second;
            return;
        }
        const auto idx = static_cast<std::uint32_t>(out_.block_type_ids.size());
        out_.block_type_ids.push_back(key);
        block_type_to_index_.emplace(key, idx);
        active_block_type_idx_ = idx;
    }

    std::uint32_t intern_texture(const std::string& tex_id, assets::AlphaClass& out_bucket) {
        if (auto it = tex_to_index_.find(tex_id); it != tex_to_index_.end()) {
            out_bucket = tex_buckets_[it->second];
            return it->second;
        }
        assets::AlphaClass cls = assets::AlphaClass::Opaque;
        if (!tex_id.empty()) {
            if (auto loaded = textures_.load_texture(tex_id)) {
                cls = loaded.value()->alpha_class;
            }
        }
        const auto idx = static_cast<std::uint32_t>(out_.texture_ids.size());
        out_.texture_ids.push_back(tex_id);
        tex_buckets_.push_back(cls);
        tex_to_index_.emplace(tex_id, idx);
        out_bucket = cls;
        return idx;
    }

    MeshBatch& get_batch(std::uint32_t tex_idx, assets::AlphaClass bucket) {
        const std::uint32_t bt_idx = track_block_types_ ? active_block_type_idx_ : 0U;
        if (in_separated_) {
            auto& sep_batches = out_.separated_objects[active_sep_idx_].batches;
            for (auto& b : sep_batches) {
                if (b.texture_index == tex_idx && b.bucket == bucket && b.block_type_index == bt_idx) {
                    return b;
                }
            }
            MeshBatch batch;
            batch.texture_index = tex_idx;
            batch.bucket = bucket;
            batch.block_type_index = bt_idx;
            sep_batches.push_back(std::move(batch));
            return sep_batches.back();
        }
        const BatchKey key{tex_idx, bucket, bt_idx};
        if (auto it = batch_map_.find(key); it != batch_map_.end()) {
            return out_.batches[it->second];
        }
        const std::size_t idx = out_.batches.size();
        MeshBatch batch;
        batch.texture_index = tex_idx;
        batch.bucket = bucket;
        batch.block_type_index = bt_idx;
        out_.batches.push_back(std::move(batch));
        batch_map_.emplace(key, idx);
        return out_.batches[idx];
    }

    bool begin_separated(
        world::BlockPos group_key,
        const std::string& name,
        std::string_view category,
        Vec3 pivot_local,
        std::size_t max_objects) {
        if (auto it = sep_index_by_key_.find(group_key); it != sep_index_by_key_.end()) {
            active_sep_idx_ = it->second;
            active_pivot_ = out_.separated_objects[active_sep_idx_].pivot_local;
            active_sep_created_ = false;
            in_separated_ = true;
            return true;
        }
        if (out_.separated_objects.size() >= max_objects) {
            return false;
        }
        const std::size_t idx = out_.separated_objects.size();
        SeparatedMeshObject obj;
        obj.name = name;
        obj.category = std::string(category);
        obj.block_pos = group_key;
        obj.pivot_local = pivot_local;
        out_.separated_objects.push_back(std::move(obj));
        sep_index_by_key_.emplace(group_key, idx);
        active_sep_idx_ = idx;
        active_sep_key_ = group_key;
        active_sep_created_ = true;
        active_pivot_ = pivot_local;
        in_separated_ = true;
        return true;
    }

    bool begin_separated_named(
        const std::string& name,
        std::string_view category,
        Vec3 pivot_local) {
        if (auto it = sep_index_by_name_.find(name); it != sep_index_by_name_.end()) {
            active_sep_idx_ = it->second;
            active_pivot_ = out_.separated_objects[active_sep_idx_].pivot_local;
            active_sep_created_ = false;
            in_separated_ = true;
            return true;
        }
        const std::size_t idx = out_.separated_objects.size();
        SeparatedMeshObject obj;
        obj.name = name;
        obj.category = std::string(category);
        obj.pivot_local = pivot_local;
        out_.separated_objects.push_back(std::move(obj));
        sep_index_by_name_.emplace(name, idx);
        active_sep_idx_ = idx;
        active_sep_name_ = name;
        active_sep_created_ = true;
        active_pivot_ = pivot_local;
        in_separated_ = true;
        return true;
    }

    void end_separated() noexcept {
        if (in_separated_ && active_sep_created_ &&
            active_sep_idx_ + 1 == out_.separated_objects.size() &&
            out_.separated_objects[active_sep_idx_].batches.empty()) {
            // Reclaim empty separated object slot so empty blocks never burn max_separated_objects
            if (!active_sep_name_.empty()) {
                sep_index_by_name_.erase(active_sep_name_);
            } else {
                sep_index_by_key_.erase(active_sep_key_);
            }
            out_.separated_objects.pop_back();
        }
        in_separated_ = false;
        active_sep_created_ = false;
        active_sep_name_.clear();
        active_pivot_ = {0.0f, 0.0f, 0.0f};
    }

    void emit_quad(
        const std::string& tex_id,
        std::optional<assets::AlphaClass> bucket_override,
        const std::array<Vec3, 4>& positions,
        const Vec3& normal,
        const std::array<Vec2, 4>& uvs,
        std::array<std::uint8_t, 4> color,
        std::uint8_t emissive = 0) {
        assets::AlphaClass bucket = assets::AlphaClass::Opaque;
        const std::uint32_t tex_idx = intern_texture(tex_id, bucket);
        if (bucket_override.has_value()) {
            bucket = *bucket_override;
        }

        MeshBatch& batch = get_batch(tex_idx, bucket);
        const auto base = static_cast<std::uint32_t>(batch.vertices.size());
        for (std::size_t i = 0; i < 4; ++i) {
            Vec3 p = positions[i];
            if (in_separated_) {
                p[0] -= active_pivot_[0];
                p[1] -= active_pivot_[1];
                p[2] -= active_pivot_[2];
            }
            batch.vertices.push_back(MeshVertex{p, normal, uvs[i], color, emissive});
        }
        batch.indices.push_back(base + 0);
        batch.indices.push_back(base + 1);
        batch.indices.push_back(base + 2);
        batch.indices.push_back(base + 0);
        batch.indices.push_back(base + 2);
        batch.indices.push_back(base + 3);

        ++out_.stats.faces_emitted;
        out_.stats.total_triangles += 2;
    }

    void emit_triangle(
        const std::string& tex_id,
        const std::array<Vec3, 3>& positions,
        const std::array<Vec3, 3>& normals,
        const std::array<Vec2, 3>& uvs,
        std::array<std::uint8_t, 4> color) {
        assets::AlphaClass bucket = assets::AlphaClass::Opaque;
        const std::uint32_t tex_idx = intern_texture(tex_id, bucket);
        MeshBatch& batch = get_batch(tex_idx, bucket);
        const auto base = static_cast<std::uint32_t>(batch.vertices.size());
        for (std::size_t i = 0; i < 3; ++i) {
            Vec3 p = positions[i];
            if (in_separated_) {
                p[0] -= active_pivot_[0];
                p[1] -= active_pivot_[1];
                p[2] -= active_pivot_[2];
            }
            batch.vertices.push_back(MeshVertex{p, normals[i], uvs[i], color});
            batch.indices.push_back(base + static_cast<std::uint32_t>(i));
        }
        ++out_.stats.faces_emitted;
        ++out_.stats.total_triangles;
    }

private:
    assets::TextureRegistry& textures_;
    MeshResult& out_;
    bool track_block_types_ = false;
    std::uint32_t active_block_type_idx_ = 0;
    std::unordered_map<std::string, std::uint32_t> tex_to_index_;
    std::unordered_map<std::string, std::uint32_t> block_type_to_index_;
    std::vector<assets::AlphaClass> tex_buckets_;
    std::map<BatchKey, std::size_t> batch_map_;
    std::map<world::BlockPos, std::size_t> sep_index_by_key_;
    std::map<std::string, std::size_t> sep_index_by_name_;
    bool in_separated_ = false;
    bool active_sep_created_ = false;
    std::size_t active_sep_idx_ = 0;
    world::BlockPos active_sep_key_{0, 0, 0};
    std::string active_sep_name_;
    Vec3 active_pivot_{0.0f, 0.0f, 0.0f};
};

struct ScopedSeparatedGuard {
    BatchCollector& collector;
    ~ScopedSeparatedGuard() { collector.end_separated(); }
};

bool passes_animatable_spatial_mask(
    std::int32_t wx, std::int32_t wy, std::int32_t wz,
    const AnimatableSplitOptions& split_opts) noexcept {
    if (split_opts.spatial_mask_mode == 0) {
        return true;
    }
    const std::int32_t lo_x = std::min(split_opts.mask_min.x, split_opts.mask_max.x);
    const std::int32_t hi_x = std::max(split_opts.mask_min.x, split_opts.mask_max.x);
    const std::int32_t lo_y = std::min(split_opts.mask_min.y, split_opts.mask_max.y);
    const std::int32_t hi_y = std::max(split_opts.mask_min.y, split_opts.mask_max.y);
    const std::int32_t lo_z = std::min(split_opts.mask_min.z, split_opts.mask_max.z);
    const std::int32_t hi_z = std::max(split_opts.mask_min.z, split_opts.mask_max.z);
    const bool inside = (wx >= lo_x && wx <= hi_x && wy >= lo_y && wy <= hi_y && wz >= lo_z && wz <= hi_z);
    return (split_opts.spatial_mask_mode == 1) ? inside : !inside;
}

std::string make_separated_object_name(
    AnimatableCategory cat,
    std::string_view block_id,
    world::BlockPos pos) {
    std::string_view short_id = block_id;
    if (const auto colon = short_id.find(':'); colon != std::string_view::npos) {
        short_id.remove_prefix(colon + 1);
    }
    std::string out = "MMEP_Anim_";
    out.append(animatable_category_name(cat));
    out.push_back('_');
    for (char ch : short_id) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        out.push_back((std::isalnum(uch) || ch == '_') ? ch : '_');
    }
    out.push_back('_');
    out.append(std::to_string(pos.x));
    out.push_back('_');
    out.append(std::to_string(pos.y));
    out.push_back('_');
    out.append(std::to_string(pos.z));
    return out;
}

Vec3 compute_animatable_pivot_local(
    AnimatableCategory cat,
    const world::BlockState& st,
    float bx,
    float by,
    float bz) noexcept {
    constexpr float kHingeInset = 1.5f / 16.0f;
    auto prop_or = [&](std::string_view key, std::string_view def) -> std::string_view {
        auto it = st.properties.find(std::string(key));
        return (it != st.properties.end()) ? std::string_view(it->second) : def;
    };
    const std::string_view facing = prop_or("facing", "north");

    if (cat == AnimatableCategory::Door) {
        const bool is_right = (prop_or("hinge", "left") == "right");
        float px = bx + 0.5f;
        float pz = bz + 0.5f;
        if (facing == "north") {
            pz = bz + (1.0f - kHingeInset);
            px = bx + (is_right ? (1.0f - kHingeInset) : kHingeInset);
        } else if (facing == "south") {
            pz = bz + kHingeInset;
            px = bx + (is_right ? kHingeInset : (1.0f - kHingeInset));
        } else if (facing == "east") {
            px = bx + kHingeInset;
            pz = bz + (is_right ? (1.0f - kHingeInset) : kHingeInset);
        } else if (facing == "west") {
            px = bx + (1.0f - kHingeInset);
            pz = bz + (is_right ? kHingeInset : (1.0f - kHingeInset));
        }
        return {px, by, pz};
    }
    if (cat == AnimatableCategory::Trapdoor) {
        const bool is_top = (prop_or("half", "bottom") == "top");
        const float py = by + (is_top ? (1.0f - kHingeInset) : kHingeInset);
        float px = bx + 0.5f;
        float pz = bz + 0.5f;
        if (facing == "north")      pz = bz + (1.0f - kHingeInset);
        else if (facing == "south") pz = bz + kHingeInset;
        else if (facing == "east")  px = bx + kHingeInset;
        else if (facing == "west")  px = bx + (1.0f - kHingeInset);
        return {px, py, pz};
    }
    if (cat == AnimatableCategory::Chest) {
        // Rear lid hinge pivot (y=9/16, z/x shifted 7/16 toward back edge according to facing).
        // For double chests (canonicalized onto the `left` half), shift along the seam axis by +0.5/-0.5
        // so the hinge sits squarely on the middle seam between both halves!
        const std::string_view ctype = prop_or("type", "single");
        const bool is_double = (ctype == "left" || ctype == "right");
        float px = bx + 0.5f;
        float pz = bz + 0.5f;
        constexpr float kBack = 1.0f / 16.0f;
        if (facing == "north") {
            pz = bz + (1.0f - kBack);
            if (is_double) px = bx + 1.0f;
        } else if (facing == "south") {
            pz = bz + kBack;
            if (is_double) px = bx;
        } else if (facing == "east") {
            px = bx + kBack;
            if (is_double) pz = bz + 1.0f;
        } else if (facing == "west") {
            px = bx + (1.0f - kBack);
            if (is_double) pz = bz;
        }
        return {px, by + (9.0f / 16.0f), pz};
    }
    if (cat == AnimatableCategory::FenceGate ||
        cat == AnimatableCategory::Sign ||
        cat == AnimatableCategory::Banner ||
        cat == AnimatableCategory::Head ||
        cat == AnimatableCategory::PressurePlate) {
        return {bx + 0.5f, by, bz + 0.5f};
    }
    return {bx + 0.5f, by + 0.5f, bz + 0.5f};
}

} // namespace

AnimatableCategory classify_animatable_block(std::string_view block_id) noexcept {
    std::string_view id = block_id;
    if (const auto colon = id.find(':'); colon != std::string_view::npos) {
        id.remove_prefix(colon + 1);
    }
    if (id.empty()) return AnimatableCategory::None;
    if (id.ends_with("_trapdoor") || id == "trapdoor") return AnimatableCategory::Trapdoor;
    if (id.ends_with("_door") || id == "door") return AnimatableCategory::Door;
    if (id.ends_with("_fence_gate") || id == "fence_gate") return AnimatableCategory::FenceGate;
    if (id == "chest" || id == "trapped_chest" || id == "ender_chest" || id.ends_with("_chest")) {
        return AnimatableCategory::Chest;
    }
    if (id == "piston" || id == "sticky_piston" || id == "piston_head" || id == "moving_piston") {
        return AnimatableCategory::Piston;
    }
    if (id == "lever") return AnimatableCategory::Lever;
    if (id.ends_with("_button")) return AnimatableCategory::Button;
    if (id.ends_with("_pressure_plate")) return AnimatableCategory::PressurePlate;
    if (id.ends_with("_sign") || id.ends_with("_hanging_sign")) return AnimatableCategory::Sign;
    if (id.ends_with("_banner")) return AnimatableCategory::Banner;
    if (id.ends_with("_head") || id.ends_with("_skull")) return AnimatableCategory::Head;
    if (id == "bell") return AnimatableCategory::Bell;
    return AnimatableCategory::None;
}

std::string_view animatable_category_name(AnimatableCategory cat) noexcept {
    switch (cat) {
        case AnimatableCategory::Door:          return "Door";
        case AnimatableCategory::Trapdoor:      return "Trapdoor";
        case AnimatableCategory::FenceGate:     return "FenceGate";
        case AnimatableCategory::Chest:         return "Chest";
        case AnimatableCategory::Piston:        return "Piston";
        case AnimatableCategory::Lever:         return "Lever";
        case AnimatableCategory::Button:        return "Button";
        case AnimatableCategory::PressurePlate: return "PressurePlate";
        case AnimatableCategory::Sign:          return "Sign";
        case AnimatableCategory::Banner:        return "Banner";
        case AnimatableCategory::Head:          return "Head";
        case AnimatableCategory::Bell:          return "Bell";
        case AnimatableCategory::None:
        case AnimatableCategory::Count:         return "Other";
    }
    return "Other";
}

std::map<AnimatableCategory, std::size_t> count_animatable_blocks_in_box(
    world::WorldSession& session,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const AnimatableSplitOptions& split_opts) {
    std::map<AnimatableCategory, std::size_t> counts;
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::max(session.min_valid_y(), std::min(min_pos.y, max_pos.y));
    const std::int32_t y1 = std::min(session.max_valid_y(), std::max(min_pos.y, max_pos.y));
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);
    if (y1 < y0) return counts;

    const auto& interner = session.block_interner();
    const std::int32_t cx0 = world::block_to_chunk(x0);
    const std::int32_t cx1 = world::block_to_chunk(x1);
    const std::int32_t cz0 = world::block_to_chunk(z0);
    const std::int32_t cz1 = world::block_to_chunk(z1);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const std::int32_t wz0 = std::max(z0, cz * 16);
        const std::int32_t wz1 = std::min(z1, cz * 16 + 15);
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            auto c_res = session.get_chunk_shared({cx, cz});
            if (!c_res || c_res.value() == nullptr) continue;
            const auto& chunk = *c_res.value();
            const std::int32_t wx0 = std::max(x0, cx * 16);
            const std::int32_t wx1 = std::min(x1, cx * 16 + 15);
            for (const auto& [sec_y, sec] : chunk.sections) {
                if (!sec || !sec->has_block_states()) continue;
                const std::int32_t sec_y0 = static_cast<std::int32_t>(sec_y) * 16;
                const std::int32_t sec_y1 = sec_y0 + 15;
                if (sec_y1 < y0 || sec_y0 > y1) continue;
                if (sec->is_uniform_blocks()) {
                    const auto only = sec->block_palette().empty() ? world::kAirStateId : sec->block_palette()[0];
                    if (only == world::kAirStateId) continue;
                    const auto& ust = interner.get(only);
                    if (classify_animatable_block(ust.id) == AnimatableCategory::None) continue;
                }
                const std::int32_t wy0 = std::max(y0, sec_y0);
                const std::int32_t wy1 = std::min(y1, sec_y1);
                for (std::int32_t wy = wy0; wy <= wy1; ++wy) {
                    const int ly = static_cast<int>(wy - sec_y0);
                    for (std::int32_t wz = wz0; wz <= wz1; ++wz) {
                        const int lz = world::block_local_in_section(wz);
                        for (std::int32_t wx = wx0; wx <= wx1; ++wx) {
                            const auto sid = sec->get_block(world::block_local_in_section(wx), ly, lz);
                            if (sid == world::kAirStateId) continue;
                            const auto& st = interner.get(sid);
                            const auto cat = classify_animatable_block(st.id);
                            if (cat == AnimatableCategory::None) continue;
                            // Count 2-block doors once (by lower half)
                            if (cat == AnimatableCategory::Door) {
                                if (auto hit = st.properties.find("half"); hit != st.properties.end() && hit->second == "upper") {
                                    continue;
                                }
                            }
                            // Count double chests once (by canonical left half)
                            if (cat == AnimatableCategory::Chest) {
                                if (auto tit = st.properties.find("type"); tit != st.properties.end() && tit->second == "right") {
                                    continue;
                                }
                            }
                            if (!passes_animatable_spatial_mask(wx, wy, wz, split_opts)) continue;
                            if (!split_opts.id_substring.empty() && !contains_ci_ascii(st.id, split_opts.id_substring)) continue;
                            ++counts[cat];
                        }
                    }
                }
            }
        }
    }
    return counts;
}

io::Result<MeshResult> mesh_snapshot_box(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options) {
    if (snapshot.block_interner == nullptr || snapshot.biome_interner == nullptr) {
        return io::make_error("ChunkGridSnapshot missing block/biome interners");
    }
    const auto& block_interner = *snapshot.block_interner;
    const auto& biome_interner = *snapshot.biome_interner;
    const auto& chunk_cache = snapshot.chunks;

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t raw_y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t y1 = options.custom_y_cut_enabled
        ? std::min(raw_y1, options.custom_y_cut_max)
        : raw_y1;
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    MeshResult result;
    if (options.center_xz_origin) {
        result.origin = world::BlockPos{(x0 + x1) / 2, y0, (z0 + z1) / 2};
    } else {
        result.origin = world::BlockPos{x0, y0, z0};
    }
    if (y1 < y0) {
        return result;
    }

    const std::int32_t cut_x0 = options.has_cutaway_bounds ? std::min(options.cutaway_min.x, options.cutaway_max.x) : x0;
    const std::int32_t cut_x1 = options.has_cutaway_bounds ? std::max(options.cutaway_min.x, options.cutaway_max.x) : x1;
    const std::int32_t cut_y0 = options.has_cutaway_bounds ? std::min(options.cutaway_min.y, options.cutaway_max.y) : y0;
    const std::int32_t cut_y1 = options.has_cutaway_bounds ? std::max(options.cutaway_min.y, options.cutaway_max.y) : y1;
    const std::int32_t cut_z0 = options.has_cutaway_bounds ? std::min(options.cutaway_min.z, options.cutaway_max.z) : z0;
    const std::int32_t cut_z1 = options.has_cutaway_bounds ? std::max(options.cutaway_min.z, options.cutaway_max.z) : z1;

    auto get_block_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::RuntimeStateId {
        if (options.custom_y_cut_enabled && wy > options.custom_y_cut_max) {
            return world::kAirStateId;
        }
        if (options.treat_outside_bounds_as_air &&
            (wx < cut_x0 || wx > cut_x1 || wz < cut_z0 || wz > cut_z1 || wy < cut_y0 || wy > cut_y1)) {
            return world::kAirStateId;
        }
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end() || it->second == nullptr) {
            return world::kAirStateId;
        }
        return it->second->get_block(
            world::block_local_in_section(wx), wy, world::block_local_in_section(wz));
    };

    auto get_biome_fast = [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) -> world::BiomeId {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = chunk_cache.find(cp);
        if (it == chunk_cache.end() || it->second == nullptr) {
            return world::kDefaultBiomeId;
        }
        return it->second->get_biome(
            world::block_local_in_section(wx), wy, world::block_local_in_section(wz));
    };

    // Per-RuntimeStateId opacity, full-cube, & 256-bit partial-face occlusion caches (O(1) neighbor culling)
    std::unordered_map<world::RuntimeStateId, bool> full_opaque_cache;
    std::unordered_map<world::RuntimeStateId, bool> full_cube_cache;
    std::unordered_map<world::RuntimeStateId, BlockFaceMasks> face_mask_cache;
    const mod_codecs::ModCodecRegistry& active_mod_codecs =
        options.mod_codecs ? *options.mod_codecs : mod_codecs::default_mod_codec_registry();

    // Helper to resolve ModAdapter block alias, property_overrides, texture aliases & alpha overrides
    // consistently across is_full_geometry_cube, is_full_opaque_occluder, and get_opaque_face_masks.
    auto resolve_adapter_for_occlusion = [&](const world::BlockState& st,
                                             std::string& out_id,
                                             std::map<std::string, std::string>& out_props,
                                             std::optional<assets::AlphaClass>& out_alpha) -> bool {
        out_id = st.id;
        out_props = st.properties;
        out_alpha = std::nullopt;
        if (options.adapters != nullptr) {
            if (options.adapters->is_hidden_technical_block(st.id)) {
                return false;
            }
            if (const auto* alias = options.adapters->find_block_alias(st.id)) {
                out_id = alias->target_block_id;
                for (const auto& [pk, pv] : alias->property_overrides) {
                    out_props[pk] = pv;
                }
            }
            out_alpha = options.adapters->find_alpha_override(st.id);
        }
        return true;
    };
    auto resolve_adapter_tex = [&](const std::string& raw_tex) -> std::string {
        if (options.adapters != nullptr && !raw_tex.empty()) {
            if (auto talias = options.adapters->find_texture_alias(raw_tex); talias.has_value() && !talias->empty()) {
                return std::string(*talias);
            }
        }
        return raw_tex;
    };

    auto is_full_geometry_cube = [&](world::RuntimeStateId sid) -> bool {
        if (sid == world::kAirStateId) {
            return false;
        }
        if (auto it = full_cube_cache.find(sid); it != full_cube_cache.end()) {
            return it->second;
        }
        const auto& st = block_interner.get(sid);
        if (st.is_air() ||
            detect_fluid_kind(st) != FluidKind::None ||
            is_block_hidden_by_filter(st, options)) {
            full_cube_cache.emplace(sid, false);
            return false;
        }
        std::string resolve_id;
        std::map<std::string, std::string> eff_props;
        std::optional<assets::AlphaClass> adapter_alpha;
        if (!resolve_adapter_for_occlusion(st, resolve_id, eff_props, adapter_alpha)) {
            full_cube_cache.emplace(sid, false);
            return false;
        }
        const auto app = models.resolve(resolve_id, eff_props, 0);
        const bool is_cube = app.is_missing_fallback
            ? (options.emit_missing_cubes && !assets::is_known_non_opaque_fallback(st.id))
            : app.is_full_opaque_cube;
        full_cube_cache.emplace(sid, is_cube);
        return is_cube;
    };

    auto is_full_opaque_occluder = [&](world::RuntimeStateId sid) -> bool {
        if (sid == world::kAirStateId) {
            return false;
        }
        if (auto it = full_opaque_cache.find(sid); it != full_opaque_cache.end()) {
            return it->second;
        }
        const auto& st = block_interner.get(sid);
        if (st.is_air() ||
            detect_fluid_kind(st) != FluidKind::None ||
            is_block_hidden_by_filter(st, options) ||
            is_skipped_technical_block(st.id, options) ||
            (options.animatable_split.any_category_enabled() &&
             options.animatable_split.is_category_enabled(classify_animatable_block(st.id)))) {
            full_opaque_cache.emplace(sid, false);
            return false;
        }
        if (auto codec_occ = active_mod_codecs.occluder_override(st.id, options.adapters); codec_occ.has_value()) {
            full_opaque_cache.emplace(sid, *codec_occ);
            return *codec_occ;
        }
        std::string resolve_id;
        std::map<std::string, std::string> eff_props;
        std::optional<assets::AlphaClass> adapter_alpha;
        if (!resolve_adapter_for_occlusion(st, resolve_id, eff_props, adapter_alpha)) {
            full_opaque_cache.emplace(sid, false);
            return false;
        }
        if (adapter_alpha.has_value() && *adapter_alpha != assets::AlphaClass::Opaque) {
            full_opaque_cache.emplace(sid, false);
            return false;
        }
        const auto app = models.resolve(resolve_id, eff_props, 0);
        bool opaque = app.is_full_opaque_cube;
        if (adapter_alpha.has_value() && *adapter_alpha == assets::AlphaClass::Opaque && app.is_full_opaque_cube) {
            opaque = true;
        } else if (options.solid_leaves && assets::is_leaves_block_id(st.id)) {
            opaque = true;
        } else if (app.is_missing_fallback) {
            // Инвариант экспорта: если неизвестные блоки вырезаются или отделяются в MMEP_Missing_Blocks,
            // они НЕ должны скрывать грани соседних валидных блоков (иначе при удалении в Blender будут дыры!).
            opaque = options.emit_missing_cubes &&
                     (options.missing_block_mode == MissingBlockMode::Include) &&
                     !assets::is_known_non_opaque_fallback(st.id);
        } else if (opaque && !app.parts.empty()) {
            // Verify ALL faces of the cube actually use Opaque textures (excludes glass, leaves, ice, etc.)
            for (const auto& elem : app.parts.front().model->elements) {
                for (const auto& f : elem.faces) {
                    if (f.has_value() && !f->texture.empty()) {
                        const std::string resolved_ftex = resolve_adapter_tex(f->texture);
                        if (f->force_translucent && is_genuinely_translucent_block(st.id)) {
                            opaque = false;
                        } else if (auto t = textures.load_texture(resolved_ftex)) {
                            if (t.value()->alpha_class != assets::AlphaClass::Opaque) {
                                opaque = false;
                            }
                        }
                    }
                    if (!opaque) {
                        break;
                    }
                }
                if (!opaque) {
                    break;
                }
            }
        }
        full_opaque_cache.emplace(sid, opaque);
        return opaque;
    };

    // Precomputes & caches 16x16 (256-bit) opaque boundary coverage masks for all 6 faces of a BlockState.
    // Enables exact, hole-free face culling between adjacent slabs, carpets, stairs, and full blocks.
    auto get_opaque_face_masks = [&](world::RuntimeStateId sid) -> const BlockFaceMasks& {
        static const BlockFaceMasks kEmptyMasks{};
        if (sid == world::kAirStateId) {
            return kEmptyMasks;
        }
        if (auto it = face_mask_cache.find(sid); it != face_mask_cache.end()) {
            return it->second;
        }
        BlockFaceMasks masks{};
        if (is_full_opaque_occluder(sid)) {
            for (auto& fm : masks.faces) {
                fm.set_all();
            }
            return face_mask_cache.emplace(sid, masks).first->second;
        }
        const auto& st = block_interner.get(sid);
        if (st.is_air() ||
            detect_fluid_kind(st) != FluidKind::None ||
            is_block_hidden_by_filter(st, options) ||
            is_skipped_technical_block(st.id, options) ||
            is_glass_pane_or_bars(st.id) ||
            (options.animatable_split.any_category_enabled() &&
             options.animatable_split.is_category_enabled(classify_animatable_block(st.id)))) {
            return face_mask_cache.emplace(sid, masks).first->second;
        }
        if (auto codec_occ = active_mod_codecs.occluder_override(st.id, options.adapters);
            codec_occ.has_value() && !(*codec_occ)) {
            return face_mask_cache.emplace(sid, masks).first->second;
        }
        std::string resolve_id;
        std::map<std::string, std::string> eff_props;
        std::optional<assets::AlphaClass> adapter_alpha;
        if (!resolve_adapter_for_occlusion(st, resolve_id, eff_props, adapter_alpha)) {
            return face_mask_cache.emplace(sid, masks).first->second;
        }
        if (adapter_alpha.has_value() && *adapter_alpha != assets::AlphaClass::Opaque) {
            return face_mask_cache.emplace(sid, masks).first->second;
        }
        const auto app = models.resolve(resolve_id, eff_props, 0);
        if (!app.is_missing_fallback) {
            const bool is_leaves = assets::is_leaves_block_id(st.id);
            const bool adapter_forced_opaque =
                adapter_alpha.has_value() && *adapter_alpha == assets::AlphaClass::Opaque;
            for (const auto& part : app.parts) {
                if (part.model == nullptr) continue;
                for (const auto& elem : part.model->elements) {
                    if (elem.rotation.has_value()) continue; // Off-axis rotated elements never occlude boundary planes
                    const Vec3 elo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                    const Vec3 ehi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};
                    for (int di = 0; di < 6; ++di) {
                        if (!elem.faces[static_cast<std::size_t>(di)].has_value()) continue;
                        const auto& f = *elem.faces[static_cast<std::size_t>(di)];
                        if (f.texture.empty()) continue;
                        bool face_opaque = true;
                        if (adapter_forced_opaque) {
                            face_opaque = true;
                        } else if (is_leaves) {
                            face_opaque = options.solid_leaves;
                        } else if (f.force_translucent && is_genuinely_translucent_block(st.id)) {
                            face_opaque = false;
                        } else if (auto t = textures.load_texture(resolve_adapter_tex(f.texture))) {
                            face_opaque = (t.value()->alpha_class == assets::AlphaClass::Opaque);
                        }
                        if (!face_opaque) continue;

                        const auto base_dir = static_cast<assets::Direction>(di);
                        const auto world_dir = rotate_direction(base_dir, part.rot_x, part.rot_y, part.rot_z);
                        auto corners = build_face_corners(elo, ehi, base_dir);
                        for (auto& p : corners) {
                            p = rotate_point_variant(p, part.rot_x, part.rot_y, part.rot_z);
                        }
                        FaceMask256 qm{};
                        if (compute_quad_boundary_mask(corners, world_dir, true, qm)) {
                            masks.faces[static_cast<std::size_t>(world_dir)].or_with(qm);
                        }
                    }
                }
            }
        }
        return face_mask_cache.emplace(sid, masks).first->second;
    };

    auto sample_blended_tint = [&](std::int32_t wx,
                                   std::int32_t wy,
                                   std::int32_t wz,
                                   TintKind kind,
                                   const world::BlockState* st_opt = nullptr,
                                   int face_tintindex = 0)
        -> std::array<std::uint8_t, 4> {
        if (kind == TintKind::None)         return {255, 255, 255, 255};
        if (kind == TintKind::SpruceFixed)  return {0x61, 0x99, 0x61, 255};
        if (kind == TintKind::BirchFixed)   return {0x80, 0xA7, 0x55, 255};
        if (kind == TintKind::LilyPadFixed) return {0x20, 0x80, 0x30, 255};
        if (kind == TintKind::DryFoliage)   return {0xA3, 0x75, 0x46, 255};
        if (kind == TintKind::AttachedStem) return {0xE0, 0xC7, 0x1C, 255};
        if (kind == TintKind::RedstoneWire) {
            return assets::redstone_power_tint(st_opt ? parse_small_int_prop(*st_opt, "power", 0) : 0);
        }
        if (kind == TintKind::Stem) {
            return assets::stem_age_tint(st_opt ? parse_small_int_prop(*st_opt, "age", 0) : 0);
        }
        if (kind == TintKind::FlowerbedStemOnly) {
            if (face_tintindex != 1) {
                return {255, 255, 255, 255};
            }
            kind = TintKind::Grass;
        }

        const int r = std::clamp(options.biome_blend_radius, 0, 7);
        std::uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                const auto bid = get_biome_fast(wx + dx, wy, wz + dz);
                const auto& bname = biome_interner.get(bid);
                const auto bc = biomes.get_colors(bname);
                const assets::RgbColor c = (kind == TintKind::Foliage)
                    ? bc.foliage
                    : ((kind == TintKind::Water) ? bc.water : bc.grass);
                sr += c.r;
                sg += c.g;
                sb += c.b;
                ++cnt;
            }
        }
        if (cnt == 0) {
            return {255, 255, 255, 255};
        }
        return {
            static_cast<std::uint8_t>(sr / cnt),
            static_cast<std::uint8_t>(sg / cnt),
            static_cast<std::uint8_t>(sb / cnt),
            255
        };
    };

    // Build lightweight BlockPos -> RawBlockEntity* lookups for banners, pots, signs, player heads & modded BEs
    std::map<world::BlockPos, const world::RawBlockEntity*> banner_be_map;
    std::map<world::BlockPos, const world::RawBlockEntity*> decorated_pot_be_map;
    std::map<world::BlockPos, const world::RawBlockEntity*> sign_be_map;
    std::map<world::BlockPos, const world::RawBlockEntity*> skull_be_map;
    std::map<world::BlockPos, const world::RawBlockEntity*> mod_be_map;
    for (const auto& [cpos, ch_ptr] : chunk_cache) {
        (void)cpos;
        if (ch_ptr == nullptr || ch_ptr->block_entities.empty()) {
            continue;
        }
        for (const auto& be : ch_ptr->block_entities) {
            if (!be.id.empty() && !be.id.starts_with("minecraft:")) {
                mod_be_map.emplace(be.pos, &be);
            }
            if (be.id.find("banner") != std::string::npos || be.id.find("Banner") != std::string::npos) {
                banner_be_map.emplace(be.pos, &be);
            } else if (be.id.find("decorated_pot") != std::string::npos) {
                decorated_pot_be_map.emplace(be.pos, &be);
            } else if (be.id.find("sign") != std::string::npos || be.id.find("Sign") != std::string::npos) {
                sign_be_map.emplace(be.pos, &be);
            } else if (be.id.find("skull") != std::string::npos || be.id.find("Skull") != std::string::npos) {
                skull_be_map.emplace(be.pos, &be);
            }
        }
    }

    // Zero-allocation bridge between world_mesher internals and modular IModBlockCodec plugins
    struct ModCodecHost {
        decltype(get_block_fast)* get_block_ptr = nullptr;
        decltype(is_full_opaque_occluder)* is_opaque_ptr = nullptr;
        decltype(sample_blended_tint)* sample_tint_ptr = nullptr;
    };
    ModCodecHost mod_codec_host{&get_block_fast, &is_full_opaque_occluder, &sample_blended_tint};

    // Fast Surface-Only mode for giant multi-hundred/multi-thousand chunk areas
    const std::int64_t span_x64 = static_cast<std::int64_t>(x1) - static_cast<std::int64_t>(x0) + 1;
    const std::int64_t span_y64 = static_cast<std::int64_t>(y1) - static_cast<std::int64_t>(y0) + 1;
    const std::int64_t span_z64 = static_cast<std::int64_t>(z1) - static_cast<std::int64_t>(z0) + 1;
    if (span_x64 <= 0 || span_y64 <= 0 || span_z64 <= 0) {
        return result;
    }
    const std::size_t box_w = static_cast<std::size_t>(span_x64);
    const std::size_t box_h = static_cast<std::size_t>(span_y64);
    const std::size_t box_l = static_cast<std::size_t>(span_z64);

    std::vector<std::int32_t> surface_top_any;
    std::vector<std::int32_t> surface_top_opaque;
    const std::size_t surf_stride_x = box_w + 2;
    const std::size_t surf_stride_z = box_l + 2;
    constexpr std::uint64_t kMaxSurfaceOnlyCols = 16ULL * 1024ULL * 1024ULL;
    const bool use_surface_only = options.surface_only &&
        static_cast<std::uint64_t>(surf_stride_x) <= kMaxSurfaceOnlyCols &&
        static_cast<std::uint64_t>(surf_stride_z) <= (kMaxSurfaceOnlyCols / std::max<std::uint64_t>(1ULL, surf_stride_x));

    if (use_surface_only) {
        const std::int32_t kNoBlock = (y0 > std::numeric_limits<std::int32_t>::min())
            ? (y0 - 1)
            : std::numeric_limits<std::int32_t>::min();
        const std::int32_t scan_y_hi = options.surface_skip_nether_ceiling
            ? std::min<std::int32_t>(y1, 126)
            : y1;
        surface_top_any.assign(surf_stride_x * surf_stride_z, kNoBlock);
        surface_top_opaque.assign(surf_stride_x * surf_stride_z, kNoBlock);

        for (std::size_t gz = 0; gz < surf_stride_z; ++gz) {
            const std::int32_t wz = z0 - 1 + static_cast<std::int32_t>(gz);
            const std::int32_t cz = world::block_to_chunk(wz);
            const int lz = world::block_local_in_section(wz);
            for (std::size_t gx = 0; gx < surf_stride_x; ++gx) {
                const std::int32_t wx = x0 - 1 + static_cast<std::int32_t>(gx);
                const std::int32_t cx = world::block_to_chunk(wx);
                const int lx = world::block_local_in_section(wx);
                auto cit = chunk_cache.find(world::ChunkPos{cx, cz});
                if (cit == chunk_cache.end() || cit->second == nullptr) {
                    continue;
                }
                const world::ChunkData& ch = *cit->second;
                std::int32_t top_any = kNoBlock;
                std::int32_t top_op = kNoBlock;
                bool passed_ceiling = !options.surface_skip_nether_ceiling;

                for (auto sit = ch.sections.rbegin(); sit != ch.sections.rend(); ++sit) {
                    const auto& sec = sit->second;
                    if (!sec || !sec->has_block_states()) {
                        continue;
                    }
                    const std::int32_t base_y = static_cast<std::int32_t>(sit->first) * 16;
                    if (base_y > scan_y_hi || base_y + 15 < y0) {
                        continue;
                    }
                    if (sec->is_uniform_blocks()) {
                        const auto only = sec->block_palette().empty()
                            ? world::kAirStateId
                            : sec->block_palette()[0];
                        const bool is_empty =
                            (only == world::kAirStateId) ||
                            block_interner.get(only).is_air() ||
                            is_skipped_technical_block(block_interner.get(only).id, options) ||
                            is_block_hidden_by_filter(block_interner.get(only), options);
                        if (is_empty) {
                            passed_ceiling = true;
                            continue;
                        }
                        if (!passed_ceiling) {
                            continue;
                        }
                        const std::int32_t top_in_sec = std::min(scan_y_hi, base_y + 15);
                        if (top_any < top_in_sec) {
                            top_any = top_in_sec;
                        }
                        if (is_full_opaque_occluder(only)) {
                            top_op = top_in_sec;
                            break;
                        }
                        continue;
                    }
                    const int ly_hi = std::min<int>(15, static_cast<int>(scan_y_hi - base_y));
                    const int ly_lo = std::max<int>(0, static_cast<int>(y0 - base_y));
                    bool hit_opaque = false;
                    for (int ly = ly_hi; ly >= ly_lo; --ly) {
                        const auto sid = sec->get_block(lx, ly, lz);
                        const bool is_empty =
                            (sid == world::kAirStateId) ||
                            block_interner.get(sid).is_air() ||
                            is_skipped_technical_block(block_interner.get(sid).id, options) ||
                            is_block_hidden_by_filter(block_interner.get(sid), options);
                        if (is_empty) {
                            passed_ceiling = true;
                            continue;
                        }
                        if (!passed_ceiling) {
                            continue;
                        }
                        const std::int32_t wy = base_y + ly;
                        if (top_any < wy) {
                            top_any = wy;
                        }
                        if (is_full_opaque_occluder(sid)) {
                            top_op = wy;
                            hit_opaque = true;
                            break;
                        }
                    }
                    if (hit_opaque) {
                        break;
                    }
                }
                const std::size_t idx = gz * surf_stride_x + gx;
                surface_top_any[idx] = top_any;
                surface_top_opaque[idx] = (top_op >= y0) ? top_op : top_any;
            }
        }
    }

    // Optional Cave Culling: 6-neighbor BFS through non-opaque cells starting from sky/open air.
    // Uses compact 1-bit bitsets + flat uint32 BFS queue and gracefully disables itself above 64M cells
    // so giant exports never trigger multi-GB OOM crashes.
    constexpr std::uint64_t kMaxCaveCullCells = 64ULL * 1024ULL * 1024ULL; // 16 MiB bitsets max
    bool use_cave_cull = options.cull_caves && !use_surface_only;
    std::uint64_t cave_total_cells = 0;
    if (use_cave_cull) {
        const auto w64 = static_cast<std::uint64_t>(span_x64);
        const auto h64 = static_cast<std::uint64_t>(span_y64);
        const auto l64 = static_cast<std::uint64_t>(span_z64);
        if (w64 > kMaxCaveCullCells || h64 > kMaxCaveCullCells || l64 > kMaxCaveCullCells ||
            w64 > (kMaxCaveCullCells / h64) || (w64 * h64) > (kMaxCaveCullCells / l64)) {
            use_cave_cull = false;
        } else {
            cave_total_cells = w64 * h64 * l64;
        }
    }

    std::vector<std::uint64_t> cave_reachable_bits;
    std::vector<std::uint64_t> cave_solid_bits;
    auto test_bit = [](const std::vector<std::uint64_t>& bits, std::size_t idx) noexcept -> bool {
        return ((bits[idx >> 6U] >> (idx & 63U)) & 1ULL) != 0ULL;
    };
    auto set_bit = [](std::vector<std::uint64_t>& bits, std::size_t idx) noexcept {
        bits[idx >> 6U] |= (1ULL << (idx & 63U));
    };

    auto cell_index = [&](std::size_t lx, std::size_t ly, std::size_t lz) noexcept -> std::size_t {
        return (ly * box_l + lz) * box_w + lx;
    };

    if (use_cave_cull && cave_total_cells > 0) {
        const std::size_t total_cells = static_cast<std::size_t>(cave_total_cells);
        const std::size_t word_count = (total_cells + 63U) >> 6U;
        cave_solid_bits.assign(word_count, 0ULL);
        cave_reachable_bits.assign(word_count, 0ULL);

        for (std::size_t ly = 0; ly < box_h; ++ly) {
            for (std::size_t lz = 0; lz < box_l; ++lz) {
                for (std::size_t lx = 0; lx < box_w; ++lx) {
                    const auto sid = get_block_fast(
                        x0 + static_cast<std::int32_t>(lx),
                        y0 + static_cast<std::int32_t>(ly),
                        z0 + static_cast<std::int32_t>(lz));
                    if (is_full_opaque_occluder(sid)) {
                        set_bit(cave_solid_bits, cell_index(lx, ly, lz));
                    }
                }
            }
        }

        const std::size_t slice_stride = box_w * box_l;
        std::vector<std::uint32_t> bfs_q;
        bfs_q.reserve(std::min<std::size_t>(total_cells, 65536U));
        auto seed_cell = [&](std::size_t lx, std::size_t ly, std::size_t lz) {
            const std::size_t idx = cell_index(lx, ly, lz);
            if (!test_bit(cave_solid_bits, idx) && !test_bit(cave_reachable_bits, idx)) {
                set_bit(cave_reachable_bits, idx);
                bfs_q.push_back(static_cast<std::uint32_t>(idx));
            }
        };

        // Seed from top sky layer first
        for (std::size_t lz = 0; lz < box_l; ++lz) {
            for (std::size_t lx = 0; lx < box_w; ++lx) {
                seed_cell(lx, box_h - 1, lz);
            }
        }
        // Also seed from side/bottom boundary non-opaque cells whose external neighbor is non-opaque
        // (preserves cutaway cave mouths & seamless tile boundaries without exposing sealed underground caves!)
        const bool bottom_outside_open = !options.cull_void_bottom || y0 > options.world_min_y;
        for (std::size_t ly = 0; ly < box_h; ++ly) {
            const std::int32_t wy = y0 + static_cast<std::int32_t>(ly);
            for (std::size_t lx = 0; lx < box_w; ++lx) {
                const std::int32_t wx = x0 + static_cast<std::int32_t>(lx);
                if (!is_full_opaque_occluder(get_block_fast(wx, wy, z0 - 1))) {
                    seed_cell(lx, ly, 0);
                }
                if (!is_full_opaque_occluder(get_block_fast(wx, wy, z1 + 1))) {
                    seed_cell(lx, ly, box_l - 1);
                }
            }
            for (std::size_t lz = 0; lz < box_l; ++lz) {
                const std::int32_t wz = z0 + static_cast<std::int32_t>(lz);
                if (!is_full_opaque_occluder(get_block_fast(x0 - 1, wy, wz))) {
                    seed_cell(0, ly, lz);
                }
                if (!is_full_opaque_occluder(get_block_fast(x1 + 1, wy, wz))) {
                    seed_cell(box_w - 1, ly, lz);
                }
            }
        }
        if (bottom_outside_open) {
            for (std::size_t lz = 0; lz < box_l; ++lz) {
                const std::int32_t wz = z0 + static_cast<std::int32_t>(lz);
                for (std::size_t lx = 0; lx < box_w; ++lx) {
                    const std::int32_t wx = x0 + static_cast<std::int32_t>(lx);
                    if (!is_full_opaque_occluder(get_block_fast(wx, y0 - 1, wz))) {
                        seed_cell(lx, 0, lz);
                    }
                }
            }
        }
        // Fallback if top & all open boundaries are completely solid (e.g. closed interior room selection)
        if (bfs_q.empty()) {
            for (std::size_t ly = 0; ly < box_h; ++ly) {
                for (std::size_t lx = 0; lx < box_w; ++lx) {
                    seed_cell(lx, ly, 0);
                    seed_cell(lx, ly, box_l - 1);
                }
                for (std::size_t lz = 0; lz < box_l; ++lz) {
                    seed_cell(0, ly, lz);
                    seed_cell(box_w - 1, ly, lz);
                }
            }
        }

        for (std::size_t head = 0; head < bfs_q.size(); ++head) {
            const std::size_t cur = bfs_q[head];
            const std::size_t cy = cur / slice_stride;
            const std::size_t rem = cur - cy * slice_stride;
            const std::size_t cz = rem / box_w;
            const std::size_t cx = rem - cz * box_w;
            if (cx > 0)         seed_cell(cx - 1, cy, cz);
            if (cx + 1 < box_w) seed_cell(cx + 1, cy, cz);
            if (cy > 0)         seed_cell(cx, cy - 1, cz);
            if (cy + 1 < box_h) seed_cell(cx, cy + 1, cz);
            if (cz > 0)         seed_cell(cx, cy, cz - 1);
            if (cz + 1 < box_l) seed_cell(cx, cy, cz + 1);
        }
    }

    BatchCollector collector(textures, result, options.split_by_block_type);
    class CollectorQuadEmitter final : public mod_codecs::ModQuadEmitter {
    public:
        explicit CollectorQuadEmitter(BatchCollector& c) noexcept : collector_(c) {}
        void emit_quad(const mod_codecs::ModQuad& q) override {
            collector_.emit_quad(
                q.texture_id, q.alpha_override, q.corners, q.normal, q.uvs, q.color, q.emissive);
        }
    private:
        BatchCollector& collector_;
    };
    CollectorQuadEmitter mod_quad_emitter(collector);
    const bool has_water_tex = textures.load_texture("minecraft:block/water_still").ok();
    const bool has_water_flow_tex = textures.load_texture("minecraft:block/water_flow").ok();
    const bool has_lava_tex = textures.load_texture("minecraft:block/lava_still").ok();
    const bool has_lava_flow_tex = textures.load_texture("minecraft:block/lava_flow").ok();
    const bool has_barrier_tex = textures.load_texture("minecraft:item/barrier").ok();

    for (std::int32_t wz = z0; wz <= z1; ++wz) {
        if (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed)) {
            return io::make_error("Meshing cancelled");
        }
        const std::size_t gz = static_cast<std::size_t>(wz - z0 + 1);
        for (std::int32_t wx = x0; wx <= x1; ++wx) {
            std::int32_t col_y0 = y0;
            std::int32_t col_y1 = y1;
            if (use_surface_only) {
                const std::size_t gx = static_cast<std::size_t>(wx - x0 + 1);
                const std::int32_t top_any = surface_top_any[gz * surf_stride_x + gx];
                const std::int32_t n_w = surface_top_opaque[gz * surf_stride_x + (gx - 1)];
                const std::int32_t n_e = surface_top_opaque[gz * surf_stride_x + (gx + 1)];
                const std::int32_t n_n = surface_top_opaque[(gz - 1) * surf_stride_x + gx];
                const std::int32_t n_s = surface_top_opaque[(gz + 1) * surf_stride_x + gx];
                const std::int32_t margin = std::max(1, options.surface_margin_below);
                if (top_any < y0) {
                    if (!options.surface_skip_nether_ceiling) {
                        continue;
                    }
                    // В Незере колонка сплошной стены рядом с пещерой: рендерим её на высоту проёма
                    std::int32_t min_n = y1;
                    bool has_open_neighbor = false;
                    for (const std::int32_t nh : {n_w, n_e, n_n, n_s}) {
                        if (nh >= y0) {
                            min_n = std::min(min_n, nh);
                            has_open_neighbor = true;
                        }
                    }
                    if (!has_open_neighbor) {
                        continue;
                    }
                    col_y0 = std::max(y0, min_n - margin);
                    col_y1 = std::min<std::int32_t>(y1, 122);
                } else {
                    std::int32_t min_op = surface_top_opaque[gz * surf_stride_x + gx];
                    if (n_w >= y0) min_op = std::min(min_op, n_w);
                    if (n_e >= y0) min_op = std::min(min_op, n_e);
                    if (n_n >= y0) min_op = std::min(min_op, n_n);
                    if (n_s >= y0) min_op = std::min(min_op, n_s);
                    col_y0 = std::max(y0, min_op - margin);
                    col_y1 = std::min(y1, top_any);
                }
            }
            for (std::int32_t wy = col_y0; wy <= col_y1; ++wy) {
                ++result.stats.blocks_visited;
                const auto sid = get_block_fast(wx, wy, wz);
                if (sid == world::kAirStateId) {
                    continue;
                }
                const auto& st = block_interner.get(sid);
                if (st.is_air() || is_block_hidden_by_filter(st, options)) {
                    continue;
                }
                ++result.stats.non_air_blocks;

                if (use_cave_cull) {
                    const auto clx = static_cast<std::size_t>(wx - x0);
                    const auto cly = static_cast<std::size_t>(wy - y0);
                    const auto clz = static_cast<std::size_t>(wz - z0);
                    const std::size_t cidx = cell_index(clx, cly, clz);
                    bool visible = false;
                    if (!test_bit(cave_solid_bits, cidx)) {
                        visible = test_bit(cave_reachable_bits, cidx);
                    } else if (cly + 1 == box_h) {
                        visible = true;
                    } else {
                        const bool bottom_open = !options.cull_void_bottom || y0 > options.world_min_y;
                        if (clx > 0 ? test_bit(cave_reachable_bits, cell_index(clx - 1, cly, clz))
                                    : !is_full_opaque_occluder(get_block_fast(wx - 1, wy, wz)))         visible = true;
                        else if (clx + 1 < box_w ? test_bit(cave_reachable_bits, cell_index(clx + 1, cly, clz))
                                                 : !is_full_opaque_occluder(get_block_fast(wx + 1, wy, wz))) visible = true;
                        else if (cly > 0 ? test_bit(cave_reachable_bits, cell_index(clx, cly - 1, clz))
                                         : (bottom_open && !is_full_opaque_occluder(get_block_fast(wx, wy - 1, wz)))) visible = true;
                        else if (cly + 1 < box_h && test_bit(cave_reachable_bits, cell_index(clx, cly + 1, clz))) visible = true;
                        else if (clz > 0 ? test_bit(cave_reachable_bits, cell_index(clx, cly, clz - 1))
                                         : !is_full_opaque_occluder(get_block_fast(wx, wy, wz - 1)))         visible = true;
                        else if (clz + 1 < box_l ? test_bit(cave_reachable_bits, cell_index(clx, cly, clz + 1))
                                                 : !is_full_opaque_occluder(get_block_fast(wx, wy, wz + 1))) visible = true;
                    }
                    if (!visible) {
                        continue;
                    }
                }

                const float bx = static_cast<float>(wx - result.origin.x);
                const float by = static_cast<float>(wy - result.origin.y);
                const float bz = static_cast<float>(wz - result.origin.z);

                const FluidKind fluid = detect_fluid_kind(st);
                const bool pure_fluid = (st.id == "minecraft:water" || st.id == "minecraft:lava");
                collector.set_active_block_type(st.id);

                // 1. Fluid volume (authentic Minecraft 4-corner sloped water/lava + inset waterlogged)
                if (options.include_fluids && fluid != FluidKind::None) {
                    auto is_ice_cap = [&](world::RuntimeStateId sid) noexcept -> bool {
                        if (fluid != FluidKind::Water || sid == world::kAirStateId) {
                            return false;
                        }
                        const auto& n_id = block_interner.get(sid).id;
                        return n_id == "minecraft:ice" || n_id == "minecraft:frosted_ice";
                    };
                    const auto above_sid = get_block_fast(wx, wy + 1, wz);
                    const bool same_above = (above_sid != world::kAirStateId) &&
                        ((detect_fluid_kind(block_interner.get(above_sid)) == fluid) ||
                         is_ice_cap(above_sid));

                    const std::string raw_still = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_still"
                        : "minecraft:block/lava_still";
                    const std::string raw_flow = (fluid == FluidKind::Water)
                        ? "minecraft:block/water_flow"
                        : "minecraft:block/lava_flow";
                    const bool has_still = (fluid == FluidKind::Water) ? has_water_tex : has_lava_tex;
                    const bool has_flow = (fluid == FluidKind::Water) ? has_water_flow_tex : has_lava_flow_tex;
                    const std::string ftex_still =
                        (has_still || !options.colorize_missing_blocks) ? raw_still : "mmep:solid_fallback";
                    const std::string ftex_flow = has_flow ? raw_flow : ftex_still;
                    const float flow_uv_scale = has_flow ? 0.5f : 1.0f;

                    const assets::AlphaClass fbucket = (fluid == FluidKind::Water)
                        ? assets::AlphaClass::Translucent
                        : assets::AlphaClass::Opaque;
                    const std::uint8_t fluid_emissive = (fluid == FluidKind::Lava) ? 15U : 0U;
                    auto fcolor = (fluid == FluidKind::Water)
                        ? sample_blended_tint(wx, wy, wz, TintKind::Water)
                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                    if (!has_still && options.colorize_missing_blocks) {
                        if (fluid == FluidKind::Water) {
                            fcolor[3] = 175;
                        } else {
                            fcolor = {232, 108, 36, 255};
                        }
                    }

                    const std::array<Vec2, 4> full_uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};

                    if (!pure_fluid) {
                        collector.set_active_block_type(
                            fluid == FluidKind::Water ? "minecraft:water" : "minecraft:lava");
                        // Micro-inset water inside waterlogged blocks so translucent water faces never
                        // Z-fight ("shimmer") against coplanar copper_grate/trapdoor/slab/wall faces.
                        constexpr float kInset = 0.003f;
                        const float top_y = same_above ? (1.0f - kInset) : (8.0f / 9.0f);
                        const Vec3 lo{kInset, kInset, kInset};
                        const Vec3 hi{1.0f - kInset, top_y, 1.0f - kInset};
                        for (int di = 0; di < 6; ++di) {
                            const auto dir = static_cast<assets::Direction>(di);
                            if (options.face_culling && options.cull_void_bottom &&
                                dir == assets::Direction::Down && wy <= options.world_min_y) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                            const auto off = direction_offset(dir);
                            const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                            if (options.face_culling && n_sid != world::kAirStateId) {
                                if (detect_fluid_kind(block_interner.get(n_sid)) == fluid ||
                                    is_ice_cap(n_sid) ||
                                    is_full_opaque_occluder(n_sid)) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                            }
                            auto corners = build_face_corners(lo, hi, dir);
                            for (auto& p : corners) {
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n{static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                            collector.emit_quad(ftex_still, fbucket, corners, n, full_uv, fcolor, fluid_emissive);
                        }
                        collector.set_active_block_type(st.id);
                    } else {
                        // Authentic Minecraft 4-corner fluid height interpolation (smooth waterfalls & flowing streams)
                        auto cell_fluid_height = [&](std::int32_t fx, std::int32_t fy, std::int32_t fz, bool& out_is_source_or_falling, bool& out_is_solid) -> float {
                            out_is_source_or_falling = false;
                            out_is_solid = false;
                            const auto f_sid = get_block_fast(fx, fy, fz);
                            if (f_sid == world::kAirStateId) {
                                return -1.0f;
                            }
                            const auto& fst = block_interner.get(f_sid);
                            if (detect_fluid_kind(fst) != fluid) {
                                out_is_solid = is_full_opaque_occluder(f_sid);
                                return -1.0f;
                            }
                            const auto ab_sid = get_block_fast(fx, fy + 1, fz);
                            if (ab_sid != world::kAirStateId &&
                                (detect_fluid_kind(block_interner.get(ab_sid)) == fluid ||
                                 is_ice_cap(ab_sid))) {
                                out_is_source_or_falling = true;
                                return 1.0f;
                            }
                            const int lvl = (fst.id == "minecraft:water" || fst.id == "minecraft:lava")
                                ? parse_small_int_prop(fst, "level", 0)
                                : 0;
                            if (lvl >= 8) {
                                out_is_source_or_falling = true;
                                return 1.0f;
                            }
                            if (lvl == 0) {
                                out_is_source_or_falling = true;
                            }
                            return static_cast<float>(std::clamp(8 - lvl, 1, 8)) / 9.0f;
                        };

                        auto corner_height = [&](int cx, int cz) -> float {
                            float sum = 0.0f;
                            float weight = 0.0f;
                            for (int dz = -1; dz <= 0; ++dz) {
                                for (int dx = -1; dx <= 0; ++dx) {
                                    const std::int32_t sx = wx + cx + dx;
                                    const std::int32_t sz = wz + cz + dz;
                                    const auto up_sid = get_block_fast(sx, wy + 1, sz);
                                    if (up_sid != world::kAirStateId &&
                                        (detect_fluid_kind(block_interner.get(up_sid)) == fluid ||
                                         is_ice_cap(up_sid))) {
                                        return 1.0f;
                                    }
                                    bool is_src = false;
                                    bool is_sol = false;
                                    const float ch = cell_fluid_height(sx, wy, sz, is_src, is_sol);
                                    if (ch >= 0.0f) {
                                        const float w = is_src ? 10.0f : 1.0f;
                                        sum += ch * w;
                                        weight += w;
                                    } else if (!is_sol) {
                                        weight += 1.0f;
                                    }
                                }
                            }
                            if (weight <= 0.0f) {
                                return 8.0f / 9.0f;
                            }
                            return std::clamp(sum / weight, 0.08f, 1.0f);
                        };

                        const float h00 = same_above ? 1.0f : corner_height(0, 0); // NW (x=0, z=0)
                        const float h01 = same_above ? 1.0f : corner_height(0, 1); // SW (x=0, z=1)
                        const float h11 = same_above ? 1.0f : corner_height(1, 1); // SE (x=1, z=1)
                        const float h10 = same_above ? 1.0f : corner_height(1, 0); // NE (x=1, z=0)

                        const bool is_sloped =
                            (std::fabs(h00 - h01) > 1e-3f) ||
                            (std::fabs(h00 - h11) > 1e-3f) ||
                            (std::fabs(h00 - h10) > 1e-3f);

                        // Top face (+Y)
                        if (!same_above) {
                            const std::array<Vec3, 4> top_c{{
                                {bx,        by + h00, bz},
                                {bx,        by + h01, bz + 1.0f},
                                {bx + 1.0f, by + h11, bz + 1.0f},
                                {bx + 1.0f, by + h10, bz},
                            }};
                            const Vec3 tn = compute_quad_normal(top_c[0], top_c[1], top_c[2]);
                            const std::string& top_tex = is_sloped ? ftex_flow : ftex_still;
                            const float umax = is_sloped ? flow_uv_scale : 1.0f;
                            const std::array<Vec2, 4> top_uv{{{0.0f, 0.0f}, {0.0f, umax}, {umax, umax}, {umax, 0.0f}}};
                            collector.emit_quad(top_tex, fbucket, top_c, tn, top_uv, fcolor, fluid_emissive);
                            // For real-time back-face-culled rendering (MMEP Vulkan), also emit water underside
                            // so water surface stays visible when flying underwater (skipped in double-sided export).
                            if (!options.deduplicate_double_sided_faces && fluid == FluidKind::Water) {
                                const std::array<Vec3, 4> under_c{{top_c[0], top_c[3], top_c[2], top_c[1]}};
                                const std::array<Vec2, 4> under_uv{{top_uv[0], top_uv[3], top_uv[2], top_uv[1]}};
                                collector.emit_quad(top_tex, fbucket, under_c, {-tn[0], -tn[1], -tn[2]}, under_uv, fcolor, fluid_emissive);
                            }
                        } else if (options.face_culling) {
                            ++result.stats.faces_culled;
                        }

                        // Bottom face (-Y)
                        {
                            const bool cull_void_dn = options.face_culling && options.cull_void_bottom &&
                                                      (wy <= options.world_min_y);
                            const auto dn_sid = cull_void_dn ? world::kAirStateId : get_block_fast(wx, wy - 1, wz);
                            const bool cull_dn = cull_void_dn ||
                                (options.face_culling && dn_sid != world::kAirStateId &&
                                 (detect_fluid_kind(block_interner.get(dn_sid)) == fluid ||
                                  is_full_opaque_occluder(dn_sid)));
                            if (!cull_dn) {
                                const std::array<Vec3, 4> bot_c{{
                                    {bx,        by, bz + 1.0f},
                                    {bx,        by, bz},
                                    {bx + 1.0f, by, bz},
                                    {bx + 1.0f, by, bz + 1.0f},
                                }};
                                collector.emit_quad(ftex_still, fbucket, bot_c, {0.0f, -1.0f, 0.0f}, full_uv, fcolor, fluid_emissive);
                            } else {
                                ++result.stats.faces_culled;
                            }
                        }

                        // Side faces (North, South, West, East) matching sloped corner heights cleanly
                        struct FluidSideSpec {
                            assets::Direction dir;
                            float x0, z0, h_left;
                            float x1, z1, h_right;
                        };
                        const FluidSideSpec sides[4] = {
                            {assets::Direction::North, 1.0f, 0.0f, h10, 0.0f, 0.0f, h00},
                            {assets::Direction::South, 0.0f, 1.0f, h01, 1.0f, 1.0f, h11},
                            {assets::Direction::West,  0.0f, 0.0f, h00, 0.0f, 1.0f, h01},
                            {assets::Direction::East,  1.0f, 1.0f, h11, 1.0f, 0.0f, h10},
                        };
                        for (const auto& s : sides) {
                            const auto off = direction_offset(s.dir);
                            const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                            if (options.face_culling && n_sid != world::kAirStateId) {
                                if (detect_fluid_kind(block_interner.get(n_sid)) == fluid ||
                                    is_ice_cap(n_sid) ||
                                    is_full_opaque_occluder(n_sid)) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                            }
                            const std::array<Vec3, 4> sc{{
                                {bx + s.x0, by + s.h_left,  bz + s.z0},
                                {bx + s.x0, by,             bz + s.z0},
                                {bx + s.x1, by,             bz + s.z1},
                                {bx + s.x1, by + s.h_right, bz + s.z1},
                            }};
                            const std::array<Vec2, 4> suv{{
                                {0.0f,          (1.0f - s.h_left)  * flow_uv_scale},
                                {0.0f,          flow_uv_scale},
                                {flow_uv_scale, flow_uv_scale},
                                {flow_uv_scale, (1.0f - s.h_right) * flow_uv_scale},
                            }};
                            const Vec3 sn{static_cast<float>(off.dx), 0.0f, static_cast<float>(off.dz)};
                            collector.emit_quad(ftex_flow, fbucket, sc, sn, suv, fcolor, fluid_emissive);
                        }
                        continue;
                    }
                }

                // 1b. Barrier blocks (minecraft:barrier) — crisp inset 6-face Cutout cube (zero intersecting cross-plane clutter)
                if (st.id == "minecraft:barrier") {
                    if (!options.show_barrier_blocks) {
                        continue;
                    }
                    const std::string btex = has_barrier_tex
                        ? "minecraft:item/barrier"
                        : "mmep:barrier_fallback";
                    const std::array<Vec2, 4> uv_full = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                    constexpr float kPad = 0.07f;
                    const Vec3 blo{kPad, kPad, kPad};
                    const Vec3 bhi{1.0f - kPad, 1.0f - kPad, 1.0f - kPad};
                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        auto corners = build_face_corners(blo, bhi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        const auto off = direction_offset(dir);
                        const Vec3 n{static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                        collector.emit_quad(btex, assets::AlphaClass::Cutout, corners, n, uv_full, {255, 255, 255, 255});
                    }
                    continue;
                }

                // 2. Standard JSON / Forge OBJ block models
                // Pre-1.13 chunks (DataVersion < 1451) do not serialize computed north/east/south/west
                // blockstate connections for fences, panes, iron bars, walls, redstone wire, or double chests.
                const std::map<std::string, std::string>* effective_props = &st.properties;
                std::map<std::string, std::string> dynamic_props;
                const bool is_pre113_redstone =
                    (st.id == "minecraft:redstone_wire") &&
                    !st.properties.contains("north") &&
                    !st.properties.contains("east") &&
                    !st.properties.contains("south") &&
                    !st.properties.contains("west");
                const bool is_pre113_chest =
                    (st.id == "minecraft:chest" || st.id == "minecraft:trapped_chest") &&
                    !st.properties.contains("type");
                const bool need_dyn_connect =
                    (is_connectable_fence_id(st.id) ||
                     is_glass_pane_or_bars(st.id) ||
                     is_connectable_wall_id(st.id)) &&
                    !st.properties.contains("north") &&
                    !st.properties.contains("east") &&
                    !st.properties.contains("south") &&
                    !st.properties.contains("west");
                if (need_dyn_connect) {
                    dynamic_props = st.properties;
                    const bool is_fence = is_connectable_fence_id(st.id);
                    const bool is_pane = is_glass_pane_or_bars(st.id);
                    const bool is_wall = is_connectable_wall_id(st.id);
                    auto connects_to = [&](std::int32_t nx, std::int32_t ny, std::int32_t nz) -> bool {
                        const auto n_sid = get_block_fast(nx, ny, nz);
                        if (n_sid == world::kAirStateId) {
                            return false;
                        }
                        if (is_full_opaque_occluder(n_sid) || is_full_geometry_cube(n_sid)) {
                            return true;
                        }
                        const auto& nid = block_interner.get(n_sid).id;
                        if (is_fence) {
                            return is_connectable_fence_id(nid) || nid.ends_with("_fence_gate");
                        }
                        if (is_pane) {
                            return is_glass_pane_or_bars(nid);
                        }
                        if (is_wall) {
                            return is_connectable_wall_id(nid) || nid.ends_with("_fence_gate");
                        }
                        return false;
                    };
                    if (is_wall) {
                        dynamic_props["north"] = connects_to(wx, wy, wz - 1) ? "low" : "none";
                        dynamic_props["east"]  = connects_to(wx + 1, wy, wz) ? "low" : "none";
                        dynamic_props["south"] = connects_to(wx, wy, wz + 1) ? "low" : "none";
                        dynamic_props["west"]  = connects_to(wx - 1, wy, wz) ? "low" : "none";
                        if (!dynamic_props.contains("up")) {
                            const bool straight_ns = (dynamic_props["north"] != "none" && dynamic_props["south"] != "none" &&
                                                      dynamic_props["east"] == "none" && dynamic_props["west"] == "none");
                            const bool straight_ew = (dynamic_props["east"] != "none" && dynamic_props["west"] != "none" &&
                                                      dynamic_props["north"] == "none" && dynamic_props["south"] == "none");
                            dynamic_props["up"] = (straight_ns || straight_ew) ? "false" : "true";
                        }
                    } else {
                        dynamic_props["north"] = connects_to(wx, wy, wz - 1) ? "true" : "false";
                        dynamic_props["east"]  = connects_to(wx + 1, wy, wz) ? "true" : "false";
                        dynamic_props["south"] = connects_to(wx, wy, wz + 1) ? "true" : "false";
                        dynamic_props["west"]  = connects_to(wx - 1, wy, wz) ? "true" : "false";
                    }
                    effective_props = &dynamic_props;
                } else if (is_pre113_redstone) {
                    dynamic_props = st.properties;
                    auto is_redstone_connectable = [&](world::RuntimeStateId n_sid) -> bool {
                        if (n_sid == world::kAirStateId) return false;
                        const auto& nid = block_interner.get(n_sid).id;
                        return nid == "minecraft:redstone_wire" ||
                               nid == "minecraft:redstone_torch" ||
                               nid == "minecraft:redstone_wall_torch" ||
                               nid == "minecraft:redstone_block" ||
                               nid == "minecraft:repeater" ||
                               nid == "minecraft:comparator" ||
                               nid == "minecraft:lever" ||
                               nid == "minecraft:observer" ||
                               nid == "minecraft:daylight_detector" ||
                               nid == "minecraft:target" ||
                               nid == "minecraft:tripwire_hook" ||
                               nid == "minecraft:trapped_chest" ||
                               nid == "minecraft:lectern" ||
                               nid == "minecraft:lightning_rod" ||
                               nid.ends_with("_button") ||
                               nid.ends_with("_pressure_plate");
                    };
                    const bool above_blocked = is_full_opaque_occluder(get_block_fast(wx, wy + 1, wz));
                    auto rs_conn = [&](std::int32_t dx, std::int32_t dz) -> std::string {
                        const auto side_sid = get_block_fast(wx + dx, wy, wz + dz);
                        if (is_redstone_connectable(side_sid)) {
                            return "side";
                        }
                        if (!above_blocked && is_full_opaque_occluder(side_sid)) {
                            const auto up_sid = get_block_fast(wx + dx, wy + 1, wz + dz);
                            if (up_sid != world::kAirStateId &&
                                block_interner.get(up_sid).id == "minecraft:redstone_wire") {
                                return "up";
                            }
                        }
                        if (!is_full_opaque_occluder(side_sid)) {
                            const auto dn_sid = get_block_fast(wx + dx, wy - 1, wz + dz);
                            if (dn_sid != world::kAirStateId &&
                                block_interner.get(dn_sid).id == "minecraft:redstone_wire") {
                                return "side";
                            }
                        }
                        return "none";
                    };
                    dynamic_props["north"] = rs_conn(0, -1);
                    dynamic_props["east"]  = rs_conn(1, 0);
                    dynamic_props["south"] = rs_conn(0, 1);
                    dynamic_props["west"]  = rs_conn(-1, 0);
                    effective_props = &dynamic_props;
                } else if (is_pre113_chest) {
                    auto fit = st.properties.find("facing");
                    const std::string_view cf = (fit != st.properties.end()) ? std::string_view(fit->second) : "north";
                    // Relative to chest front `cf`, compute neighbor offsets for chest's own left/right partner
                    std::int32_t ldx = 0, ldz = 0; // Partner sits here if THIS chest is `left` (partner is `right`)
                    if (cf == "north")      { ldx = 1;  ldz = 0; }
                    else if (cf == "south") { ldx = -1; ldz = 0; }
                    else if (cf == "east")  { ldx = 0;  ldz = 1; }
                    else if (cf == "west")  { ldx = 0;  ldz = -1; }
                    auto same_chest_at = [&](std::int32_t nx, std::int32_t nz) -> bool {
                        const auto n_sid = get_block_fast(nx, wy, nz);
                        if (n_sid == world::kAirStateId) return false;
                        const auto& nst = block_interner.get(n_sid);
                        if (nst.id != st.id) return false;
                        auto nfit = nst.properties.find("facing");
                        const std::string_view ncf = (nfit != nst.properties.end()) ? std::string_view(nfit->second) : "north";
                        return ncf == cf;
                    };
                    const bool partner_at_left_seam = same_chest_at(wx + ldx, wz + ldz);
                    const bool partner_at_right_seam = same_chest_at(wx - ldx, wz - ldz);
                    if (partner_at_left_seam || partner_at_right_seam) {
                        dynamic_props = st.properties;
                        dynamic_props["type"] = partner_at_left_seam ? "left" : "right";
                        effective_props = &dynamic_props;
                    }
                }
                ScopedSeparatedGuard sep_guard{collector};
                bool self_is_separated_anim = false;
                AnimatableCategory self_anim_cat = AnimatableCategory::None;
                world::BlockPos self_anim_group_pos{wx, wy, wz};
                bool split_chest_lid_only = false;
                world::BlockPos chest_lid_group_pos{wx, wy, wz};
                Vec3 chest_lid_pivot_local{bx + 0.5f, by + (9.0f / 16.0f), bz + 0.5f};
                std::string chest_lid_obj_name;
                if (options.animatable_split.any_category_enabled()) {
                    const auto anim_cat = classify_animatable_block(st.id);
                    if (options.animatable_split.is_category_enabled(anim_cat) &&
                        (options.animatable_split.id_substring.empty() ||
                         contains_ci_ascii(st.id, options.animatable_split.id_substring))) {
                        world::BlockPos group_pos{wx, wy, wz};
                        float piv_bx = bx;
                        float piv_by = by;
                        float piv_bz = bz;
                        if (anim_cat == AnimatableCategory::Door) {
                            if (auto hit = st.properties.find("half");
                                hit != st.properties.end() && hit->second == "upper") {
                                group_pos.y = wy - 1;
                                piv_by = by - 1.0f;
                            }
                        } else if (anim_cat == AnimatableCategory::Chest) {
                            // Group double chests (type=left + type=right) under the canonical `left` half
                            // so both lid halves rotate together as one unified hinged lid!
                            auto tit = effective_props->find("type");
                            if (tit != effective_props->end() && tit->second == "right") {
                                auto fit = effective_props->find("facing");
                                const std::string_view f = (fit != effective_props->end()) ? std::string_view(fit->second) : "north";
                                if (f == "north")      { group_pos.x -= 1; piv_bx -= 1.0f; }
                                else if (f == "south") { group_pos.x += 1; piv_bx += 1.0f; }
                                else if (f == "east")  { group_pos.z -= 1; piv_bz -= 1.0f; }
                                else if (f == "west")  { group_pos.z += 1; piv_bz += 1.0f; }
                            }
                        }
                        // Evaluate spatial mask on canonical group_pos (lower half of 2-block doors / left half of double chests)
                        // so a boundary plane NEVER splits a door or double chest into half-static / half-animatable!
                        if (passes_animatable_spatial_mask(group_pos.x, group_pos.y, group_pos.z, options.animatable_split)) {
                            world::BlockState anim_st_copy;
                            const world::BlockState* pivot_st = &st;
                            if (effective_props != &st.properties) {
                                anim_st_copy.id = st.id;
                                anim_st_copy.properties = *effective_props;
                                pivot_st = &anim_st_copy;
                            }
                            const Vec3 pivot_local = compute_animatable_pivot_local(anim_cat, *pivot_st, piv_bx, piv_by, piv_bz);
                            const std::string obj_name = make_separated_object_name(anim_cat, st.id, group_pos);
                            if (anim_cat == AnimatableCategory::Chest) {
                                // Keep chest base static in the world; attach ONLY lid + lock to the rear hinge node!
                                split_chest_lid_only = true;
                                chest_lid_group_pos = group_pos;
                                chest_lid_pivot_local = pivot_local;
                                chest_lid_obj_name = obj_name;
                            } else {
                                self_is_separated_anim = true;
                                self_anim_cat = anim_cat;
                                self_anim_group_pos = group_pos;
                                collector.begin_separated(
                                    group_pos,
                                    obj_name,
                                    animatable_category_name(anim_cat),
                                    pivot_local,
                                    options.animatable_split.max_separated_objects);
                            }
                        }
                    }
                }

                const auto pos_hash = assets::hash_block_position(wx, wy, wz);
                std::string resolve_block_id = st.id;
                const assets::AdapterTintSpec* adapter_tint_override = nullptr;
                std::optional<assets::AlphaClass> adapter_alpha_override;
                if (options.adapters != nullptr) {
                    if (const auto* alias = options.adapters->find_block_alias(st.id)) {
                        resolve_block_id = alias->target_block_id;
                        if (!alias->property_overrides.empty()) {
                            if (effective_props != &dynamic_props) {
                                dynamic_props = st.properties;
                                effective_props = &dynamic_props;
                            }
                            for (const auto& [pk, pv] : alias->property_overrides) {
                                dynamic_props[pk] = pv;
                            }
                        }
                        if (alias->tint.has_value()) {
                            adapter_tint_override = &(*alias->tint);
                        }
                    }
                    if (adapter_tint_override == nullptr) {
                        adapter_tint_override = options.adapters->find_block_tint(st.id);
                    }
                    adapter_alpha_override = options.adapters->find_alpha_override(st.id);
                }
                const auto app = models.resolve(resolve_block_id, *effective_props, pos_hash);
                // Dispatch modular C++ mod codecs (LittleTiles, Chisels & Bits, Yuushya, Create, FramedBlocks, Parametric API v2, Fusion/CTM)
                if (active_mod_codecs.codec_count() > 0 && !is_skipped_technical_block(st.id, options)) {
                    const world::RawBlockEntity* mod_be = nullptr;
                    if (!mod_be_map.empty()) {
                        if (auto mbit = mod_be_map.find(world::BlockPos{wx, wy, wz}); mbit != mod_be_map.end()) {
                            mod_be = mbit->second;
                        }
                    }
                    if (active_mod_codecs.find_codec(st.id, mod_be, &app, options.adapters) != nullptr) {
                        mod_codecs::ModCodecContext cctx{};
                        cctx.pos = {wx, wy, wz};
                        cctx.local_base = {bx, by, bz};
                        cctx.state = &st;
                        cctx.block_entity = mod_be;
                        cctx.appearance = &app;
                        cctx.block_interner = &block_interner;
                        cctx.models = &models;
                        cctx.textures = &textures;
                        cctx.biomes = &biomes;
                        cctx.adapters = options.adapters;
                        cctx.face_culling = options.face_culling;
                        cctx.solid_leaves = options.solid_leaves;
                        cctx.cull_void_bottom = options.cull_void_bottom;
                        cctx.world_min_y = options.world_min_y;
                        cctx.host_ctx = &mod_codec_host;
                        cctx.get_block_fn = [](void* h, std::int32_t x, std::int32_t y, std::int32_t z) {
                            return (*static_cast<ModCodecHost*>(h)->get_block_ptr)(x, y, z);
                        };
                        cctx.is_full_opaque_neighbor_fn = [](void* h, world::RuntimeStateId nsid) {
                            return (*static_cast<ModCodecHost*>(h)->is_opaque_ptr)(nsid);
                        };
                        cctx.sample_biome_tint_fn = [](void* h,
                                                       std::int32_t tx,
                                                       std::int32_t ty,
                                                       std::int32_t tz,
                                                       assets::BlockTintKind tk,
                                                       const world::BlockState* tst,
                                                       int ti) {
                            return (*static_cast<ModCodecHost*>(h)->sample_tint_ptr)(tx, ty, tz, tk, tst, ti);
                        };
                        if (active_mod_codecs.try_emit_block(cctx, mod_quad_emitter)) {
                            continue;
                        }
                    }
                }
                const bool is_direct_entity =
                    (st.id != "minecraft:piston_head") &&
                    (st.id.ends_with("chest") ||
                     st.id.ends_with("_bed") ||
                     st.id.ends_with("_banner") ||
                     st.id.find("shulker_box") != std::string_view::npos ||
                     st.id.ends_with("_sign") ||
                     st.id == "minecraft:conduit" ||
                     st.id == "minecraft:decorated_pot" ||
                     st.id.find("copper_golem_statue") != std::string_view::npos ||
                     st.id.ends_with("_skull") ||
                     st.id.ends_with("_head"));
                if (app.is_missing_fallback && !is_direct_entity) {
                    if (is_skipped_technical_block(st.id, options)) {
                        continue;
                    }
                    ++result.stats.missing_model_blocks;
                    ++result.stats.missing_block_counts[st.id];
                    if (!options.emit_missing_cubes || options.missing_block_mode == MissingBlockMode::Exclude) {
                        continue;
                    }
                    const bool sep_missing = (options.missing_block_mode == MissingBlockMode::SeparateNode);
                    ScopedSeparatedGuard missing_sep_guard{collector};
                    if (sep_missing) {
                        collector.end_separated();
                        collector.begin_separated_named("MMEP_Missing_Blocks", "MissingBlocks", {0.0f, 0.0f, 0.0f});
                    }
                    const bool use_highlight = options.highlight_missing_blocks;
                    const bool use_colorized = !use_highlight && options.colorize_missing_blocks;
                    bool use_biome = false;
                    TintKind tk = TintKind::Grass;
                    std::array<std::uint8_t, 4> col = use_highlight
                        ? std::array<std::uint8_t, 4>{255, 64, 224, 255}
                        : (use_colorized
                               ? procedural_fallback_block_color(st, use_biome, tk)
                               : std::array<std::uint8_t, 4>{255, 0, 255, 255});
                    if (use_colorized && use_biome) {
                        const auto tint = sample_blended_tint(wx, wy, wz, tk);
                        col[0] = static_cast<std::uint8_t>((static_cast<unsigned>(col[0]) * tint[0]) / 255U);
                        col[1] = static_cast<std::uint8_t>((static_cast<unsigned>(col[1]) * tint[1]) / 255U);
                        col[2] = static_cast<std::uint8_t>((static_cast<unsigned>(col[2]) * tint[2]) / 255U);
                    }
                    const std::string fallback_tex = use_highlight
                        ? "mmep:solid_fallback"
                        : (use_colorized ? "mmep:solid_fallback" : "mmep:missing");
                    const assets::AlphaClass fallback_bucket =
                        (col[3] < 250) ? assets::AlphaClass::Translucent : assets::AlphaClass::Opaque;
                    const std::uint8_t missing_emissive = use_highlight ? std::uint8_t{15} : std::uint8_t{0};

                    // Tiny 0.001 inset when separated so placeholder faces never Z-fight with adjacent solid walls
                    const float m_pad = sep_missing ? 0.001f : 0.0f;
                    const Vec3 lo{m_pad, m_pad, m_pad};
                    const Vec3 hi{1.0f - m_pad, 1.0f - m_pad, 1.0f - m_pad};
                    const std::array<Vec2, 4> full_uv = (fallback_tex == "mmep:solid_fallback")
                        ? std::array<Vec2, 4>{{{0.5f, 0.5f}, {0.5f, 0.5f}, {0.5f, 0.5f}, {0.5f, 0.5f}}}
                        : std::array<Vec2, 4>{{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                    for (int di = 0; di < 6; ++di) {
                        const auto dir = static_cast<assets::Direction>(di);
                        if (options.face_culling && options.cull_void_bottom &&
                            dir == assets::Direction::Down && wy <= options.world_min_y) {
                            ++result.stats.faces_culled;
                            continue;
                        }
                        const auto off = direction_offset(dir);
                        const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                        if (options.face_culling && !sep_missing && !self_is_separated_anim && n_sid != world::kAirStateId) {
                            if (is_full_opaque_occluder(n_sid) || n_sid == sid) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                        }
                        auto corners = build_face_corners(lo, hi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        collector.emit_quad(
                            fallback_tex,
                            fallback_bucket,
                            corners,
                            {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)},
                            full_uv,
                            col,
                            missing_emissive);
                    }
                    continue;
                }

                const TintKind tint_kind = assets::classify_block_tint(st.id);

                bool emitted_any_model_geo = false;
                std::string builtin_particle_tex;

                for (std::size_t part_idx = 0; part_idx < app.parts.size(); ++part_idx) {
                    const auto& part = app.parts[part_idx];
                    if (!part.model) {
                        continue;
                    }
                    const auto& model = *part.model;
                    if (builtin_particle_tex.empty()) {
                        if (auto pit = model.textures.find("particle"); pit != model.textures.end()) {
                            builtin_particle_tex = pit->second;
                        }
                    }

                    // 2a. Custom Forge/NeoForge OBJ triangles
                    for (const auto& tri : model.obj_triangles) {
                        emitted_any_model_geo = true;
                        std::array<Vec3, 3> tp{};
                        std::array<Vec3, 3> tn{};
                        bool tri_finite = true;
                        for (std::size_t k = 0; k < 3; ++k) {
                            Vec3 p = rotate_point_variant(tri.pos[k], part.rot_x, part.rot_y, part.rot_z);
                            tp[k] = {p[0] + bx, p[1] + by, p[2] + bz};
                            if (!std::isfinite(tp[k][0]) || !std::isfinite(tp[k][1]) || !std::isfinite(tp[k][2])) {
                                tri_finite = false;
                                break;
                            }
                        }
                        if (!tri_finite) continue;
                        const Vec3 geo_n = compute_quad_normal(tp[0], tp[1], tp[2]);
                        for (std::size_t k = 0; k < 3; ++k) {
                            Vec3 n = rotate_point_variant(
                                {tri.normal[k][0] + 0.5f, tri.normal[k][1] + 0.5f, tri.normal[k][2] + 0.5f},
                                part.rot_x, part.rot_y, part.rot_z);
                            const float nx = n[0] - 0.5f;
                            const float ny = n[1] - 0.5f;
                            const float nz = n[2] - 0.5f;
                            const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
                            if (std::isfinite(nlen) && nlen > 1e-6f) {
                                tn[k] = {nx / nlen, ny / nlen, nz / nlen};
                            } else {
                                tn[k] = geo_n;
                            }
                        }
                        std::string tex_id;
                        if (tri.material.find(':') != std::string::npos && tri.material.find('/') != std::string::npos) {
                            tex_id = tri.material;
                        } else if (auto it = model.textures.find(tri.material); it != model.textures.end()) {
                            tex_id = it->second;
                        } else if (auto pit = model.textures.find("particle"); pit != model.textures.end()) {
                            tex_id = pit->second;
                        }
                        if (!tex_id.empty() && options.adapters != nullptr) {
                            if (auto alias = options.adapters->find_texture_alias(tex_id)) {
                                tex_id = std::string(*alias);
                            }
                        }
                        collector.emit_triangle(tex_id, tp, tn, tri.uv, {255, 255, 255, 255});
                    }

                    // 2b. Standard cuboid elements
                    const bool self_is_opaque = is_full_opaque_occluder(sid);
                    const bool self_is_leaves = assets::is_leaves_block_id(st.id);
                    const bool self_is_pane = is_glass_pane_or_bars(st.id);

                    std::vector<std::uint8_t> consumed_overlay_face;
                    if (options.deduplicate_double_sided_faces && model.elements.size() > 1) {
                        consumed_overlay_face.assign(model.elements.size() * 6ULL, 0U);
                    }

                    for (std::size_t elem_idx = 0; elem_idx < model.elements.size(); ++elem_idx) {
                        emitted_any_model_geo = true;
                        const auto& elem = model.elements[elem_idx];

                        // Skip exact duplicate cuboid elements inside the same model
                        // (e.g. Mojang's duplicated element in vanilla flowerbed_2.json),
                        // preventing black coplanar Z-fighting in path tracers like Blender Cycles.
                        bool is_duplicate_elem = false;
                        if (elem_idx > 0 && !elem.rotation.has_value()) {
                            for (std::size_t prev_idx = 0; prev_idx < elem_idx; ++prev_idx) {
                                const auto& pe = model.elements[prev_idx];
                                if (!pe.rotation.has_value() && pe.from == elem.from && pe.to == elem.to) {
                                    bool same_faces = true;
                                    for (int k = 0; k < 6; ++k) {
                                        const auto& f0 = pe.faces[static_cast<std::size_t>(k)];
                                        const auto& f1 = elem.faces[static_cast<std::size_t>(k)];
                                        if (f0.has_value() != f1.has_value()) {
                                            same_faces = false;
                                            break;
                                        }
                                        if (f0.has_value() &&
                                            (f0->texture != f1->texture ||
                                             f0->uv != f1->uv ||
                                             f0->tintindex != f1->tintindex)) {
                                            same_faces = false;
                                            break;
                                        }
                                    }
                                    if (same_faces) {
                                        is_duplicate_elem = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (is_duplicate_elem) {
                            continue;
                        }

                        const Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                        const Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};

                        const bool is_zero_thick_plane =
                            (std::fabs(hi[0] - lo[0]) < 1e-4f) ||
                            (std::fabs(hi[1] - lo[1]) < 1e-4f) ||
                            (std::fabs(hi[2] - lo[2]) < 1e-4f);
                        const bool is_micro_skin_elem =
                            !is_zero_thick_plane &&
                            ((std::fabs(hi[0] - lo[0]) < 0.005f * kInv16) ||
                             (std::fabs(hi[1] - lo[1]) < 0.005f * kInv16) ||
                             (std::fabs(hi[2] - lo[2]) < 0.005f * kInv16));

                        for (int di = 0; di < 6; ++di) {
                            if (!consumed_overlay_face.empty() &&
                                consumed_overlay_face[elem_idx * 6ULL + static_cast<std::size_t>(di)] != 0U) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                            const auto& face_opt = elem.faces[static_cast<std::size_t>(di)];
                            if (!face_opt.has_value()) {
                                continue;
                            }
                            const auto& face = *face_opt;
                            const auto base_dir = static_cast<assets::Direction>(di);

                            // Skip degenerate zero-area edge slivers exported by Blockbench on flat 0-thickness planes
                            // (e.g. modded clover petals or fallen leaves where one axis span is 0.0).
                            if (is_zero_thick_plane) {
                                const float sx = std::fabs(hi[0] - lo[0]);
                                const float sy = std::fabs(hi[1] - lo[1]);
                                const float sz = std::fabs(hi[2] - lo[2]);
                                const bool degenerate_face =
                                    ((base_dir == assets::Direction::Down || base_dir == assets::Direction::Up) && (sx < 1e-4f || sz < 1e-4f)) ||
                                    ((base_dir == assets::Direction::North || base_dir == assets::Direction::South) && (sx < 1e-4f || sy < 1e-4f)) ||
                                    ((base_dir == assets::Direction::West || base_dir == assets::Direction::East) && (sy < 1e-4f || sz < 1e-4f));
                                if (degenerate_face) {
                                    continue;
                                }
                            }

                            const auto world_face_dir = rotate_direction(base_dir, part.rot_x, part.rot_y, part.rot_z);

                            // For double-sided raytracers (Blender Cycles OBJ/GLB), avoid emitting back-to-back twin faces
                            // on zero-thickness cross plants (dripstone/poppy/grass/chain/lantern/bamboo/sculk_vein)
                            // and thin powder_snow shells.
                            if (options.deduplicate_double_sided_faces) {
                                const auto opp_dir = opposite_direction(base_dir);
                                const auto& opp_face = elem.faces[static_cast<std::size_t>(opp_dir)];
                                if (is_zero_thick_plane &&
                                    opp_face.has_value() &&
                                    is_negative_axis_dir(base_dir) &&
                                    opp_face->texture == face.texture &&
                                    opp_face->tintindex == face.tintindex &&
                                    opp_face->cullface == face.cullface) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                                if (is_micro_skin_elem &&
                                    face.cullface.has_value() &&
                                    *face.cullface != base_dir &&
                                    elem.faces[static_cast<std::size_t>(*face.cullface)].has_value()) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                            }

                            // Determine effective cull direction (includes implicit up/down boundary culling for glass panes/bars)
                            std::optional<assets::Direction> eff_cull_dir = face.cullface;
                            if (!eff_cull_dir.has_value() && self_is_pane) {
                                if (base_dir == assets::Direction::Up && std::fabs(hi[1] - 1.0f) < 1e-3f) {
                                    eff_cull_dir = assets::Direction::Up;
                                } else if (base_dir == assets::Direction::Down && std::fabs(lo[1]) < 1e-3f) {
                                    eff_cull_dir = assets::Direction::Down;
                                }
                            }

                            // Face culling against rotated neighbor direction (and optional void-bottom culling).
                            // Oversized modded elements overhanging outside [0..1] cannot be fully occluded by a single 1x1 neighbor.
                            const bool elem_within_unit_cube =
                                (lo[0] >= -1e-3f && hi[0] <= 1.0f + 1e-3f &&
                                 lo[1] >= -1e-3f && hi[1] <= 1.0f + 1e-3f &&
                                 lo[2] >= -1e-3f && hi[2] <= 1.0f + 1e-3f);
                            bool leaf_cross_species_inset = false;
                            if (options.face_culling && eff_cull_dir.has_value() && elem_within_unit_cube) {
                                const auto world_cull_dir = rotate_direction(
                                    *eff_cull_dir, part.rot_x, part.rot_y, part.rot_z);
                                if (options.cull_void_bottom &&
                                    world_cull_dir == assets::Direction::Down &&
                                    wy <= options.world_min_y) {
                                    ++result.stats.faces_culled;
                                    continue;
                                }
                                const auto off = direction_offset(world_cull_dir);
                                const std::int32_t nwx = wx + off.dx;
                                const std::int32_t nwy = wy + off.dy;
                                const std::int32_t nwz = wz + off.dz;
                                const auto n_sid = get_block_fast(nwx, nwy, nwz);
                                if (n_sid != world::kAirStateId) {
                                    bool culled = false;
                                    if (self_is_separated_anim) {
                                        // Separated animatable blocks MUST NOT cull faces against static neighbors
                                        // (otherwise opening doors/trapdoors/levers in Blender reveals hollow missing end-caps!).
                                        // Only cull the internal seam between paired halves of the SAME animatable group (e.g. door upper/lower).
                                        const auto& n_st = block_interner.get(n_sid);
                                        if (self_anim_cat == AnimatableCategory::Door &&
                                            classify_animatable_block(n_st.id) == AnimatableCategory::Door &&
                                            n_st.id == st.id) {
                                            world::BlockPos n_group{nwx, nwy, nwz};
                                            if (auto nh = n_st.properties.find("half");
                                                nh != n_st.properties.end() && nh->second == "upper") {
                                                n_group.y = nwy - 1;
                                            }
                                            if (n_group == self_anim_group_pos) {
                                                culled = true;
                                            }
                                        }
                                    } else {
                                        culled = is_full_opaque_occluder(n_sid);
                                        if (!culled) {
                                            const auto& n_st = block_interner.get(n_sid);
                                            if (self_is_pane) {
                                                // Cull internal pane edges between stacked/connected identical glass panes or bars
                                                if (n_st.id == st.id) {
                                                    culled = true;
                                                }
                                            } else if (self_is_leaves) {
                                                if (options.solid_leaves && assets::is_leaves_block_id(n_st.id)) {
                                                    culled = true;
                                                } else if (options.deduplicate_double_sided_faces &&
                                                           assets::is_leaves_block_id(n_st.id) &&
                                                           is_negative_axis_dir(world_cull_dir)) {
                                                    if (n_st.id == st.id) {
                                                        // Emit only 1 shared face between identical adjacent leaves (+X/+Y/+Z)
                                                        culled = true;
                                                    } else {
                                                        // Different leaf species touching: micro-inset negative face inward
                                                        // so double-sided Blender materials never Z-fight at the shared plane.
                                                        leaf_cross_species_inset = true;
                                                    }
                                                }
                                            } else if (!self_is_opaque && app.is_full_opaque_cube) {
                                                // Cull internal faces ONLY between identical non-opaque full cubes (glass/ice/slime),
                                                // NEVER culling opaque snow[layers=8] or slab[type=double] against partial variants!
                                                if (n_st.id == st.id && is_full_geometry_cube(n_sid)) {
                                                    culled = true;
                                                }
                                            }
                                        }
                                    }
                                    if (culled) {
                                        ++result.stats.faces_culled;
                                        continue;
                                    }
                                }
                            }

                            auto corners = build_face_corners(lo, hi, base_dir);
                            for (auto& p : corners) {
                                if (elem.rotation.has_value()) {
                                    p = rotate_point_element(p, *elem.rotation);
                                }
                                p = rotate_point_variant(p, part.rot_x, part.rot_y, part.rot_z);
                            }

                            // Detect coplanar overlapping faces inside the same model:
                            // 1) Exact same-box overlays (grass_block_side_overlay, redstone_dust_overlay)
                            // 2) Overlapping sub-elements on the same plane (modded Blockbench furniture/lockers/straps/papers)
                            std::size_t coplanar_layer_index = 0;
                            bool exact_same_box_overlay = false;
                            bool skip_exact_duplicate_face = false;
                            if (elem_idx > 0) {
                                auto face_plane_and_rect = [](const std::array<float, 3>& f,
                                                              const std::array<float, 3>& t,
                                                              assets::Direction d) noexcept
                                    -> std::array<float, 5> {
                                    const float x0 = std::min(f[0], t[0]);
                                    const float x1 = std::max(f[0], t[0]);
                                    const float y0 = std::min(f[1], t[1]);
                                    const float y1 = std::max(f[1], t[1]);
                                    const float z0 = std::min(f[2], t[2]);
                                    const float z1 = std::max(f[2], t[2]);
                                    switch (d) {
                                        case assets::Direction::Down:  return {y0, x0, x1, z0, z1};
                                        case assets::Direction::Up:    return {y1, x0, x1, z0, z1};
                                        case assets::Direction::North: return {z0, x0, x1, y0, y1};
                                        case assets::Direction::South: return {z1, x0, x1, y0, y1};
                                        case assets::Direction::West:  return {x0, z0, z1, y0, y1};
                                        case assets::Direction::East:  return {x1, z0, z1, y0, y1};
                                    }
                                    return {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
                                };
                                const auto cur_pr = face_plane_and_rect(elem.from, elem.to, base_dir);
                                for (std::size_t prev_idx = 0; prev_idx < elem_idx; ++prev_idx) {
                                    const auto& pe = model.elements[prev_idx];
                                    const auto& pf_opt = pe.faces[static_cast<std::size_t>(di)];
                                    if (!pf_opt.has_value() ||
                                        pe.rotation.has_value() != elem.rotation.has_value()) {
                                        continue;
                                    }
                                    bool rot_eq = true;
                                    if (pe.rotation.has_value()) {
                                        rot_eq = (pe.rotation->is_euler == elem.rotation->is_euler &&
                                                  pe.rotation->rescale == elem.rotation->rescale &&
                                                  pe.rotation->axis == elem.rotation->axis &&
                                                  pe.rotation->origin == elem.rotation->origin &&
                                                  std::fabs(pe.rotation->angle - elem.rotation->angle) < 1e-4f &&
                                                  std::fabs(pe.rotation->euler_deg[0] - elem.rotation->euler_deg[0]) < 1e-4f &&
                                                  std::fabs(pe.rotation->euler_deg[1] - elem.rotation->euler_deg[1]) < 1e-4f &&
                                                  std::fabs(pe.rotation->euler_deg[2] - elem.rotation->euler_deg[2]) < 1e-4f);
                                    }
                                    if (!rot_eq) {
                                        continue;
                                    }
                                    const auto prev_pr = face_plane_and_rect(pe.from, pe.to, base_dir);
                                    if (std::fabs(cur_pr[0] - prev_pr[0]) > 1e-3f) {
                                        continue;
                                    }
                                    const float ov_u = std::min(cur_pr[2], prev_pr[2]) - std::max(cur_pr[1], prev_pr[1]);
                                    const float ov_v = std::min(cur_pr[4], prev_pr[4]) - std::max(cur_pr[3], prev_pr[3]);
                                    if (ov_u > 1e-3f && ov_v > 1e-3f) {
                                        const bool same_rect =
                                            std::fabs(cur_pr[1] - prev_pr[1]) < 1e-3f &&
                                            std::fabs(cur_pr[2] - prev_pr[2]) < 1e-3f &&
                                            std::fabs(cur_pr[3] - prev_pr[3]) < 1e-3f &&
                                            std::fabs(cur_pr[4] - prev_pr[4]) < 1e-3f;
                                        if (same_rect &&
                                            pf_opt->texture == face.texture &&
                                            pf_opt->uv == face.uv &&
                                            pf_opt->tintindex == face.tintindex &&
                                            pf_opt->rotation == face.rotation) {
                                            skip_exact_duplicate_face = true;
                                            break;
                                        }
                                        ++coplanar_layer_index;
                                        if (pe.from == elem.from && pe.to == elem.to) {
                                            exact_same_box_overlay = true;
                                        }
                                    }
                                }
                            }
                            if (skip_exact_duplicate_face) {
                                ++result.stats.faces_culled;
                                continue;
                            }
                            const bool is_multipart_planar_overlay =
                                (app.parts.size() > 1 && part_idx > 0 &&
                                 is_zero_thick_plane && std::fabs(hi[1] - lo[1]) < 1e-4f);
                            const bool is_floor_zero_thick_decal =
                                is_zero_thick_plane &&
                                !elem.rotation.has_value() &&
                                part.rot_x == 0 && part.rot_z == 0 &&
                                base_dir == assets::Direction::Up &&
                                std::fabs(hi[1] - lo[1]) < 1e-4f &&
                                std::fabs(lo[1]) < 1e-3f &&
                                get_block_fast(wx, wy - 1, wz) != world::kAirStateId;
                            const bool is_overlay =
                                (coplanar_layer_index > 0) ||
                                is_floor_zero_thick_decal ||
                                (!is_zero_thick_plane && elem_idx > 0 && face.tintindex >= 0 && tint_kind != TintKind::None);
                            if (options.face_culling && !is_overlay && !elem.rotation.has_value() && !self_is_pane && !self_is_separated_anim) {
                                FaceMask256 quad_mask{};
                                if (compute_quad_boundary_mask(corners, world_face_dir, false, quad_mask)) {
                                    if (options.cull_void_bottom &&
                                        world_face_dir == assets::Direction::Down &&
                                        wy <= options.world_min_y) {
                                        ++result.stats.faces_culled;
                                        continue;
                                    }
                                    const auto off = direction_offset(world_face_dir);
                                    const auto n_sid = get_block_fast(wx + off.dx, wy + off.dy, wz + off.dz);
                                    if (n_sid != world::kAirStateId) {
                                        const auto& n_masks = get_opaque_face_masks(n_sid);
                                        const auto& opp_occ = n_masks.faces[static_cast<std::size_t>(opposite_direction(world_face_dir))];
                                        if (!opp_occ.empty() && quad_mask.is_covered_by(opp_occ)) {
                                            ++result.stats.faces_culled;
                                            continue;
                                        }
                                    }
                                }
                            }

                            Vec3 normal = compute_quad_normal(corners[0], corners[1], corners[2]);
                            Vec3 shading_normal = normal;
                            // In path-tracer export mode (Cycles glTF/OBJ), keep true outward geometric normals:
                            // Minecraft's directional shade_direction_override (e.g. flowerbed stems="north")
                            // can point opposite the geometric normal (dot < 0), causing black shadow terminators in Cycles.
                            if (!options.deduplicate_double_sided_faces) {
                                if (elem.shade_direction_override.has_value()) {
                                    const auto ov_dir = rotate_direction(
                                        *elem.shade_direction_override, part.rot_x, part.rot_y, part.rot_z);
                                    const auto ov = direction_offset(ov_dir);
                                    shading_normal = {
                                        static_cast<float>(ov.dx),
                                        static_cast<float>(ov.dy),
                                        static_cast<float>(ov.dz)
                                    };
                                } else if (!elem.shade) {
                                    shading_normal = {0.0f, 1.0f, 0.0f};
                                }
                            }

                            // Micro-offset coplanar overlay faces (grass side overlay, redstone_dust_overlay, multipart wire,
                            // modded Blockbench overlapping sub-elements, and y=0 floor decals).
                            // Never offset zero-thickness cross plants (prevents Cycles back-plane shadow dots).
                            float push = 0.0f;
                            if (coplanar_layer_index > 0) {
                                const float step = exact_same_box_overlay
                                    ? (is_zero_thick_plane ? 0.002f : 0.002f)
                                    : (is_zero_thick_plane ? 0.0015f : 0.0008f);
                                push += std::min(0.0045f, static_cast<float>(coplanar_layer_index) * step);
                            } else if (is_floor_zero_thick_decal) {
                                push += 0.002f;
                            } else if (is_overlay) {
                                push += 0.0015f;
                            }
                            if (is_multipart_planar_overlay) {
                                push += static_cast<float>(std::min<std::size_t>(part_idx, 6)) * 0.00025f;
                            }
                            if (leaf_cross_species_inset) {
                                push -= 0.002f;
                            }
                            for (auto& p : corners) {
                                p[0] += bx + normal[0] * push;
                                p[1] += by + normal[1] * push;
                                p[2] += bz + normal[2] * push;
                            }

                            auto uvs = build_face_uvs(face.uv, face.rotation);
                            if (part.uvlock && (part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0)) {
                                apply_uvlock_to_face_uvs(uvs, base_dir, part.rot_x, part.rot_y, part.rot_z);
                            }
                            std::string_view final_face_tex = face.texture;
                            if (options.adapters != nullptr) {
                                if (auto alias_tex = options.adapters->find_texture_alias(face.texture)) {
                                    final_face_tex = *alias_tex;
                                }
                            }
                            auto compute_face_tint = [&](const assets::ModelFace& f, std::string_view ftex) -> std::array<std::uint8_t, 4> {
                                bool apply_def = (f.tintindex >= 0 && tint_kind != TintKind::None);
                                if (apply_def && adapter_tint_override == nullptr &&
                                    !st.id.starts_with("minecraft:") && !ftex.empty()) {
                                    // Modded biome trees (e.g. autumn/blossom leaves) often inherit `minecraft:block/leaves`
                                    // (`tintindex: 0`) while shipping pre-colored textures; skip green biome tint when chromatic.
                                    if (auto loaded_t = textures.load_texture(ftex)) {
                                        if (!loaded_t.value()->is_grayscale) {
                                            apply_def = false;
                                        }
                                    }
                                }
                                auto c = apply_def
                                    ? sample_blended_tint(wx, wy, wz, tint_kind, &st, f.tintindex)
                                    : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                                if (adapter_tint_override != nullptr) {
                                    switch (adapter_tint_override->kind) {
                                        case assets::AdapterTintKind::Grass:
                                            c = sample_blended_tint(wx, wy, wz, TintKind::Grass, &st, f.tintindex);
                                            break;
                                        case assets::AdapterTintKind::Foliage:
                                            c = sample_blended_tint(wx, wy, wz, TintKind::Foliage, &st, f.tintindex);
                                            break;
                                        case assets::AdapterTintKind::Water:
                                            c = sample_blended_tint(wx, wy, wz, TintKind::Water, &st, f.tintindex);
                                            break;
                                        case assets::AdapterTintKind::Fixed:
                                            c = adapter_tint_override->fixed_rgba;
                                            break;
                                        case assets::AdapterTintKind::None:
                                            c = {255, 255, 255, 255};
                                            break;
                                    }
                                }
                                return c;
                            };

                            auto color = compute_face_tint(face, final_face_tex);

                            // Respect actual texture alpha: plain glass/glass_pane (0/255 alpha) stays Cutout
                            // even if MC 26.x tags it force_translucent, preventing depth-write occlusion bugs & d=0.75 haze.
                            std::optional<assets::AlphaClass> alpha_override = adapter_alpha_override;
                            if (!alpha_override.has_value()) {
                                if (self_is_leaves && options.solid_leaves) {
                                    alpha_override = assets::AlphaClass::Opaque;
                                } else if (face.force_translucent && is_genuinely_translucent_block(st.id)) {
                                    alpha_override = assets::AlphaClass::Translucent;
                                }
                            }
                            std::uint8_t elem_emissive = std::max<std::uint8_t>(
                                static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15)),
                                block_emissive_level(st));

                            // In Blender export mode (deduplicate_double_sided_faces), CPU-composite exact same-box
                            // Opaque base + Cutout/Translucent overlay faces (e.g. grass_block_side + grass_block_side_overlay
                            // and modded *_grass_block variants) into ONE single Opaque quad -> 0% Z-fighting at ANY distance!
                            if (!consumed_overlay_face.empty() &&
                                !is_zero_thick_plane &&
                                coplanar_layer_index == 0 &&
                                elem_idx + 1 < model.elements.size() &&
                                (!alpha_override.has_value() || *alpha_override == assets::AlphaClass::Opaque)) {
                                std::vector<std::size_t> matched_ov_indices;
                                std::vector<std::pair<std::string, std::array<std::uint8_t, 4>>> stacked_ovs;
                                for (std::size_t ov_idx = elem_idx + 1; ov_idx < model.elements.size(); ++ov_idx) {
                                    if (consumed_overlay_face[ov_idx * 6ULL + static_cast<std::size_t>(di)] != 0U) {
                                        continue;
                                    }
                                    const auto& oe = model.elements[ov_idx];
                                    const auto& of_opt = oe.faces[static_cast<std::size_t>(di)];
                                    if (!of_opt.has_value() ||
                                        oe.from != elem.from || oe.to != elem.to ||
                                        oe.rotation.has_value() != elem.rotation.has_value() ||
                                        of_opt->uv != face.uv || of_opt->rotation != face.rotation) {
                                        continue;
                                    }
                                    bool rot_eq = true;
                                    if (oe.rotation.has_value()) {
                                        rot_eq = (oe.rotation->is_euler == elem.rotation->is_euler &&
                                                  oe.rotation->rescale == elem.rotation->rescale &&
                                                  oe.rotation->axis == elem.rotation->axis &&
                                                  oe.rotation->origin == elem.rotation->origin &&
                                                  std::fabs(oe.rotation->angle - elem.rotation->angle) < 1e-4f &&
                                                  std::fabs(oe.rotation->euler_deg[0] - elem.rotation->euler_deg[0]) < 1e-4f &&
                                                  std::fabs(oe.rotation->euler_deg[1] - elem.rotation->euler_deg[1]) < 1e-4f &&
                                                  std::fabs(oe.rotation->euler_deg[2] - elem.rotation->euler_deg[2]) < 1e-4f);
                                    }
                                    if (!rot_eq) continue;
                                    std::string_view ov_tex = of_opt->texture;
                                    if (options.adapters != nullptr) {
                                        if (auto alias_t = options.adapters->find_texture_alias(of_opt->texture)) {
                                            ov_tex = *alias_t;
                                        }
                                    }
                                    auto ov_loaded = textures.load_texture(ov_tex);
                                    if (!ov_loaded || ov_loaded.value() == nullptr ||
                                        ov_loaded.value()->alpha_class == assets::AlphaClass::Opaque) {
                                        continue;
                                    }
                                    matched_ov_indices.push_back(ov_idx);
                                    stacked_ovs.emplace_back(std::string(ov_tex), compute_face_tint(*of_opt, ov_tex));
                                    elem_emissive = std::max<std::uint8_t>(
                                        elem_emissive,
                                        static_cast<std::uint8_t>(std::clamp(oe.light_emission, 0, 15)));
                                }
                                if (!stacked_ovs.empty()) {
                                    const std::string comp_key =
                                        bake_composited_overlay_texture(final_face_tex, color, stacked_ovs, textures);
                                    if (!comp_key.empty()) {
                                        for (const std::size_t ov_idx : matched_ov_indices) {
                                            consumed_overlay_face[ov_idx * 6ULL + static_cast<std::size_t>(di)] = 1U;
                                        }
                                        collector.emit_quad(
                                            comp_key,
                                            assets::AlphaClass::Opaque,
                                            corners,
                                            shading_normal,
                                            uvs,
                                            {255, 255, 255, 255},
                                            elem_emissive);
                                        continue;
                                    }
                                }
                            }

                            collector.emit_quad(
                                std::string(final_face_tex), alpha_override, corners, shading_normal, uvs, color, elem_emissive);
                        }
                    }
                }

                // 2b. Authentic 3D golden bell body (JSON block model only provides frame/bar!)
                if (st.id == "minecraft:bell") {
                    const float bell_yaw = static_cast<float>(facing_rot_y_deg(st));
                    const std::string bell_tex = textures.load_texture("minecraft:entity/bell/bell_body").ok()
                        ? "minecraft:entity/bell/bell_body"
                        : "mmep:solid_fallback";
                    const bool has_bell_tex = (bell_tex != "mmep:solid_fallback");
                    const std::array<std::uint8_t, 4> bell_tint = has_bell_tex
                        ? std::array<std::uint8_t, 4>{255, 255, 255, 255}
                        : std::array<std::uint8_t, 4>{232, 198, 66, 255};
                    auto rot_y = [](Vec3 p, float deg) noexcept -> Vec3 {
                        if (std::fabs(deg) < 1e-4f) return p;
                        const float r = deg * (kPi / 180.0f);
                        const float c = std::cos(r);
                        const float s = std::sin(r);
                        const float x = p[0] - 0.5f;
                        const float z = p[2] - 0.5f;
                        return {x * c - z * s + 0.5f, p[1], x * s + z * c + 0.5f};
                    };
                    auto emit_bell_box = [&](std::array<float, 3> f16, std::array<float, 3> t16,
                                             float u, float v, float dx, float dy, float dz) {
                        const Vec3 blo{f16[0] * kInv16, f16[1] * kInv16, f16[2] * kInv16};
                        const Vec3 bhi{t16[0] * kInv16, t16[1] * kInv16, t16[2] * kInv16};
                        for (int di = 0; di < 6; ++di) {
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                p = rot_y(p, bell_yaw);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                            float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                            if (has_bell_tex) {
                                constexpr float inv32 = 1.0f / 32.0f;
                                switch (dir) {
                                    case assets::Direction::East:  u0 = u; v0 = v + dz; u1 = u + dz; v1 = v + dz + dy; break;
                                    case assets::Direction::North: u0 = u + dz; v0 = v + dz; u1 = u + dz + dx; v1 = v + dz + dy; break;
                                    case assets::Direction::West:  u0 = u + dz + dx; v0 = v + dz; u1 = u + 2.0f * dz + dx; v1 = v + dz + dy; break;
                                    case assets::Direction::South: u0 = u + 2.0f * dz + dx; v0 = v + dz; u1 = u + 2.0f * (dz + dx); v1 = v + dz + dy; break;
                                    case assets::Direction::Up:    u0 = u + dz; v0 = v; u1 = u + dz + dx; v1 = v + dz; break;
                                    case assets::Direction::Down:  u0 = u + dz + dx; v0 = v; u1 = u + dz + 2.0f * dx; v1 = v + dz; break;
                                }
                                u0 *= inv32; v0 *= inv32; u1 *= inv32; v1 *= inv32;
                            }
                            const std::array<Vec2, 4> uvs{{{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}}};
                            collector.emit_quad(bell_tex, assets::AlphaClass::Opaque, corners, n, uvs, bell_tint);
                        }
                    };
                    std::string attachment = "floor";
                    if (auto ait = st.properties.find("attachment"); ait != st.properties.end()) {
                        attachment = ait->second;
                    }
                    // Shift bell horizontally along bar for single_wall attachment (bar runs X=[3..16] at facing=east)
                    const float bell_cx = (attachment == "single_wall") ? 9.5f : 8.0f;
                    // Bell hangs beneath y=13 bar: upper 6x7x6 body [y=6..13] + flared 8x2x8 lip [y=4..6]
                    emit_bell_box({bell_cx - 3.0f, 6.0f, 5.0f}, {bell_cx + 3.0f, 13.0f, 11.0f},
                                  0.0f, 0.0f, 6.0f, 7.0f, 6.0f);
                    emit_bell_box({bell_cx - 4.0f, 4.0f, 4.0f}, {bell_cx + 4.0f, 6.0f, 12.0f},
                                  0.0f, 13.0f, 8.0f, 2.0f, 8.0f);
                }

                // 2c. Builtin BlockEntity-rendered blocks whose JSON model has only a particle texture
                // (chests, copper chests, copper golem statues, shulker boxes, decorated pots, conduits, signs, banners, heads).
                if (!emitted_any_model_geo &&
                    !is_skipped_technical_block(st.id, options) &&
                    (!builtin_particle_tex.empty() || is_direct_entity)) {
                    if (builtin_particle_tex.empty()) {
                        builtin_particle_tex = "mmep:solid_fallback";
                    }
                    const std::string_view bid = st.id;
                    const float facing_deg = static_cast<float>(facing_rot_y_deg(st));

                    auto rotate_vec_y_center = [](Vec3 p, float deg) noexcept -> Vec3 {
                        float norm = std::fmod(deg, 360.0f);
                        if (norm < 0.0f) norm += 360.0f;
                        if (norm < 1e-4f || std::fabs(norm - 360.0f) < 1e-4f) {
                            return p;
                        }
                        const float x = p[0] - 0.5f;
                        const float z = p[2] - 0.5f;
                        // Snap exact quarter turns (90/180/270 deg) so wall-mounted signs/banners never get float drift!
                        if (std::fabs(norm - 90.0f) < 1e-4f) {
                            return {-z + 0.5f, p[1], x + 0.5f};
                        }
                        if (std::fabs(norm - 180.0f) < 1e-4f) {
                            return {-x + 0.5f, p[1], -z + 0.5f};
                        }
                        if (std::fabs(norm - 270.0f) < 1e-4f) {
                            return {z + 0.5f, p[1], -x + 0.5f};
                        }
                        const float rad = norm * (kPi / 180.0f);
                        const float c = std::cos(rad);
                        const float s = std::sin(rad);
                        // CW around +Y (matches rotate_point_variant: 90 -> North(-Z) becomes East(+X))
                        return {x * c - z * s + 0.5f, p[1], x * s + z * c + 0.5f};
                    };

                    auto rotate_vec_pivot_xyz = [](Vec3 p, Vec3 pivot16, Vec3 deg_xyz) noexcept -> Vec3 {
                        float x = p[0] - pivot16[0] * kInv16;
                        float y = p[1] - pivot16[1] * kInv16;
                        float z = p[2] - pivot16[2] * kInv16;
                        if (std::fabs(deg_xyz[0]) > 1e-4f) {
                            const float r = deg_xyz[0] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float ny = y * c - z * s;
                            const float nz = y * s + z * c;
                            y = ny;
                            z = nz;
                        }
                        if (std::fabs(deg_xyz[1]) > 1e-4f) {
                            const float r = deg_xyz[1] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float nx = x * c - z * s;
                            const float nz = x * s + z * c;
                            x = nx;
                            z = nz;
                        }
                        if (std::fabs(deg_xyz[2]) > 1e-4f) {
                            const float r = deg_xyz[2] * (kPi / 180.0f);
                            const float c = std::cos(r);
                            const float s = std::sin(r);
                            const float nx = x * c - y * s;
                            const float ny = x * s + y * c;
                            x = nx;
                            y = ny;
                        }
                        return {x + pivot16[0] * kInv16, y + pivot16[1] * kInv16, z + pivot16[2] * kInv16};
                    };

                    auto emit_builtin_box = [&](std::array<float, 3> from16,
                                                std::array<float, 3> to16,
                                                const std::string& tex,
                                                std::array<std::uint8_t, 4> col = {255, 255, 255, 255},
                                                float yaw_deg = -999.0f,
                                                unsigned skip_face_mask = 0U) {
                        const float eff_yaw = (yaw_deg < -500.0f) ? facing_deg : yaw_deg;
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        for (int di = 0; di < 6; ++di) {
                            if ((skip_face_mask & (1U << static_cast<unsigned>(di))) != 0U) {
                                continue;
                            }
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                p = rotate_vec_y_center(p, eff_yaw);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                            const std::array<Vec2, 4> uvs = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                            collector.emit_quad(tex, std::nullopt, corners, n, uvs, col);
                        }
                    };

                    // Standard Minecraft entity box UV-unfold emitter (64x64 / 64x32 / HD-scaled).
                    // Front of the box faces North (-Z) before block yaw rotation.
                    auto emit_entity_uv_box = [&](std::array<float, 3> from16,
                                                  std::array<float, 3> to16,
                                                  const std::string& tex,
                                                  float u, float v,
                                                  float dx, float dy, float dz,
                                                  float tex_w, float tex_h,
                                                  float yaw_deg,
                                                  bool flip_v_sides = false,
                                                  unsigned skip_face_mask = 0U,
                                                  Vec3 part_pivot16 = {8.0f, 8.0f, 8.0f},
                                                  Vec3 part_rot_deg = {0.0f, 0.0f, 0.0f},
                                                  std::array<std::uint8_t, 4> tint = {255, 255, 255, 255},
                                                  std::optional<assets::AlphaClass> alpha_ov = assets::AlphaClass::Opaque) {
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        const float inv_tw = 1.0f / std::max(1.0f, tex_w);
                        const float inv_th = 1.0f / std::max(1.0f, tex_h);
                        const bool has_part_rot =
                            (std::fabs(part_rot_deg[0]) > 1e-4f ||
                             std::fabs(part_rot_deg[1]) > 1e-4f ||
                             std::fabs(part_rot_deg[2]) > 1e-4f);

                        for (int di = 0; di < 6; ++di) {
                            if ((skip_face_mask & (1U << static_cast<unsigned>(di))) != 0U) {
                                continue;
                            }
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                if (has_part_rot) {
                                    p = rotate_vec_pivot_xyz(p, part_pivot16, part_rot_deg);
                                }
                                p = rotate_vec_y_center(p, yaw_deg);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);

                            float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                            switch (dir) {
                                case assets::Direction::East:
                                    u0 = u;
                                    u1 = u + dz;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::North:
                                    u0 = u + dz;
                                    u1 = u + dz + dx;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::West:
                                    u0 = u + dz + dx;
                                    u1 = u + dz + dx + dz;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::South:
                                    u0 = u + dz + dx + dz;
                                    u1 = u + dz + dx + dz + dx;
                                    v0 = flip_v_sides ? (v + dz + dy) : (v + dz);
                                    v1 = flip_v_sides ? (v + dz) : (v + dz + dy);
                                    break;
                                case assets::Direction::Up:
                                    u0 = u + dz + dx;
                                    u1 = u + dz;
                                    v0 = v + dz;
                                    v1 = v;
                                    break;
                                case assets::Direction::Down:
                                    u0 = u + dz + 2.0f * dx;
                                    u1 = u + dz + dx;
                                    v0 = v;
                                    v1 = v + dz;
                                    break;
                            }

                            const std::array<Vec2, 4> uvs = {{
                                {u0 * inv_tw, v0 * inv_th},
                                {u0 * inv_tw, v1 * inv_th},
                                {u1 * inv_tw, v1 * inv_th},
                                {u1 * inv_tw, v0 * inv_th},
                            }};
                            collector.emit_quad(tex, alpha_ov, corners, n, uvs, tint);
                        }
                    };

                    // Authentic Minecraft 1.15+ chest UV unfold (Y-inverted ChestModel atlas:
                    // Up -> box2 [u+dz+dx .. u+dz+2*dx] = outer lid top / base inner top;
                    // Down -> box1 [u+dz .. u+dz+dx] = lid underside / base outer bottom;
                    // North (front w/ latch) -> s3 [u+dz+dx+dz ..]; South (back w/ hinge) -> s1 [u+dz ..];
                    // West -> s0 [u ..]; East -> s2 [u+dz+dx ..]).
                    // side_trim_top_px trims the top pixels of side faces (e.g. 1px off the 10px base
                    // where the 5px lid overlaps y=9..10 in vanilla ChestModel, giving exact 1:1 square
                    // pixels on both 9px visible base and 5px lid with zero Z-fighting!).
                    auto emit_chest_uv_box = [&](std::array<float, 3> from16,
                                                 std::array<float, 3> to16,
                                                 const std::string& tex,
                                                 float u, float v,
                                                 float dx, float dy, float dz,
                                                 float yaw_deg,
                                                 bool flip_v_sides = true,
                                                 unsigned skip_face_mask = 0U,
                                                 float side_trim_top_px = 0.0f) {
                        const Vec3 blo{from16[0] * kInv16, from16[1] * kInv16, from16[2] * kInv16};
                        const Vec3 bhi{to16[0] * kInv16, to16[1] * kInv16, to16[2] * kInv16};
                        constexpr float kInv64 = 1.0f / 64.0f;
                        const float sv0 = flip_v_sides ? (v + dz + dy - side_trim_top_px) : (v + dz + side_trim_top_px);
                        const float sv1 = flip_v_sides ? (v + dz) : (v + dz + dy);

                        for (int di = 0; di < 6; ++di) {
                            if ((skip_face_mask & (1U << static_cast<unsigned>(di))) != 0U) {
                                continue;
                            }
                            const auto dir = static_cast<assets::Direction>(di);
                            auto corners = build_face_corners(blo, bhi, dir);
                            for (auto& p : corners) {
                                p = rotate_vec_y_center(p, yaw_deg);
                                p[0] += bx;
                                p[1] += by;
                                p[2] += bz;
                            }
                            const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);

                            float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                            switch (dir) {
                                case assets::Direction::West:
                                    u0 = u;
                                    u1 = u + dz;
                                    v0 = sv0;
                                    v1 = sv1;
                                    break;
                                case assets::Direction::South:
                                    u0 = u + dz;
                                    u1 = u + dz + dx;
                                    v0 = sv0;
                                    v1 = sv1;
                                    break;
                                case assets::Direction::East:
                                    u0 = u + dz + dx;
                                    u1 = u + dz + dx + dz;
                                    v0 = sv0;
                                    v1 = sv1;
                                    break;
                                case assets::Direction::North:
                                    u0 = u + dz + dx + dz;
                                    u1 = u + dz + dx + dz + dx;
                                    v0 = sv0;
                                    v1 = sv1;
                                    break;
                                case assets::Direction::Up:
                                    u0 = u + dz + dx;
                                    u1 = u + dz + 2.0f * dx;
                                    v0 = v;
                                    v1 = v + dz;
                                    break;
                                case assets::Direction::Down:
                                    u0 = u + dz;
                                    u1 = u + dz + dx;
                                    v0 = v + dz;
                                    v1 = v;
                                    break;
                            }

                            const std::array<Vec2, 4> uvs = {{
                                {u0 * kInv64, v0 * kInv64},
                                {u0 * kInv64, v1 * kInv64},
                                {u1 * kInv64, v1 * kInv64},
                                {u1 * kInv64, v0 * kInv64},
                            }};
                            collector.emit_quad(tex, assets::AlphaClass::Opaque, corners, n, uvs, {255, 255, 255, 255});
                        }
                    };

                    if (bid.find("chest") != std::string_view::npos) {
                        std::string_view base_id = bid;
                        if (base_id.starts_with("minecraft:")) {
                            base_id.remove_prefix(10);
                        }
                        if (base_id.starts_with("waxed_")) {
                            base_id.remove_prefix(6);
                        }

                        std::string chest_type = "single";
                        if (base_id != "ender_chest") {
                            if (auto tit = effective_props->find("type"); tit != effective_props->end()) {
                                chest_type = tit->second;
                            }
                        }

                        std::string entity_tex;
                        if (base_id == "ender_chest") {
                            entity_tex = "minecraft:entity/chest/ender";
                        } else if (base_id == "trapped_chest") {
                            entity_tex = "minecraft:entity/chest/trapped";
                        } else if (base_id == "oxidized_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_oxidized";
                        } else if (base_id == "weathered_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_weathered";
                        } else if (base_id == "exposed_copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper_exposed";
                        } else if (base_id == "copper_chest") {
                            entity_tex = "minecraft:entity/chest/copper";
                        } else if (base_id == "chest") {
                            entity_tex = "minecraft:entity/chest/normal";
                        }

                        // Note: in Minecraft, ChestType::LEFT is the chest's own left (viewer's right,
                        // local +X seam), which maps to *_right.png; ChestType::RIGHT (local -X seam)
                        // maps to *_left.png!
                        std::string resolved_tex;
                        bool double_matched = false;
                        if (!entity_tex.empty()) {
                            if (chest_type == "left") {
                                if (textures.load_texture(entity_tex + "_right").ok()) {
                                    resolved_tex = entity_tex + "_right";
                                    double_matched = true;
                                }
                            } else if (chest_type == "right") {
                                if (textures.load_texture(entity_tex + "_left").ok()) {
                                    resolved_tex = entity_tex + "_left";
                                    double_matched = true;
                                }
                            }
                            if (resolved_tex.empty() && textures.load_texture(entity_tex).ok()) {
                                resolved_tex = entity_tex;
                            }
                        }

                        if (!resolved_tex.empty()) {
                            // Exact vanilla ChestModel proportions (zero lid UV squashing, zero Z-fighting):
                            // base y=[0..9] (9px visible below lid), lid y=[9..14] (full 5px tall),
                            // lock y=[7..11] centered on y=9 seam with flip_v_sides=true (highlight on top).
                            // When animatable split is active for chests, keep the chest base static (with solid top cap)
                            // and attach ONLY the lid + lock to the rear-hinge animatable node!
                            const unsigned base_up_skip = split_chest_lid_only
                                ? 0U
                                : (1U << static_cast<unsigned>(assets::Direction::Up));
                            const unsigned lid_down_skip = split_chest_lid_only
                                ? 0U
                                : (1U << static_cast<unsigned>(assets::Direction::Down));
                            auto begin_lid_if_split = [&]() {
                                if (split_chest_lid_only) {
                                    collector.begin_separated(
                                        chest_lid_group_pos,
                                        chest_lid_obj_name,
                                        animatable_category_name(AnimatableCategory::Chest),
                                        chest_lid_pivot_local,
                                        options.animatable_split.max_separated_objects);
                                }
                            };
                            if (chest_type == "left" && double_matched) {
                                const auto seam_dir = rotate_direction(
                                    assets::Direction::East, 0, facing_rot_y_deg(st), 0);
                                const auto seam_off = direction_offset(seam_dir);
                                const auto n_sid = get_block_fast(wx + seam_off.dx, wy, wz + seam_off.dz);
                                bool has_partner = false;
                                if (options.face_culling && n_sid != world::kAirStateId) {
                                    const auto& n_st = block_interner.get(n_sid);
                                    if (n_st.id == st.id) {
                                        auto ntit = n_st.properties.find("type");
                                        has_partner = (ntit != n_st.properties.end() && ntit->second == "right");
                                    }
                                }
                                const unsigned skip_seam = has_partner
                                    ? (1U << static_cast<unsigned>(assets::Direction::East))
                                    : 0U;
                                emit_chest_uv_box({1.0f, 0.0f, 1.0f}, {16.0f, 9.0f, 15.0f}, resolved_tex,
                                                  0.0f, 19.0f, 15.0f, 10.0f, 14.0f,
                                                  facing_deg, true, skip_seam | base_up_skip, 1.0f);
                                begin_lid_if_split();
                                emit_chest_uv_box({1.0f, 9.0f, 1.0f}, {16.0f, 14.0f, 15.0f}, resolved_tex,
                                                  0.0f, 0.0f, 15.0f, 5.0f, 14.0f,
                                                  facing_deg, true, skip_seam | lid_down_skip, 0.0f);
                                emit_chest_uv_box({15.0f, 7.0f, 0.0f}, {16.0f, 11.0f, 1.0f}, resolved_tex,
                                                  0.0f, 0.0f, 1.0f, 4.0f, 1.0f,
                                                  facing_deg, true, skip_seam, 0.0f);
                            } else if (chest_type == "right" && double_matched) {
                                const auto seam_dir = rotate_direction(
                                    assets::Direction::West, 0, facing_rot_y_deg(st), 0);
                                const auto seam_off = direction_offset(seam_dir);
                                const auto n_sid = get_block_fast(wx + seam_off.dx, wy, wz + seam_off.dz);
                                bool has_partner = false;
                                if (options.face_culling && n_sid != world::kAirStateId) {
                                    const auto& n_st = block_interner.get(n_sid);
                                    if (n_st.id == st.id) {
                                        auto ntit = n_st.properties.find("type");
                                        has_partner = (ntit != n_st.properties.end() && ntit->second == "left");
                                    }
                                }
                                const unsigned skip_seam = has_partner
                                    ? (1U << static_cast<unsigned>(assets::Direction::West))
                                    : 0U;
                                emit_chest_uv_box({0.0f, 0.0f, 1.0f}, {15.0f, 9.0f, 15.0f}, resolved_tex,
                                                  0.0f, 19.0f, 15.0f, 10.0f, 14.0f,
                                                  facing_deg, true, skip_seam | base_up_skip, 1.0f);
                                begin_lid_if_split();
                                emit_chest_uv_box({0.0f, 9.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, resolved_tex,
                                                  0.0f, 0.0f, 15.0f, 5.0f, 14.0f,
                                                  facing_deg, true, skip_seam | lid_down_skip, 0.0f);
                                emit_chest_uv_box({0.0f, 7.0f, 0.0f}, {1.0f, 11.0f, 1.0f}, resolved_tex,
                                                  0.0f, 0.0f, 1.0f, 4.0f, 1.0f,
                                                  facing_deg, true, skip_seam, 0.0f);
                            } else {
                                emit_chest_uv_box({1.0f, 0.0f, 1.0f}, {15.0f, 9.0f, 15.0f}, resolved_tex,
                                                  0.0f, 19.0f, 14.0f, 10.0f, 14.0f,
                                                  facing_deg, true, base_up_skip, 1.0f);
                                begin_lid_if_split();
                                emit_chest_uv_box({1.0f, 9.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, resolved_tex,
                                                  0.0f, 0.0f, 14.0f, 5.0f, 14.0f,
                                                  facing_deg, true, lid_down_skip, 0.0f);
                                emit_chest_uv_box({7.0f, 7.0f, 0.0f}, {9.0f, 11.0f, 1.0f}, resolved_tex,
                                                  0.0f, 0.0f, 2.0f, 4.0f, 1.0f,
                                                  facing_deg, true, 0U, 0.0f);
                            }
                        } else {
                            emit_builtin_box({1.0f, 0.0f, 1.0f}, {15.0f, 9.0f, 15.0f}, builtin_particle_tex);
                            if (split_chest_lid_only) {
                                collector.begin_separated(
                                    chest_lid_group_pos,
                                    chest_lid_obj_name,
                                    animatable_category_name(AnimatableCategory::Chest),
                                    chest_lid_pivot_local,
                                    options.animatable_split.max_separated_objects);
                            }
                            emit_builtin_box({1.0f, 9.0f, 1.0f}, {15.0f, 14.0f, 15.0f}, builtin_particle_tex);
                            emit_builtin_box({7.0f, 7.0f, 0.0f}, {9.0f, 11.0f, 1.0f}, builtin_particle_tex, {220, 210, 170, 255});
                        }
                    } else if (bid.ends_with("_bed")) {
                        // Legacy <=1.21.11 fallback (MC 26.4+ uses real JSON block models template_bed_head/foot).
                        std::string_view color_sv = bid;
                        if (color_sv.starts_with("minecraft:")) color_sv.remove_prefix(10);
                        color_sv.remove_suffix(4); // strip "_bed"
                        const bool is_head =
                            (st.properties.find("part") != st.properties.end() &&
                             st.properties.at("part") == "head");
                        const std::string bed_atlas = "minecraft:entity/bed/" + std::string(color_sv);
                        if (textures.load_texture(bed_atlas).ok()) {
                            // Axis-aligned mattress [0..16, 3..9, 0..16] sitting directly over [0..3] legs.
                            // Uses verified 64x64 entity/bed/<color>.png UV regions (pillow/blanket UP, planks DOWN).
                            const float v0 = is_head ? 0.0f : 22.0f;
                            constexpr float inv64 = 1.0f / 64.0f;
                            const Vec3 blo{0.0f, 3.0f * kInv16, 0.0f};
                            const Vec3 bhi{1.0f, 9.0f * kInv16, 1.0f};
                            // Only skip internal seam face when the adjacent partner bed half actually exists
                            // (prevents hollow open mattresses on isolated beds in Debug Worlds!).
                            const auto bed_seam_local = is_head ? assets::Direction::South : assets::Direction::North;
                            const auto bed_seam_world = rotate_direction(bed_seam_local, 0, facing_rot_y_deg(st), 0);
                            const auto bed_seam_off = direction_offset(bed_seam_world);
                            const auto bed_n_sid = get_block_fast(wx + bed_seam_off.dx, wy, wz + bed_seam_off.dz);
                            const bool has_bed_partner =
                                options.face_culling &&
                                bed_n_sid != world::kAirStateId &&
                                block_interner.get(bed_n_sid).id.ends_with("_bed");
                            for (int di = 0; di < 6; ++di) {
                                const auto dir = static_cast<assets::Direction>(di);
                                if (has_bed_partner && dir == bed_seam_local) continue;
                                auto corners = build_face_corners(blo, bhi, dir);
                                for (auto& p : corners) {
                                    p = rotate_vec_y_center(p, facing_deg);
                                    p[0] += bx;
                                    p[1] += by;
                                    p[2] += bz;
                                }
                                const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                                std::array<Vec2, 4> uvs{};
                                switch (dir) {
                                    case assets::Direction::Up:
                                        // Top pillow (head) or blanket (foot): u=6..22, v=v0+6..v0+22
                                        uvs = {{{6.0f * inv64, (v0 + 6.0f) * inv64},
                                                {6.0f * inv64, (v0 + 22.0f) * inv64},
                                                {22.0f * inv64, (v0 + 22.0f) * inv64},
                                                {22.0f * inv64, (v0 + 6.0f) * inv64}}};
                                        break;
                                    case assets::Direction::Down:
                                        // Underside oak planks: u=28..44, v=v0+6..v0+22
                                        uvs = {{{28.0f * inv64, (v0 + 6.0f) * inv64},
                                                {28.0f * inv64, (v0 + 22.0f) * inv64},
                                                {44.0f * inv64, (v0 + 22.0f) * inv64},
                                                {44.0f * inv64, (v0 + 6.0f) * inv64}}};
                                        break;
                                    case assets::Direction::North:
                                        // Headboard end: u=6..22, v=0..6 (v=6 is pillow TOP at hi.y, v=0 is wood frame BOTTOM at lo.y)
                                        uvs = {{{6.0f * inv64, 6.0f * inv64},
                                                {6.0f * inv64, 0.0f},
                                                {22.0f * inv64, 0.0f},
                                                {22.0f * inv64, 6.0f * inv64}}};
                                        break;
                                    case assets::Direction::South:
                                        // Footboard end: u=22..38, v=22..28 (v=28 is blanket TOP at hi.y, v=22 is wood frame BOTTOM at lo.y)
                                        uvs = {{{22.0f * inv64, 28.0f * inv64},
                                                {22.0f * inv64, 22.0f * inv64},
                                                {38.0f * inv64, 22.0f * inv64},
                                                {38.0f * inv64, 28.0f * inv64}}};
                                        break;
                                    case assets::Direction::West:
                                        // Side strip u=22..28, v=v0+6..v0+22 mapped horizontally along Z
                                        uvs = {{{22.0f * inv64, (v0 + 6.0f) * inv64},
                                                {28.0f * inv64, (v0 + 6.0f) * inv64},
                                                {28.0f * inv64, (v0 + 22.0f) * inv64},
                                                {22.0f * inv64, (v0 + 22.0f) * inv64}}};
                                        break;
                                    case assets::Direction::East:
                                        // Side strip u=0..6, v=v0+6..v0+22 mapped horizontally along Z
                                        uvs = {{{6.0f * inv64, (v0 + 22.0f) * inv64},
                                                {0.0f, (v0 + 22.0f) * inv64},
                                                {0.0f, (v0 + 6.0f) * inv64},
                                                {6.0f * inv64, (v0 + 6.0f) * inv64}}};
                                        break;
                                }
                                collector.emit_quad(bed_atlas, assets::AlphaClass::Opaque, corners, n, uvs, {255, 255, 255, 255});
                            }
                            if (is_head) {
                                emit_entity_uv_box({0.0f, 0.0f, 0.0f}, {3.0f, 3.0f, 3.0f}, bed_atlas,
                                                   50.0f, 6.0f, 3.0f, 3.0f, 3.0f, 64.0f, 64.0f, facing_deg);
                                emit_entity_uv_box({13.0f, 0.0f, 0.0f}, {16.0f, 3.0f, 3.0f}, bed_atlas,
                                                   50.0f, 18.0f, 3.0f, 3.0f, 3.0f, 64.0f, 64.0f, facing_deg);
                            } else {
                                emit_entity_uv_box({0.0f, 0.0f, 13.0f}, {3.0f, 3.0f, 16.0f}, bed_atlas,
                                                   50.0f, 0.0f, 3.0f, 3.0f, 3.0f, 64.0f, 64.0f, facing_deg);
                                emit_entity_uv_box({13.0f, 0.0f, 13.0f}, {16.0f, 3.0f, 16.0f}, bed_atlas,
                                                   50.0f, 12.0f, 3.0f, 3.0f, 3.0f, 64.0f, 64.0f, facing_deg);
                            }
                        } else {
                            const std::string wool_tex = "minecraft:block/" + std::string(color_sv) + "_wool";
                            const std::string white_tex = "minecraft:block/white_wool";
                            const std::string planks_tex = "minecraft:block/oak_planks";
                            const std::string bed_cover = textures.load_texture(wool_tex).ok() ? wool_tex : builtin_particle_tex;
                            const std::string bed_pillow = textures.load_texture(white_tex).ok() ? white_tex : bed_cover;
                            const std::string bed_wood = textures.load_texture(planks_tex).ok() ? planks_tex : builtin_particle_tex;
                            emit_builtin_box({0.0f, 3.0f, 0.0f}, {16.0f, 5.0f, 16.0f}, bed_wood, {255, 255, 255, 255}, facing_deg);
                            if (is_head) {
                                emit_builtin_box({0.0f, 0.0f, 0.0f}, {3.0f, 3.0f, 3.0f}, bed_wood, {255, 255, 255, 255}, facing_deg);
                                emit_builtin_box({13.0f, 0.0f, 0.0f}, {16.0f, 3.0f, 3.0f}, bed_wood, {255, 255, 255, 255}, facing_deg);
                                emit_builtin_box({0.0f, 5.0f, 0.0f}, {16.0f, 9.0f, 7.0f}, bed_pillow, {255, 255, 255, 255}, facing_deg);
                                emit_builtin_box({0.0f, 5.0f, 7.0f}, {16.0f, 9.0f, 16.0f}, bed_cover, {255, 255, 255, 255}, facing_deg);
                            } else {
                                emit_builtin_box({0.0f, 0.0f, 13.0f}, {3.0f, 3.0f, 16.0f}, bed_wood, {255, 255, 255, 255}, facing_deg);
                                emit_builtin_box({13.0f, 0.0f, 13.0f}, {16.0f, 3.0f, 16.0f}, bed_wood, {255, 255, 255, 255}, facing_deg);
                                emit_builtin_box({0.0f, 5.0f, 0.0f}, {16.0f, 9.0f, 16.0f}, bed_cover, {255, 255, 255, 255}, facing_deg);
                            }
                        }
                    } else if (bid.find("shulker_box") != std::string_view::npos) {
                        std::string_view col_sv = bid;
                        if (col_sv.starts_with("minecraft:")) col_sv.remove_prefix(10);
                        std::string sh_tex = "minecraft:entity/shulker/shulker";
                        if (col_sv != "shulker_box" && col_sv.ends_with("_shulker_box")) {
                            col_sv.remove_suffix(12);
                            const std::string colored = "minecraft:entity/shulker/shulker_" + std::string(col_sv);
                            if (textures.load_texture(colored).ok()) {
                                sh_tex = colored;
                            }
                        }
                        if (textures.load_texture(sh_tex).ok()) {
                            std::string f = "up";
                            if (auto fit = st.properties.find("facing"); fit != st.properties.end()) {
                                f = fit->second;
                            }
                            Vec3 rot{0.0f, 0.0f, 0.0f};
                            if (f == "down")       rot = {180.0f, 0.0f, 0.0f};
                            else if (f == "north") rot = {-90.0f, 0.0f, 0.0f};
                            else if (f == "south") rot = {90.0f, 0.0f, 0.0f};
                            else if (f == "west")  rot = {0.0f, 0.0f, 90.0f};
                            else if (f == "east")  rot = {0.0f, 0.0f, -90.0f};
                            const Vec3 piv{8.0f, 8.0f, 8.0f};
                            emit_entity_uv_box({0.0f, 0.0f, 0.0f}, {16.0f, 8.0f, 16.0f}, sh_tex,
                                               0.0f, 28.0f, 16.0f, 8.0f, 16.0f, 64.0f, 64.0f,
                                               0.0f, false, 0U, piv, rot, {255, 255, 255, 255}, assets::AlphaClass::Cutout);
                            emit_entity_uv_box({-0.02f, 4.0f, -0.02f}, {16.02f, 16.0f, 16.02f}, sh_tex,
                                               0.0f, 0.0f, 16.0f, 12.0f, 16.0f, 64.0f, 64.0f,
                                               0.0f, false, 0U, piv, rot, {255, 255, 255, 255}, assets::AlphaClass::Cutout);
                        } else {
                            emit_builtin_box({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, builtin_particle_tex);
                        }
                    } else if (bid.find("copper_golem_statue") != std::string_view::npos) {
                        std::string_view base_id = bid;
                        if (base_id.starts_with("minecraft:")) {
                            base_id.remove_prefix(10);
                        }
                        if (base_id.starts_with("waxed_")) {
                            base_id.remove_prefix(6);
                        }
                        std::string golem_tex = "minecraft:entity/copper_golem/copper_golem";
                        if (base_id.starts_with("oxidized_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_oxidized";
                        } else if (base_id.starts_with("weathered_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_weathered";
                        } else if (base_id.starts_with("exposed_")) {
                            golem_tex = "minecraft:entity/copper_golem/copper_golem_exposed";
                        }

                        if (textures.load_texture(golem_tex).ok()) {
                            std::string pose = "standing";
                            if (auto pit = st.properties.find("copper_golem_pose"); pit != st.properties.end()) {
                                pose = pit->second;
                            }

                            const float body_drop = (pose == "sitting") ? -2.5f : 0.0f;
                            Vec3 rleg_rot{0.0f, 0.0f, 0.0f};
                            Vec3 lleg_rot{0.0f, 0.0f, 0.0f};
                            Vec3 rarm_rot{0.0f, 0.0f, 0.0f};
                            Vec3 larm_rot{0.0f, 0.0f, 0.0f};
                            Vec3 head_rot{0.0f, 0.0f, 0.0f};

                            if (pose == "sitting") {
                                rleg_rot = {-80.0f, 12.0f, 0.0f};
                                lleg_rot = {-80.0f, -12.0f, 0.0f};
                                rarm_rot = {-35.0f, 0.0f, -8.0f};
                                larm_rot = {-35.0f, 0.0f, 8.0f};
                            } else if (pose == "running") {
                                rleg_rot = {36.0f, 0.0f, 0.0f};
                                lleg_rot = {-36.0f, 0.0f, 0.0f};
                                rarm_rot = {-42.0f, 0.0f, 0.0f};
                                larm_rot = {42.0f, 0.0f, 0.0f};
                            } else if (pose == "star") {
                                rleg_rot = {0.0f, 0.0f, -16.0f};
                                lleg_rot = {0.0f, 0.0f, 16.0f};
                                rarm_rot = {0.0f, 0.0f, -135.0f};
                                larm_rot = {0.0f, 0.0f, 135.0f};
                                head_rot = {-12.0f, 0.0f, 0.0f};
                            }

                            // Legs (Right +X, Left -X; 4x5x4 each)
                            const float leg_y0 = (pose == "sitting") ? 0.5f : 0.0f;
                            emit_entity_uv_box({8.0f, leg_y0, 6.0f}, {12.0f, leg_y0 + 5.0f, 10.0f}, golem_tex,
                                               0.0f, 27.0f, 4.0f, 5.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {10.0f, leg_y0 + 4.5f, 8.0f}, rleg_rot);
                            emit_entity_uv_box({4.0f, leg_y0, 6.0f}, {8.0f, leg_y0 + 5.0f, 10.0f}, golem_tex,
                                               16.0f, 27.0f, 4.0f, 5.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {6.0f, leg_y0 + 4.5f, 8.0f}, lleg_rot);

                            // Torso (8x6x6)
                            const float ty0 = 5.0f + body_drop;
                            emit_entity_uv_box({4.0f, ty0, 5.0f}, {12.0f, ty0 + 6.0f, 11.0f}, golem_tex,
                                               0.0f, 15.0f, 8.0f, 6.0f, 6.0f, 64.0f, 64.0f, facing_deg);

                            // Arms (Right +X [12..15], Left -X [1..4]; 3x10x4)
                            const float ay1 = ty0 + 6.0f;
                            const float ay0 = ay1 - 9.0f;
                            emit_entity_uv_box({12.0f, ay0, 6.0f}, {15.0f, ay1, 10.0f}, golem_tex,
                                               36.0f, 16.0f, 3.0f, 10.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {12.5f, ay1 - 1.0f, 8.0f}, rarm_rot);
                            emit_entity_uv_box({1.0f, ay0, 6.0f}, {4.0f, ay1, 10.0f}, golem_tex,
                                               50.0f, 16.0f, 3.0f, 10.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, {3.5f, ay1 - 1.0f, 8.0f}, larm_rot);

                            // Head (8x5x10), Nose (2x3x2), Lightning Rod Shaft (2x4x2) & Bulb (4x4x4)
                            const float hy0 = ty0 + 6.0f;
                            const Vec3 head_pivot{8.0f, hy0, 8.0f};
                            emit_entity_uv_box({4.0f, hy0, 3.0f}, {12.0f, hy0 + 5.0f, 13.0f}, golem_tex,
                                               0.0f, 0.0f, 8.0f, 5.0f, 10.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({7.0f, hy0 - 0.5f, 1.0f}, {9.0f, hy0 + 2.5f, 3.0f}, golem_tex,
                                               56.0f, 0.0f, 2.0f, 3.0f, 2.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({7.2f, hy0 + 5.0f, 7.2f}, {8.8f, hy0 + 7.5f, 8.8f}, golem_tex,
                                               37.0f, 8.0f, 2.0f, 4.0f, 2.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                            emit_entity_uv_box({6.5f, hy0 + 7.5f, 6.5f}, {9.5f, hy0 + 10.5f, 9.5f}, golem_tex,
                                               37.0f, 0.0f, 4.0f, 4.0f, 4.0f, 64.0f, 64.0f,
                                               facing_deg, false, 0U, head_pivot, head_rot);
                        } else {
                            emit_builtin_box({3.0f, 0.0f, 3.0f}, {13.0f, 10.0f, 13.0f}, builtin_particle_tex);
                            emit_builtin_box({4.5f, 10.0f, 4.5f}, {11.5f, 15.5f, 11.5f}, builtin_particle_tex);
                            emit_builtin_box({7.0f, 15.5f, 7.0f}, {9.0f, 18.0f, 9.0f}, builtin_particle_tex);
                        }
                    } else if (bid == "minecraft:decorated_pot") {
                        const std::string base_tex = "minecraft:entity/decorated_pot/decorated_pot_base";
                        const std::string side_fallback = "minecraft:entity/decorated_pot/decorated_pot_side";
                        if (textures.load_texture(base_tex).ok()) {
                            std::array<std::string, 4> sherd_tex{
                                side_fallback, side_fallback, side_fallback, side_fallback};
                            if (auto pit = decorated_pot_be_map.find(world::BlockPos{wx, wy, wz});
                                pit != decorated_pot_be_map.end() && pit->second != nullptr) {
                                const auto sherds = decode_decorated_pot_sherds_from_nbt(*pit->second);
                                for (std::size_t si = 0; si < 4; ++si) {
                                    sherd_tex[si] = resolve_sherd_texture_id(sherds[si], textures);
                                }
                            } else if (!textures.load_texture(side_fallback).ok()) {
                                sherd_tex.fill(builtin_particle_tex);
                            }
                            // Main pot body [1..15, 0..16, 1..15]: base top/bottom + 4 individual sherd sides
                            // NBT order: [0]=back(South), [1]=left(West), [2]=right(East), [3]=front(North)
                            // Sherd textures are 16x16 with transparent 1px left/right margins (columns 0 and 15);
                            // the 14px-wide pot wall maps strictly to u=[1..15]/16 (eliminates black corner stripes!).
                            const Vec3 blo{1.0f * kInv16, 0.0f, 1.0f * kInv16};
                            const Vec3 bhi{15.0f * kInv16, 1.0f, 15.0f * kInv16};
                            constexpr float inv32 = 1.0f / 32.0f;
                            const std::array<Vec2, 4> sherd_uv{{
                                {1.0f * kInv16, 0.0f},
                                {1.0f * kInv16, 1.0f},
                                {15.0f * kInv16, 1.0f},
                                {15.0f * kInv16, 0.0f}
                            }};
                            for (int di = 0; di < 6; ++di) {
                                const auto dir = static_cast<assets::Direction>(di);
                                auto corners = build_face_corners(blo, bhi, dir);
                                for (auto& p : corners) {
                                    p = rotate_vec_y_center(p, facing_deg);
                                    p[0] += bx;
                                    p[1] += by;
                                    p[2] += bz;
                                }
                                const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                                if (dir == assets::Direction::Up) {
                                    const std::array<Vec2, 4> top_uv{{
                                        {0.0f, 13.0f * inv32}, {0.0f, 27.0f * inv32},
                                        {14.0f * inv32, 27.0f * inv32}, {14.0f * inv32, 13.0f * inv32}}};
                                    collector.emit_quad(base_tex, assets::AlphaClass::Opaque, corners, n, top_uv, {255, 255, 255, 255});
                                } else if (dir == assets::Direction::Down) {
                                    const std::array<Vec2, 4> bot_uv{{
                                        {14.0f * inv32, 13.0f * inv32}, {14.0f * inv32, 27.0f * inv32},
                                        {28.0f * inv32, 27.0f * inv32}, {28.0f * inv32, 13.0f * inv32}}};
                                    collector.emit_quad(base_tex, assets::AlphaClass::Opaque, corners, n, bot_uv, {255, 255, 255, 255});
                                } else {
                                    std::size_t sidx = 3;
                                    if (dir == assets::Direction::South) sidx = 0;
                                    else if (dir == assets::Direction::West) sidx = 1;
                                    else if (dir == assets::Direction::East) sidx = 2;
                                    else sidx = 3;
                                    collector.emit_quad(sherd_tex[sidx], assets::AlphaClass::Opaque, corners, n, sherd_uv, {255, 255, 255, 255});
                                }
                            }
                            // Neck [5..11, 16..17, 5..11] (sides live at y=11, x=0..23 in 32x32 decorated_pot_base.png -> v=5.0f + dz=6.0f = 11)
                            // and Collar [4..12, 17..20, 4..12] (u=0, v=0 -> top/bottom y=0..7, sides y=8..10)
                            constexpr unsigned kSkipUpDown =
                                (1U << static_cast<unsigned>(assets::Direction::Up)) |
                                (1U << static_cast<unsigned>(assets::Direction::Down));
                            emit_entity_uv_box({5.0f, 16.0f, 5.0f}, {11.0f, 17.0f, 11.0f}, base_tex,
                                               0.0f, 5.0f, 6.0f, 1.0f, 6.0f, 32.0f, 32.0f, facing_deg,
                                               false, kSkipUpDown);
                            emit_entity_uv_box({4.0f, 17.0f, 4.0f}, {12.0f, 20.0f, 12.0f}, base_tex,
                                               0.0f, 0.0f, 8.0f, 3.0f, 8.0f, 32.0f, 32.0f, facing_deg);
                        } else {
                            emit_builtin_box({1.0f, 0.0f, 1.0f}, {15.0f, 16.0f, 15.0f}, builtin_particle_tex);
                            emit_builtin_box({5.0f, 16.0f, 5.0f}, {11.0f, 17.0f, 11.0f}, builtin_particle_tex);
                            emit_builtin_box({4.0f, 17.0f, 4.0f}, {12.0f, 20.0f, 12.0f}, builtin_particle_tex);
                        }
                    } else if (bid == "minecraft:conduit") {
                        const std::string cbase = "minecraft:entity/conduit/base";
                        const std::string ccage = "minecraft:entity/conduit/cage";
                        if (textures.load_texture(cbase).ok()) {
                            emit_entity_uv_box({5.0f, 5.0f, 5.0f}, {11.0f, 11.0f, 11.0f}, cbase,
                                               0.0f, 0.0f, 6.0f, 6.0f, 6.0f, 32.0f, 16.0f, 0.0f);
                            if (textures.load_texture(ccage).ok()) {
                                emit_entity_uv_box({4.0f, 4.0f, 4.0f}, {12.0f, 12.0f, 12.0f}, ccage,
                                                   0.0f, 0.0f, 8.0f, 8.0f, 8.0f, 32.0f, 16.0f,
                                                   0.0f, false, 0U, {8.0f, 8.0f, 8.0f}, {0.0f, 0.0f, 0.0f},
                                                   {255, 255, 255, 255}, assets::AlphaClass::Cutout);
                            }
                        } else {
                            emit_builtin_box({5.0f, 5.0f, 5.0f}, {11.0f, 11.0f, 11.0f}, builtin_particle_tex);
                        }
                    } else if (bid.find("hanging_sign") != std::string_view::npos ||
                               bid.find("wall_sign") != std::string_view::npos ||
                               bid.find("sign") != std::string_view::npos) {
                        std::string_view ns = "minecraft";
                        std::string_view path = bid;
                        if (const auto colon = bid.find(':'); colon != std::string_view::npos) {
                            ns = bid.substr(0, colon);
                            path = bid.substr(colon + 1);
                        }
                        // Handles standard `<wood>_sign` / `<wood>_wall_sign` / `<wood>_hanging_sign` / `<wood>_wall_hanging_sign`
                        // AND Farmer's Delight `<color>_canvas_sign` / `<color>_hanging_canvas_sign` / `<color>_wall_hanging_canvas_sign`!
                        const bool is_hanging = (path.find("hanging") != std::string_view::npos);
                        const bool is_wall_hs = (is_hanging && path.find("wall") != std::string_view::npos);
                        const bool is_wall_sign = (!is_hanging && path.find("wall") != std::string_view::npos);

                        std::string_view wood = path;
                        if (path == "canvas_sign" || path == "canvas_wall_sign" ||
                            path == "hanging_canvas_sign" || path == "wall_hanging_canvas_sign") {
                            wood = "canvas";
                        } else if (const auto p = wood.find("_wall_hanging_canvas_sign"); p != std::string_view::npos) wood = wood.substr(0, p);
                        else if (const auto p2 = wood.find("_hanging_canvas_sign"); p2 != std::string_view::npos) wood = wood.substr(0, p2);
                        else if (const auto p3 = wood.find("_canvas_wall_sign"); p3 != std::string_view::npos) wood = wood.substr(0, p3);
                        else if (const auto p4 = wood.find("_canvas_sign"); p4 != std::string_view::npos) wood = wood.substr(0, p4);
                        else if (const auto p5 = wood.find("_wall_hanging_sign"); p5 != std::string_view::npos) wood = wood.substr(0, p5);
                        else if (const auto p6 = wood.find("_hanging_sign"); p6 != std::string_view::npos) wood = wood.substr(0, p6);
                        else if (const auto p7 = wood.find("_wall_sign"); p7 != std::string_view::npos) wood = wood.substr(0, p7);
                        else if (const auto p8 = wood.find("_sign"); p8 != std::string_view::npos) wood = wood.substr(0, p8);

                        auto probe_entity_sign_tex = [&](bool hanging_sheet) -> std::string {
                            const std::string sub = hanging_sheet ? "entity/signs/hanging/" : "entity/signs/";
                            std::vector<std::string> candidates;
                            const bool is_canvas = (path.find("canvas") != std::string_view::npos);
                            if (is_canvas) {
                                const bool undyed = (wood == "canvas" || wood == "wall_hanging_canvas" ||
                                                     wood == "hanging_canvas" || wood == "canvas_wall" || wood.empty());
                                if (undyed) {
                                    candidates.push_back(std::string(ns) + ":" + sub + "canvas");
                                } else {
                                    candidates.push_back(std::string(ns) + ":" + sub + "canvas_" + std::string(wood));
                                    candidates.push_back(std::string(ns) + ":" + sub + std::string(wood) + "_canvas");
                                }
                            }
                            if (!wood.empty()) {
                                candidates.push_back(std::string(ns) + ":" + sub + std::string(wood));
                                if (ns != "minecraft") {
                                    candidates.push_back("minecraft:" + sub + std::string(wood));
                                }
                            }
                            for (const auto& cand : candidates) {
                                if (auto loaded = textures.load_texture(cand); loaded.ok()) {
                                    // Authentic Minecraft sign entity atlases are 2:1 (e.g. 64x32); avoid UV-distorting 1:1 block icons
                                    if (loaded.value()->frame_width >= loaded.value()->frame_height * 2) {
                                        return cand;
                                    }
                                }
                            }
                            return {};
                        };

                        // Minecraft block `rotation=0` faces South (+Z), while our local model front faces North (-Z),
                        // so standing signs & ceiling hanging signs require +180 deg offset!
                        const float syaw = (is_wall_hs || is_wall_sign)
                            ? facing_deg
                            : (180.0f + static_cast<float>(parse_small_int_prop(st, "rotation", 0) & 15) * 22.5f);

                        if (is_hanging) {
                            const std::string htex = probe_entity_sign_tex(true);
                            const bool hs_attached =
                                (!is_wall_hs) &&
                                (st.properties.find("attached") != st.properties.end() &&
                                 st.properties.at("attached") == "true");
                            if (!htex.empty()) {
                                emit_entity_uv_box({1.0f, 0.0f, 7.0f}, {15.0f, 10.0f, 9.0f}, htex,
                                                   0.0f, 12.0f, 14.0f, 10.0f, 2.0f, 64.0f, 32.0f, syaw);
                                if (is_wall_hs) {
                                    emit_entity_uv_box({0.0f, 14.0f, 6.0f}, {16.0f, 16.0f, 10.0f}, htex,
                                                       0.0f, 0.0f, 16.0f, 2.0f, 4.0f, 64.0f, 32.0f, syaw);
                                }
                                // Authentic vanilla HangingSignRenderer iron chains (64x32 entity/signs/hanging/<wood>.png):
                                // - attached ceiling signs: V-chains sheet (14x6 px at u=14..28, v=6..12)
                                // - wall & unattached ceiling signs: paired crossed chains at x=2.5 and x=13.5 (u=0..3 & u=6..9, v=6..12)
                                auto emit_chain_plane = [&](float cx16, float half_w16, float y0_16, float y1_16,
                                                            float local_yaw_deg, float u0_px, float u1_px,
                                                            float v0_px, float v1_px) {
                                    const Vec3 qlo{(cx16 - half_w16) * kInv16, y0_16 * kInv16, 8.0f * kInv16};
                                    const Vec3 qhi{(cx16 + half_w16) * kInv16, y1_16 * kInv16, 8.0f * kInv16};
                                    const Vec3 piv{cx16, (y0_16 + y1_16) * 0.5f, 8.0f};
                                    const std::array<Vec2, 4> uvs{{
                                        {u0_px / 64.0f, v0_px / 32.0f},
                                        {u0_px / 64.0f, v1_px / 32.0f},
                                        {u1_px / 64.0f, v1_px / 32.0f},
                                        {u1_px / 64.0f, v0_px / 32.0f},
                                    }};
                                    auto emit_side = [&](assets::Direction d) {
                                        auto c = build_face_corners(qlo, qhi, d);
                                        for (auto& p : c) {
                                            if (std::fabs(local_yaw_deg) > 1e-4f) {
                                                p = rotate_vec_pivot_xyz(p, piv, {0.0f, local_yaw_deg, 0.0f});
                                            }
                                            p = rotate_vec_y_center(p, syaw);
                                            p[0] += bx;
                                            p[1] += by;
                                            p[2] += bz;
                                        }
                                        const Vec3 n = compute_quad_normal(c[0], c[1], c[2]);
                                        collector.emit_quad(htex, assets::AlphaClass::Cutout, c, n, uvs, {255, 255, 255, 255});
                                    };
                                    emit_side(assets::Direction::South);
                                    if (!options.deduplicate_double_sided_faces) {
                                        emit_side(assets::Direction::North);
                                    }
                                };
                                if (hs_attached) {
                                    emit_chain_plane(8.0f, 7.0f, 10.0f, 16.0f, 0.0f, 14.0f, 28.0f, 6.0f, 12.0f);
                                } else {
                                    const float ch_top = is_wall_hs ? 14.5f : 16.0f;
                                    const float ch_v0 = is_wall_hs ? 7.5f : 6.0f;
                                    for (const float cx16 : {2.5f, 13.5f}) {
                                        emit_chain_plane(cx16, 1.5f, 10.0f, ch_top,  45.0f, 0.0f, 3.0f, ch_v0, 12.0f);
                                        emit_chain_plane(cx16, 1.5f, 10.0f, ch_top, -45.0f, 6.0f, 9.0f, ch_v0, 12.0f);
                                    }
                                }
                            } else {
                                emit_builtin_box({1.0f, 0.0f, 7.0f}, {15.0f, 10.0f, 9.0f}, builtin_particle_tex, {255, 255, 255, 255}, syaw);
                                if (is_wall_hs) {
                                    emit_builtin_box({0.0f, 14.0f, 6.0f}, {16.0f, 16.0f, 10.0f}, builtin_particle_tex, {255, 255, 255, 255}, syaw);
                                }
                                const float ch_top = is_wall_hs ? 14.0f : 16.0f;
                                emit_builtin_box({2.0f, 10.0f, 7.5f}, {3.0f, ch_top, 8.5f}, builtin_particle_tex, {110, 118, 126, 255}, syaw);
                                emit_builtin_box({13.0f, 10.0f, 7.5f}, {14.0f, ch_top, 8.5f}, builtin_particle_tex, {110, 118, 126, 255}, syaw);
                            }
                        } else if (is_wall_sign) {
                            // Seat wall signs cleanly into an opaque supporting wall (+0.02 px back overlap) and cull
                            // the hidden coplanar South back face so zero micro-gap or Z-fighting appears on any GPU backend.
                            std::int32_t back_dx = 0;
                            std::int32_t back_dz = 1; // facing=north (0 deg) attaches to +Z wall
                            const int facing_i = facing_rot_y_deg(st);
                            if (facing_i == 90) {
                                back_dx = -1; back_dz = 0; // east -> -X wall
                            } else if (facing_i == 180) {
                                back_dx = 0; back_dz = -1; // south -> -Z wall
                            } else if (facing_i == 270) {
                                back_dx = 1; back_dz = 0;  // west -> +X wall
                            }
                            const bool back_is_opaque =
                                options.face_culling && !self_is_separated_anim &&
                                is_full_opaque_occluder(get_block_fast(wx + back_dx, wy, wz + back_dz));
                            const float wall_z1 = back_is_opaque ? 16.02f : 16.0f;
                            const unsigned wall_skip_mask = back_is_opaque
                                ? (1U << static_cast<unsigned>(assets::Direction::South))
                                : 0U;
                            const std::string stex = probe_entity_sign_tex(false);
                            if (!stex.empty()) {
                                emit_entity_uv_box({0.0f, 4.5f, 14.67f}, {16.0f, 12.5f, wall_z1}, stex,
                                                   0.0f, 0.0f, 24.0f, 12.0f, 2.0f, 64.0f, 32.0f, syaw,
                                                   false, wall_skip_mask);
                            } else {
                                emit_builtin_box({0.0f, 4.5f, 14.67f}, {16.0f, 12.5f, wall_z1},
                                                 builtin_particle_tex, {255, 255, 255, 255}, syaw, wall_skip_mask);
                            }
                        } else {
                            const std::string stex = probe_entity_sign_tex(false);
                            if (!stex.empty()) {
                                emit_entity_uv_box({7.33f, 0.0f, 7.33f}, {8.67f, 9.33f, 8.67f}, stex,
                                                   0.0f, 14.0f, 2.0f, 14.0f, 2.0f, 64.0f, 32.0f, syaw);
                                emit_entity_uv_box({0.0f, 9.0f, 7.33f}, {16.0f, 17.0f, 8.67f}, stex,
                                                   0.0f, 0.0f, 24.0f, 12.0f, 2.0f, 64.0f, 32.0f, syaw);
                            } else {
                                emit_builtin_box({7.0f, 0.0f, 7.0f}, {9.0f, 9.0f, 9.0f}, builtin_particle_tex, {255, 255, 255, 255}, syaw);
                                emit_builtin_box({0.0f, 9.0f, 7.33f}, {16.0f, 17.0f, 8.67f}, builtin_particle_tex, {255, 255, 255, 255}, syaw);
                            }
                        }

                        // Procedural sign text overlay (<=1.19.4 Text1..4, 1.20-1.21.4 JSON, 1.21.5-26.4+ SNBT/NBT)
                        if (auto sbit = sign_be_map.find(world::BlockPos{wx, wy, wz});
                            sbit != sign_be_map.end() && sbit->second != nullptr) {
                            const auto decoded_sign = detail::decode_sign_text_from_nbt(*sbit->second);
                            auto emit_sign_text_quad = [&](const detail::SignFaceText& face_txt,
                                                           assets::Direction face_dir,
                                                           float x0_16, float y0_16, float x1_16, float y1_16, float z_16) {
                                const std::string txt_tex = detail::bake_sign_text_overlay_texture(
                                    face_txt, is_hanging, textures);
                                if (txt_tex.empty()) return;
                                const Vec3 qlo{x0_16 * kInv16, y0_16 * kInv16, z_16 * kInv16};
                                const Vec3 qhi{x1_16 * kInv16, y1_16 * kInv16, z_16 * kInv16};
                                auto corners = build_face_corners(qlo, qhi, face_dir);
                                for (auto& p : corners) {
                                    p = rotate_vec_y_center(p, syaw);
                                    p[0] += bx;
                                    p[1] += by;
                                    p[2] += bz;
                                }
                                const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                                const std::array<Vec2, 4> uvs{{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                                collector.emit_quad(
                                    txt_tex,
                                    assets::AlphaClass::Cutout,
                                    corners,
                                    n,
                                    uvs,
                                    {255, 255, 255, 255},
                                    face_txt.glowing ? 15U : 0U);
                            };
                            if (is_hanging) {
                                emit_sign_text_quad(decoded_sign.front, assets::Direction::North, 1.4f, 0.4f, 14.6f, 9.6f, 6.96f);
                                emit_sign_text_quad(decoded_sign.back,  assets::Direction::South, 1.4f, 0.4f, 14.6f, 9.6f, 9.04f);
                            } else if (is_wall_sign) {
                                emit_sign_text_quad(decoded_sign.front, assets::Direction::North, 0.4f, 4.8f, 15.6f, 12.2f, 14.63f);
                            } else {
                                emit_sign_text_quad(decoded_sign.front, assets::Direction::North, 0.4f, 9.3f, 15.6f, 16.7f, 7.29f);
                                emit_sign_text_quad(decoded_sign.back,  assets::Direction::South, 0.4f, 9.3f, 15.6f, 16.7f, 8.71f);
                            }
                        }
                    } else if (bid.find("banner") != std::string_view::npos) {
                        // Authentic 2-block-tall vanilla BannerModel (64x64 banner_base.png + entity/banner/base.png
                        // + real layered NBT banner patterns from BlockEntity `patterns` / `Patterns`!).
                        const bool is_wall_banner = (bid.find("wall_banner") != std::string_view::npos);
                        const float banner_yaw = is_wall_banner
                            ? facing_deg
                            : (180.0f + static_cast<float>(parse_small_int_prop(st, "rotation", 0) & 15) * 22.5f);
                        std::string_view color_sv = bid;
                        if (color_sv.starts_with("minecraft:")) color_sv.remove_prefix(10);
                        if (color_sv.ends_with("_wall_banner")) color_sv.remove_suffix(12);
                        else if (color_sv.ends_with("_banner")) color_sv.remove_suffix(7);

                        const auto base_col = dye_color_rgba(color_sv);

                        std::string banner_tex;
                        if (textures.load_texture("minecraft:entity/banner_base").ok()) {
                            banner_tex = "minecraft:entity/banner_base";
                        } else if (textures.load_texture("minecraft:entity/banner/banner_base").ok()) {
                            banner_tex = "minecraft:entity/banner/banner_base";
                        }

                        std::string cloth_base_tex;
                        if (textures.load_texture("minecraft:entity/banner/base").ok()) {
                            cloth_base_tex = "minecraft:entity/banner/base";
                        } else if (!banner_tex.empty()) {
                            cloth_base_tex = banner_tex;
                        }

                        const std::string wool_tex = "minecraft:block/" + std::string(color_sv) + "_wool";
                        const std::string fallback_cloth_tex = textures.load_texture(wool_tex).ok() ? wool_tex : builtin_particle_tex;

                        const float z_off = is_wall_banner ? 7.33f : 0.0f;
                        const float y_off = is_wall_banner ? -12.0f : 0.0f;
                        // Cloth hangs in front of the pole on the -Z front face (cloth_z0 = 6.45, z1 = 7.25)
                        // so the front pattern faces outward instead of into the wooden pole!
                        const float cloth_z0 = 6.45f + z_off;
                        const float cloth_z1 = cloth_z0 + 0.80f;

                        if (!banner_tex.empty()) {
                            // Vanilla standing banner: pole 2x42x2 @ 2/3 => 1.33x28x1.33 px;
                            // crossbar 20x2x2 @ 2/3 => 13.33x1.33x1.33 px at y=28..29.33;
                            // cloth 20x40x1 @ 2/3 => 13.33x26.67x0.80 px hanging from y=28.67 down to y=2.0!
                            if (!is_wall_banner) {
                                emit_entity_uv_box({7.33f, 0.0f, 7.33f}, {8.67f, 28.0f, 8.67f}, banner_tex,
                                                   44.0f, 0.0f, 2.0f, 42.0f, 2.0f, 64.0f, 64.0f, banner_yaw);
                            }
                            emit_entity_uv_box({1.33f, 28.0f + y_off, 7.33f + z_off},
                                               {14.67f, 29.33f + y_off, 8.67f + z_off}, banner_tex,
                                               0.0f, 42.0f, 20.0f, 2.0f, 2.0f, 64.0f, 64.0f, banner_yaw);
                            if (!cloth_base_tex.empty()) {
                                // CPU-composite base dye + all NBT pattern layers into ONE cached opaque texture!
                                // Eliminates Z-fighting, broken painter's order (ominous banner!), and V-flip issues.
                                std::vector<BannerPatternLayer> layers;
                                if (auto bbit = banner_be_map.find(world::BlockPos{wx, wy, wz});
                                    bbit != banner_be_map.end() && bbit->second != nullptr) {
                                    layers = decode_banner_patterns_from_nbt(*bbit->second);
                                }
                                const std::string baked_tex = bake_composited_banner_texture(
                                    color_sv, base_col, layers, cloth_base_tex, textures);
                                const std::array<std::uint8_t, 4> cloth_tint =
                                    (baked_tex == cloth_base_tex)
                                        ? base_col
                                        : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                                // Vanilla resting tilt (~1.5 deg outward around crossbar) separates vertically stacked
                                // wall banners (Y and Y-1) cleanly, eliminating coplanar Z-fighting.
                                const Vec3 cloth_pivot{8.0f, 28.67f + y_off, 8.0f + z_off};
                                const Vec3 cloth_tilt{is_wall_banner ? 1.5f : 0.0f, 0.0f, 0.0f};
                                emit_entity_uv_box({1.33f, 2.0f + y_off, cloth_z0},
                                                   {14.67f, 28.67f + y_off, cloth_z1}, baked_tex,
                                                   0.0f, 0.0f, 20.0f, 40.0f, 1.0f, 64.0f, 64.0f, banner_yaw,
                                                   false, 0U, cloth_pivot, cloth_tilt,
                                                   cloth_tint, assets::AlphaClass::Opaque);
                            } else {
                                emit_builtin_box({1.33f, 2.0f + y_off, cloth_z0},
                                                 {14.67f, 28.67f + y_off, cloth_z1},
                                                 fallback_cloth_tex, {255, 255, 255, 255}, banner_yaw);
                            }
                        } else {
                            if (!is_wall_banner) {
                                emit_builtin_box({7.33f, 0.0f, 7.33f}, {8.67f, 28.0f, 8.67f}, builtin_particle_tex, {255, 255, 255, 255}, banner_yaw);
                            }
                            emit_builtin_box({1.33f, 28.0f + y_off, 7.33f + z_off}, {14.67f, 29.33f + y_off, 8.67f + z_off}, builtin_particle_tex, {255, 255, 255, 255}, banner_yaw);
                            emit_builtin_box({1.33f, 2.0f + y_off, cloth_z0}, {14.67f, 28.67f + y_off, cloth_z1}, fallback_cloth_tex, base_col, banner_yaw);
                        }
                    } else if (bid.find("skull") != std::string_view::npos ||
                               bid.find("head") != std::string_view::npos) {
                        const bool is_wall =
                            (bid.find("wall_skull") != std::string_view::npos ||
                             bid.find("wall_head") != std::string_view::npos);
                        // Vanilla SkullBlock: floor rotation=0 faces North (-Z), matching emit_entity_uv_box local front!
                        // (Unlike StandingSignBlock/BannerBlock, floor skulls do NOT add +180 deg.)
                        const float head_yaw = is_wall
                            ? facing_deg
                            : (static_cast<float>(parse_small_int_prop(st, "rotation", 0) & 15) * 22.5f);

                        std::string head_tex;
                        bool is_piglin = false;
                        bool is_dragon = false;
                        if (bid.find("player") != std::string_view::npos) {
                            const world::RawBlockEntity* skull_be = nullptr;
                            if (auto skit = skull_be_map.find(world::BlockPos{wx, wy, wz});
                                skit != skull_be_map.end()) {
                                skull_be = skit->second;
                            }
                            const auto resolved_skin = detail::resolve_player_head_skin(skull_be, textures);
                            head_tex = resolved_skin.texture_id;
                        } else if (bid.find("wither_skeleton") != std::string_view::npos) {
                            head_tex = "minecraft:entity/skeleton/wither_skeleton";
                        } else if (bid.find("skeleton") != std::string_view::npos) {
                            head_tex = "minecraft:entity/skeleton/skeleton";
                        } else if (bid.find("zombie") != std::string_view::npos) {
                            head_tex = "minecraft:entity/zombie/zombie";
                        } else if (bid.find("creeper") != std::string_view::npos) {
                            head_tex = "minecraft:entity/creeper/creeper";
                        } else if (bid.find("piglin") != std::string_view::npos) {
                            head_tex = "minecraft:entity/piglin/piglin";
                            is_piglin = true;
                        } else if (bid.find("dragon") != std::string_view::npos) {
                            head_tex = "minecraft:entity/enderdragon/dragon";
                            is_dragon = true;
                        }

                        auto loaded_head = head_tex.empty()
                            ? io::Result<std::shared_ptr<const assets::DecodedTexture>>(io::make_error("none"))
                            : textures.load_texture(head_tex);

                        if (loaded_head && loaded_head.value() != nullptr) {
                            const int tw = loaded_head.value()->frame_width;
                            const int th = loaded_head.value()->frame_height;
                            const float base_tw = is_dragon ? 256.0f : 64.0f;
                            const float base_th = is_dragon ? 256.0f : ((th * 2 == tw) ? 32.0f : 64.0f);

                            const float y0 = is_wall ? 4.0f : 0.0f;
                            const float z0 = is_wall ? 8.0f : 4.0f;
                            bool head_powered = false;
                            if (auto pit = st.properties.find("powered"); pit != st.properties.end()) {
                                head_powered = (pit->second == "true");
                            }
                            if (is_dragon) {
                                // Authentic DragonHeadModel (0.75x scale of 16x16x16 mob head):
                                // cranium + upper snout + hinged lower jaw (opens on powered=true) + 2 top horns + 2 nostrils
                                const float z_back = is_wall ? 16.0f : 14.0f;
                                const float z_front = z_back - 12.0f;
                                const float jaw_deg = head_powered ? -18.0f : -2.0f;
                                // Cranium (12x12x12)
                                emit_entity_uv_box({2.0f, y0, z_front}, {14.0f, y0 + 12.0f, z_back}, head_tex,
                                                   112.0f, 30.0f, 16.0f, 16.0f, 16.0f, base_tw, base_th, head_yaw);
                                // Upper snout (9x3.75x10.5)
                                emit_entity_uv_box({3.5f, y0 + 3.5f, z_front - 10.5f}, {12.5f, y0 + 7.25f, z_front}, head_tex,
                                                   176.0f, 44.0f, 12.0f, 5.0f, 16.0f, base_tw, base_th, head_yaw);
                                // Hinged lower jaw (9x3.0x10.5, rotates downward around rear hinge when powered)
                                emit_entity_uv_box({3.5f, y0 + 0.5f, z_front - 10.5f}, {12.5f, y0 + 3.5f, z_front}, head_tex,
                                                   176.0f, 65.0f, 12.0f, 4.0f, 16.0f, base_tw, base_th, head_yaw,
                                                   false, 0U, {8.0f, y0 + 3.5f, z_front}, {jaw_deg, 0.0f, 0.0f});
                                // Two top scale horns / ears (1.5x3.0x4.5)
                                emit_entity_uv_box({3.5f, y0 + 12.0f, z_front + 3.0f}, {5.0f, y0 + 15.0f, z_front + 7.5f}, head_tex,
                                                   0.0f, 0.0f, 2.0f, 4.0f, 6.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({11.0f, y0 + 12.0f, z_front + 3.0f}, {12.5f, y0 + 15.0f, z_front + 7.5f}, head_tex,
                                                   0.0f, 0.0f, 2.0f, 4.0f, 6.0f, base_tw, base_th, head_yaw);
                                // Two snout nostrils (1.5x1.5x3.0)
                                emit_entity_uv_box({4.25f, y0 + 7.25f, z_front - 9.75f}, {5.75f, y0 + 8.75f, z_front - 6.75f}, head_tex,
                                                   112.0f, 0.0f, 2.0f, 2.0f, 4.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({10.25f, y0 + 7.25f, z_front - 9.75f}, {11.75f, y0 + 8.75f, z_front - 6.75f}, head_tex,
                                                   112.0f, 0.0f, 2.0f, 2.0f, 4.0f, base_tw, base_th, head_yaw);
                            } else if (is_piglin) {
                                // Authentic PiglinHeadModel: cranium + flush snout + 2 white tusks + hinged outward floppy ears
                                const float ear_deg = head_powered ? 44.0f : 30.0f;
                                emit_entity_uv_box({3.0f, y0, z0}, {13.0f, y0 + 8.0f, z0 + 8.0f}, head_tex,
                                                   0.0f, 0.0f, 10.0f, 8.0f, 8.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({6.0f, y0, z0 - 1.0f}, {10.0f, y0 + 4.0f, z0}, head_tex,
                                                   31.0f, 1.0f, 4.0f, 4.0f, 1.0f, base_tw, base_th, head_yaw);
                                // Two protruding white 3D tusks on either side of snout
                                emit_entity_uv_box({10.0f, y0, z0 - 1.0f}, {11.0f, y0 + 2.0f, z0}, head_tex,
                                                   2.0f, 0.0f, 1.0f, 2.0f, 1.0f, base_tw, base_th, head_yaw);
                                emit_entity_uv_box({5.0f, y0, z0 - 1.0f}, {6.0f, y0 + 2.0f, z0}, head_tex,
                                                   2.0f, 4.0f, 1.0f, 2.0f, 1.0f, base_tw, base_th, head_yaw);
                                // Two floppy ears hinged at the top edge and flared outward (±30 deg resting, ±44 deg powered)
                                emit_entity_uv_box({13.0f, y0 + 1.0f, z0 + 2.0f}, {14.0f, y0 + 6.0f, z0 + 6.0f}, head_tex,
                                                   39.0f, 6.0f, 1.0f, 5.0f, 4.0f, base_tw, base_th, head_yaw,
                                                   false, 0U, {13.0f, y0 + 6.0f, z0 + 4.0f}, {0.0f, 0.0f, ear_deg});
                                emit_entity_uv_box({2.0f, y0 + 1.0f, z0 + 2.0f}, {3.0f, y0 + 6.0f, z0 + 6.0f}, head_tex,
                                                   51.0f, 6.0f, 1.0f, 5.0f, 4.0f, base_tw, base_th, head_yaw,
                                                   false, 0U, {3.0f, y0 + 6.0f, z0 + 4.0f}, {0.0f, 0.0f, -ear_deg});
                            } else {
                                emit_entity_uv_box({4.0f, y0, z0}, {12.0f, y0 + 8.0f, z0 + 8.0f}, head_tex,
                                                   0.0f, 0.0f, 8.0f, 8.0f, 8.0f, base_tw, base_th, head_yaw);
                            }
                        } else if (is_wall) {
                            emit_builtin_box({4.0f, 4.0f, 8.0f}, {12.0f, 12.0f, 16.0f}, builtin_particle_tex, {255, 255, 255, 255}, head_yaw);
                        } else {
                            emit_builtin_box({4.0f, 0.0f, 4.0f}, {12.0f, 8.0f, 12.0f}, builtin_particle_tex, {255, 255, 255, 255}, head_yaw);
                        }
                    } else if (bid == "minecraft:end_portal") {
                        emit_builtin_box({0.0f, 4.0f, 0.0f}, {16.0f, 12.0f, 16.0f}, builtin_particle_tex, {28, 36, 56, 255});
                    } else if (bid == "minecraft:end_gateway") {
                        emit_builtin_box({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, builtin_particle_tex, {28, 36, 56, 255});
                    }
                }
            }
        }
    }

    // 3. World Entities (MC 1.17+ entities/r.X.Z.mca & <=1.16 chunk Entities):
    // Paintings, Item Frames, Glow Item Frames, Boats & Chest Boats, Armor Stands, Minecarts,
    // Display Entities (block_display / item_display) and optional Generic Mob Markers.
    if (options.include_entities || options.include_display_entities || options.include_generic_mob_markers) {
        auto painting_size_blocks = [](std::string_view motif) -> std::pair<int, int> {
            if (motif.starts_with("minecraft:")) motif.remove_prefix(10);
            struct PSpec { std::string_view id; int w; int h; };
            static constexpr PSpec kSpecs[] = {
                {"kebab", 1, 1}, {"aztec", 1, 1}, {"alban", 1, 1}, {"aztec2", 1, 1},
                {"bomb", 1, 1}, {"plant", 1, 1}, {"wasteland", 1, 1}, {"meditative", 1, 1},
                {"pool", 2, 1}, {"courbet", 2, 1}, {"sea", 2, 1}, {"sunset", 2, 1}, {"creebet", 2, 1},
                {"wanderer", 1, 2}, {"graham", 1, 2}, {"prairie_ride", 1, 2},
                {"match", 2, 2}, {"bust", 2, 2}, {"stage", 2, 2}, {"void", 2, 2},
                {"skull_and_roses", 2, 2}, {"wither", 2, 2}, {"baroque", 2, 2}, {"humble", 2, 2},
                {"earth", 2, 2}, {"wind", 2, 2}, {"water", 2, 2}, {"fire", 2, 2},
                {"bouquet", 3, 3}, {"cavebird", 3, 3}, {"cotan", 3, 3}, {"endboss", 3, 3},
                {"fern", 3, 3}, {"owlemons", 3, 3}, {"sunflowers", 3, 3}, {"tides", 3, 3}, {"dennis", 3, 3},
                {"backyard", 3, 4}, {"pond", 3, 4},
                {"fighters", 4, 2}, {"changing", 4, 2}, {"finding", 4, 2}, {"lowmist", 4, 2}, {"passage", 4, 2},
                {"skeleton", 4, 3}, {"donkey_kong", 4, 3},
                {"pointer", 4, 4}, {"pigscene", 4, 4}, {"burning_skull", 4, 4}, {"orb", 4, 4}, {"unpacked", 4, 4},
            };
            for (const auto& s : kSpecs) {
                if (s.id == motif) return {s.w, s.h};
            }
            return {1, 1};
        };

        // Authentic Minecraft EntityModel box emitter:
        // - local box in entity pixels [from_px .. to_px] (16 px = 1 block, +Y up)
        // - rotated around pivot_px by part_rot_deg (X, then Y, then Z)
        // - shifted by post_offset_px, scaled by ent_scale, rotated by ent_yaw_deg around +Y, placed at ent_center.
        auto emit_ent_part = [&](Vec3 ent_center,
                                 float ent_yaw_deg,
                                 float ent_scale,
                                 Vec3 from_px,
                                 Vec3 to_px,
                                 Vec3 pivot_px,
                                 Vec3 part_rot_deg,
                                 Vec3 post_offset_px,
                                 const std::string& tex,
                                 float tex_w,
                                 float tex_h,
                                 float u,
                                 float v,
                                 float dx,
                                 float dy,
                                 float dz,
                                 bool y_invert_chest = false,
                                 bool flip_v_sides = false,
                                 unsigned skip_mask = 0U,
                                 float side_trim_top_px = 0.0f,
                                 std::array<std::uint8_t, 4> col = {255, 255, 255, 255},
                                 std::optional<assets::AlphaClass> alpha_ov = assets::AlphaClass::Opaque) {
            const float inv_tw = 1.0f / std::max(1.0f, tex_w);
            const float inv_th = 1.0f / std::max(1.0f, tex_h);
            const float safe_ent_yaw = std::isfinite(ent_yaw_deg) ? ent_yaw_deg : 0.0f;
            const float safe_rx = std::isfinite(part_rot_deg[0]) ? part_rot_deg[0] : 0.0f;
            const float safe_ry = std::isfinite(part_rot_deg[1]) ? part_rot_deg[1] : 0.0f;
            const float safe_rz = std::isfinite(part_rot_deg[2]) ? part_rot_deg[2] : 0.0f;
            const float yaw_rad = safe_ent_yaw * (kPi / 180.0f);
            const float cy = std::cos(yaw_rad);
            const float sy = std::sin(yaw_rad);
            const float rx_rad = safe_rx * (kPi / 180.0f);
            const float ry_rad = safe_ry * (kPi / 180.0f);
            const float rz_rad = safe_rz * (kPi / 180.0f);
            const bool has_rx = std::fabs(safe_rx) > 1e-4f;
            const bool has_ry = std::fabs(safe_ry) > 1e-4f;
            const bool has_rz = std::fabs(safe_rz) > 1e-4f;
            const float crx = std::cos(rx_rad), srx = std::sin(rx_rad);
            const float cry = std::cos(ry_rad), sry = std::sin(ry_rad);
            const float crz = std::cos(rz_rad), srz = std::sin(rz_rad);

            const float sv0 = flip_v_sides ? (v + dz + dy - side_trim_top_px) : (v + dz + side_trim_top_px);
            const float sv1 = flip_v_sides ? (v + dz) : (v + dz + dy);

            for (int di = 0; di < 6; ++di) {
                if ((skip_mask & (1U << static_cast<unsigned>(di))) != 0U) {
                    continue;
                }
                const auto dir = static_cast<assets::Direction>(di);
                auto corners = build_face_corners(from_px, to_px, dir);
                for (auto& p : corners) {
                    float px = p[0] - pivot_px[0];
                    float py = p[1] - pivot_px[1];
                    float pz = p[2] - pivot_px[2];
                    if (has_rx) {
                        const float ny = py * crx - pz * srx;
                        const float nz = py * srx + pz * crx;
                        py = ny;
                        pz = nz;
                    }
                    if (has_ry) {
                        const float nx = px * cry - pz * sry;
                        const float nz = px * sry + pz * cry;
                        px = nx;
                        pz = nz;
                    }
                    if (has_rz) {
                        const float nx = px * crz - py * srz;
                        const float ny = px * srz + py * crz;
                        px = nx;
                        py = ny;
                    }
                    px = (px + pivot_px[0] + post_offset_px[0]) * kInv16 * ent_scale;
                    py = (py + pivot_px[1] + post_offset_px[1]) * kInv16 * ent_scale;
                    pz = (pz + pivot_px[2] + post_offset_px[2]) * kInv16 * ent_scale;
                    const float wx_r = px * cy - pz * sy;
                    const float wz_r = px * sy + pz * cy;
                    p[0] = ent_center[0] + wx_r;
                    p[1] = ent_center[1] + py;
                    p[2] = ent_center[2] + wz_r;
                }
                const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);

                float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                if (y_invert_chest) {
                    switch (dir) {
                        case assets::Direction::West:  u0 = u;               u1 = u + dz;               v0 = sv0; v1 = sv1; break;
                        case assets::Direction::South: u0 = u + dz;          u1 = u + dz + dx;          v0 = sv0; v1 = sv1; break;
                        case assets::Direction::East:  u0 = u + dz + dx;     u1 = u + dz + dx + dz;     v0 = sv0; v1 = sv1; break;
                        case assets::Direction::North: u0 = u + dz + dx + dz;u1 = u + dz + dx + dz + dx;v0 = sv0; v1 = sv1; break;
                        case assets::Direction::Up:    u0 = u + dz + dx;     u1 = u + dz + 2.0f * dx;   v0 = v;   v1 = v + dz; break;
                        case assets::Direction::Down:  u0 = u + dz;          u1 = u + dz + dx;          v0 = v + dz; v1 = v; break;
                    }
                } else {
                    switch (dir) {
                        case assets::Direction::East:  u0 = u;               u1 = u + dz;               v0 = sv0; v1 = sv1; break;
                        case assets::Direction::North: u0 = u + dz;          u1 = u + dz + dx;          v0 = sv0; v1 = sv1; break;
                        case assets::Direction::West:  u0 = u + dz + dx;     u1 = u + dz + dx + dz;     v0 = sv0; v1 = sv1; break;
                        case assets::Direction::South: u0 = u + dz + dx + dz;u1 = u + dz + dx + dz + dx;v0 = sv0; v1 = sv1; break;
                        case assets::Direction::Up:    u0 = u + dz;          u1 = u + dz + dx;          v0 = v;   v1 = v + dz; break;
                        case assets::Direction::Down:  u0 = u + dz + dx;     u1 = u + dz + 2.0f * dx;   v0 = v + dz; v1 = v; break;
                    }
                }
                const std::array<Vec2, 4> uvs = {{
                    {u0 * inv_tw, v0 * inv_th},
                    {u0 * inv_tw, v1 * inv_th},
                    {u1 * inv_tw, v1 * inv_th},
                    {u1 * inv_tw, v0 * inv_th},
                }};
                collector.emit_quad(tex, alpha_ov, corners, n, uvs, col);
            }
        };

        auto pick_tex = [&](std::initializer_list<std::string_view> candidates) -> std::string {
            for (std::string_view cand : candidates) {
                if (!cand.empty() && textures.load_texture(cand).ok()) {
                    return std::string(cand);
                }
            }
            return "mmep:solid_fallback";
        };

        // Helper: emit a resolved JSON block model scaled & placed inside an entity (minecart or item frame)
        auto emit_embedded_block_model = [&](std::string_view block_id,
                                             const std::map<std::string, std::string>& props,
                                             auto transform_pt_01) -> bool {
            const auto app = models.resolve(block_id, props, 0);
            if (app.is_missing_fallback || app.parts.empty()) {
                return false;
            }
            bool any = false;
            for (const auto& part : app.parts) {
                if (!part.model) continue;
                for (const auto& elem : part.model->elements) {
                    const Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                    const Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};
                    for (int di = 0; di < 6; ++di) {
                        const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                        if (!fopt.has_value()) continue;
                        const auto& face = *fopt;
                        const auto base_dir = static_cast<assets::Direction>(di);
                        auto corners = build_face_corners(lo, hi, base_dir);
                        for (auto& p : corners) {
                            if (elem.rotation.has_value()) {
                                p = rotate_point_element(p, *elem.rotation);
                            }
                            p = rotate_point_variant(p, part.rot_x, part.rot_y, part.rot_z);
                            p = transform_pt_01(p);
                        }
                        const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                        auto uvs = build_face_uvs(face.uv, face.rotation);
                        collector.emit_quad(face.texture, std::nullopt, corners, n, uvs, {255, 255, 255, 255});
                        any = true;
                    }
                }
            }
            return any;
        };

        const std::int32_t ecx0 = world::block_to_chunk(x0);
        const std::int32_t ecx1 = world::block_to_chunk(x1);
        const std::int32_t ecz0 = world::block_to_chunk(z0);
        const std::int32_t ecz1 = world::block_to_chunk(z1);

        for (std::int32_t ecz = ecz0; ecz <= ecz1; ++ecz) {
            for (std::int32_t ecx = ecx0; ecx <= ecx1; ++ecx) {
                auto cit = chunk_cache.find(world::ChunkPos{ecx, ecz});
                if (cit == chunk_cache.end() || cit->second == nullptr || cit->second->entities.empty()) {
                    continue;
                }
                for (const auto& ent : cit->second->entities) {
                    const std::string_view eid = ent.id;
                    const bool is_item_frame_ent =
                        (eid == "minecraft:item_frame" || eid == "minecraft:glow_item_frame");
                    const bool is_display_ent =
                        (eid == "minecraft:block_display" || eid == "minecraft:item_display");
                    if (ent.invisible && !is_item_frame_ent && !is_display_ent) {
                        continue;
                    }
                    // Strict half-open [x0, x1+1) bounds + explicit isfinite guard (prevents NaN bypass & floor(NaN) UB)
                    if (!std::isfinite(ent.x) || !std::isfinite(ent.y) || !std::isfinite(ent.z) ||
                        !(ent.x >= static_cast<double>(x0) && ent.x < static_cast<double>(x1) + 1.0 &&
                          ent.y >= static_cast<double>(y0) && ent.y < static_cast<double>(y1) + 1.0 &&
                          ent.z >= static_cast<double>(z0) && ent.z < static_cast<double>(z1) + 1.0)) {
                        continue;
                    }
                    const Vec3 c_rel{
                        static_cast<float>(ent.x - static_cast<double>(result.origin.x)),
                        static_cast<float>(ent.y - static_cast<double>(result.origin.y)),
                        static_cast<float>(ent.z - static_cast<double>(result.origin.z)),
                    };
                    collector.set_active_block_type(ent.id.empty() ? std::string("entity:unknown") : ("entity:" + ent.id));

                    if (options.include_entities && eid == "minecraft:painting") {
                        std::string motif = ent.variant.empty() ? "kebab" : ent.variant;
                        if (motif.starts_with("minecraft:")) motif.erase(0, 10);
                        std::string motif_lower;
                        motif_lower.reserve(motif.size());
                        for (unsigned char ch : motif) {
                            motif_lower.push_back(static_cast<char>(std::tolower(ch)));
                        }
                        const auto [pw, ph] = painting_size_blocks(motif_lower);
                        const std::string front_tex = pick_tex({
                            "minecraft:painting/" + motif_lower,
                            "minecraft:painting/kebab",
                            "minecraft:block/oak_planks",
                        });
                        const std::string back_tex = pick_tex({
                            "minecraft:painting/back",
                            "minecraft:block/oak_planks",
                        });

                        const int face_code = (ent.facing >= 2 && ent.facing <= 5) ? ent.facing : 3;
                        const assets::Direction front_dir =
                            (face_code == 2) ? assets::Direction::North :
                            (face_code == 3) ? assets::Direction::South :
                            (face_code == 4) ? assets::Direction::West :
                                               assets::Direction::East;
                        const float half_w = static_cast<float>(pw) * 0.5f;
                        const float half_h = static_cast<float>(ph) * 0.5f;
                        constexpr float kHalfT = 0.03125f;
                        constexpr float kWallBias = 0.004f;
                        const auto foff = direction_offset(front_dir);

                        Vec3 lo{}, hi{};
                        if (front_dir == assets::Direction::North || front_dir == assets::Direction::South) {
                            lo = {c_rel[0] - half_w, c_rel[1] - half_h, c_rel[2] - kHalfT + foff.dz * kWallBias};
                            hi = {c_rel[0] + half_w, c_rel[1] + half_h, c_rel[2] + kHalfT + foff.dz * kWallBias};
                        } else {
                            lo = {c_rel[0] - kHalfT + foff.dx * kWallBias, c_rel[1] - half_h, c_rel[2] - half_w};
                            hi = {c_rel[0] + kHalfT + foff.dx * kWallBias, c_rel[1] + half_h, c_rel[2] + half_w};
                        }
                        const std::array<Vec2, 4> uvs = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                        for (int di = 0; di < 6; ++di) {
                            const auto dir = static_cast<assets::Direction>(di);
                            const auto corners = build_face_corners(lo, hi, dir);
                            const auto off = direction_offset(dir);
                            const Vec3 n{static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                            const std::string& t = (dir == front_dir) ? front_tex : back_tex;
                            collector.emit_quad(t, assets::AlphaClass::Opaque, corners, n, uvs, {255, 255, 255, 255});
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && (eid == "minecraft:item_frame" || eid == "minecraft:glow_item_frame")) {
                        // Exact vanilla Mojang template_item_frame.json / template_item_frame_map.json:
                        // 4 protruding 1px 3D birch wood rails + 0.5px recessed leather/glow backing [3..13]
                        // + 3D extruded 1px-thick voxel item OR real 3D block model rotated by ItemRotation*45deg!
                        const bool is_glow = (eid == "minecraft:glow_item_frame");
                        const bool is_map = (ent.item_id == "minecraft:filled_map");
                        const int fc = (ent.facing >= 0 && ent.facing <= 5) ? ent.facing : 3;
                        Vec3 fwd{}, right{}, up{};
                        switch (fc) {
                            case 0: fwd = {0.0f, -1.0f, 0.0f}; right = {1.0f, 0.0f, 0.0f};  up = {0.0f, 0.0f, 1.0f};  break; // Down
                            case 1: fwd = {0.0f, 1.0f, 0.0f};  right = {1.0f, 0.0f, 0.0f};  up = {0.0f, 0.0f, -1.0f}; break; // Up
                            case 2: fwd = {0.0f, 0.0f, -1.0f}; right = {-1.0f, 0.0f, 0.0f}; up = {0.0f, 1.0f, 0.0f};  break; // North
                            case 3: fwd = {0.0f, 0.0f, 1.0f};  right = {1.0f, 0.0f, 0.0f};  up = {0.0f, 1.0f, 0.0f};  break; // South
                            case 4: fwd = {-1.0f, 0.0f, 0.0f}; right = {0.0f, 0.0f, 1.0f};  up = {0.0f, 1.0f, 0.0f};  break; // West
                            default:fwd = {1.0f, 0.0f, 0.0f};  right = {0.0f, 0.0f, -1.0f}; up = {0.0f, 1.0f, 0.0f};  break; // East
                        }
                        // Anchor frame back flush against the supporting wall (+0.002 bias to prevent Z-fighting)
                        const Vec3 wall_center{
                            c_rel[0] - fwd[0] * (0.03125f - 0.002f),
                            c_rel[1] - fwd[1] * (0.03125f - 0.002f),
                            c_rel[2] - fwd[2] * (0.03125f - 0.002f),
                        };
                        auto frame_pt = [&](float u_px, float v_px, float d_px) noexcept -> Vec3 {
                            const float fu = u_px * kInv16;
                            const float fv = v_px * kInv16;
                            const float fd = d_px * kInv16;
                            return {
                                wall_center[0] + right[0] * fu + up[0] * fv + fwd[0] * fd,
                                wall_center[1] + right[1] * fu + up[1] * fv + fwd[1] * fd,
                                wall_center[2] + right[2] * fu + up[2] * fv + fwd[2] * fd,
                            };
                        };
                        // Emit an axis-aligned box in frame-local pixel space (u=right, v=up, d=outward from wall)
                        // with exact per-face UV16 rectangles matching Mojang's template_item_frame.json!
                        auto emit_frame_box = [&](float u0, float u1, float v0, float v1, float d0, float d1,
                                                  const std::string& tex,
                                                  const std::array<float, 4>& uv_front,
                                                  const std::array<float, 4>& uv_side_ud,
                                                  const std::array<float, 4>& uv_side_lr,
                                                  bool skip_back = false) {
                            auto emit_f = [&](const std::array<Vec3, 4>& pts, const std::array<float, 4>& uv16) {
                                Vec3 n = compute_quad_normal(pts[0], pts[1], pts[2]);
                                // In live Vulkan viewport, glow_item_frame gets bright upward shading normal
                                // (in Cycles export, always keep true outward geometric normal).
                                if (is_glow && !options.deduplicate_double_sided_faces) {
                                    n = {0.0f, 1.0f, 0.0f};
                                }
                                collector.emit_quad(tex, assets::AlphaClass::Opaque, pts, n, build_face_uvs(uv16, 0), {255, 255, 255, 255});
                            };
                            // Front (+d)
                            emit_f({frame_pt(u0, v1, d1), frame_pt(u0, v0, d1), frame_pt(u1, v0, d1), frame_pt(u1, v1, d1)}, uv_front);
                            // Back (-d)
                            if (!skip_back) {
                                emit_f({frame_pt(u1, v1, d0), frame_pt(u1, v0, d0), frame_pt(u0, v0, d0), frame_pt(u0, v1, d0)}, uv_front);
                            }
                            // Top (+v)
                            emit_f({frame_pt(u0, v1, d0), frame_pt(u0, v1, d1), frame_pt(u1, v1, d1), frame_pt(u1, v1, d0)}, uv_side_ud);
                            // Bottom (-v)
                            emit_f({frame_pt(u0, v0, d1), frame_pt(u0, v0, d0), frame_pt(u1, v0, d0), frame_pt(u1, v0, d1)}, uv_side_ud);
                            // Left (-u)
                            emit_f({frame_pt(u0, v1, d0), frame_pt(u0, v0, d0), frame_pt(u0, v0, d1), frame_pt(u0, v1, d1)}, uv_side_lr);
                            // Right (+u)
                            emit_f({frame_pt(u1, v1, d1), frame_pt(u1, v0, d1), frame_pt(u1, v0, d0), frame_pt(u1, v1, d0)}, uv_side_lr);
                        };

                        const std::string wood_tex = pick_tex({"minecraft:block/birch_planks", "minecraft:block/oak_planks"});
                        const std::string back_tex = is_glow
                            ? pick_tex({"minecraft:block/glow_item_frame", "minecraft:block/item_frame", "minecraft:block/birch_planks"})
                            : pick_tex({"minecraft:block/item_frame", "minecraft:block/birch_planks"});

                        if (!ent.invisible) {
                            const float outer_h = is_map ? 8.0f : 6.0f; // 16px map frame vs 12px standard frame
                            const float inner_h = outer_h - 1.0f;       // 14px vs 10px inner recess
                            const float b_uv0 = is_map ? 1.0f : 3.0f;
                            const float b_uv1 = is_map ? 15.0f : 13.0f;
                            // 1. Recessed leather / golden-glow backing (depth 0..0.5px, exact UV [3..13] without dark corners!)
                            emit_frame_box(-inner_h, inner_h, -inner_h, inner_h, 0.0f, 0.5f,
                                           back_tex, {b_uv0, b_uv0, b_uv1, b_uv1}, {b_uv0, b_uv0, b_uv1, b_uv0 + 0.5f},
                                           {b_uv0, b_uv0, b_uv0 + 0.5f, b_uv1}, false);
                            // 2. Four 3D protruding 1px birch wood border rails (depth 0..1px, exact template_item_frame.json!)
                            emit_frame_box(-outer_h, outer_h, -outer_h, -inner_h, 0.0f, 1.0f,
                                           wood_tex, {2.0f, 13.0f, 14.0f, 14.0f}, {2.0f, 15.0f, 14.0f, 16.0f}, {15.0f, 13.0f, 16.0f, 14.0f});
                            emit_frame_box(-outer_h, outer_h, inner_h, outer_h, 0.0f, 1.0f,
                                           wood_tex, {2.0f, 2.0f, 14.0f, 3.0f}, {2.0f, 0.0f, 14.0f, 1.0f}, {15.0f, 2.0f, 16.0f, 3.0f});
                            emit_frame_box(-outer_h, -inner_h, -inner_h, inner_h, 0.0f, 1.0f,
                                           wood_tex, {2.0f, 3.0f, 3.0f, 13.0f}, {2.0f, 0.0f, 3.0f, 1.0f}, {15.0f, 3.0f, 16.0f, 13.0f});
                            emit_frame_box(inner_h, outer_h, -inner_h, inner_h, 0.0f, 1.0f,
                                           wood_tex, {13.0f, 3.0f, 14.0f, 13.0f}, {13.0f, 0.0f, 14.0f, 1.0f}, {0.0f, 3.0f, 1.0f, 13.0f});
                        }

                        // 3. Displayed Item inside the frame (3D extruded voxel sprite OR real 3D block model!)
                        if (!ent.item_id.empty()) {
                            std::string item_short = ent.item_id;
                            std::string item_ns = "minecraft";
                            if (const auto colon = item_short.find(':'); colon != std::string::npos) {
                                item_ns = item_short.substr(0, colon);
                                item_short = item_short.substr(colon + 1);
                            }
                            const float irot_rad = -static_cast<float>(ent.item_rotation & 7) * (kPi * 0.25f);
                            const float cr = std::cos(irot_rad);
                            const float sr = std::sin(irot_rad);
                            auto frame_pt_rot = [&](float u_px, float v_px, float d_px) noexcept -> Vec3 {
                                const float ru = u_px * cr - v_px * sr;
                                const float rv = u_px * sr + v_px * cr;
                                return frame_pt(ru, rv, d_px);
                            };

                            const std::string item_sprite_tex = item_ns + ":item/" + item_short;
                            auto loaded_sprite = textures.load_texture(item_sprite_tex);
                            bool rendered_item = false;

                            // Case A: 2D Item Sprite -> Authentic 3D extruded 1-pixel-thick voxel item (ItemModelGenerator)!
                            if (loaded_sprite && loaded_sprite.value() != nullptr) {
                                const auto& tex_img = *loaded_sprite.value();
                                const int tw = tex_img.frame_width;
                                const int th = tex_img.frame_height;
                                const auto& rgba = tex_img.rgba_first_frame;
                                constexpr float kHalfW = 4.0f; // 8px wide inside 10px frame recess (exact 0.5x scale!)
                                constexpr float kD0 = 0.62f;   // 0.12px in front of recessed 0.5px backing
                                constexpr float kD1 = 1.12f;   // 0.5px thick (exact 1/16 voxel depth of 8px item!)
                                auto emit_iq = [&](const std::array<Vec3, 4>& pts, const std::array<Vec2, 4>& uvs,
                                                   assets::AlphaClass alpha_cls) {
                                    Vec3 n = compute_quad_normal(pts[0], pts[1], pts[2]);
                                    if (is_glow && !options.deduplicate_double_sided_faces) {
                                        n = {0.0f, 1.0f, 0.0f};
                                    }
                                    collector.emit_quad(item_sprite_tex, alpha_cls, pts, n, uvs, {255, 255, 255, 255});
                                };
                                // Front face (+d)
                                emit_iq({frame_pt_rot(-kHalfW, kHalfW, kD1), frame_pt_rot(-kHalfW, -kHalfW, kD1),
                                         frame_pt_rot(kHalfW, -kHalfW, kD1), frame_pt_rot(kHalfW, kHalfW, kD1)},
                                        {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}},
                                        assets::AlphaClass::Cutout);
                                // Back face (-d, mirrored U so opaque pixels match silhouette)
                                emit_iq({frame_pt_rot(kHalfW, kHalfW, kD0), frame_pt_rot(kHalfW, -kHalfW, kD0),
                                         frame_pt_rot(-kHalfW, -kHalfW, kD0), frame_pt_rot(-kHalfW, kHalfW, kD0)},
                                        {{{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}}},
                                        assets::AlphaClass::Cutout);

                                // Perimeter 3D pixel extrusion edges (for <=64px textures so high-res packs stay fast)
                                if (tw > 0 && th > 0 && tw <= 64 && th <= 64 &&
                                    rgba.size() >= static_cast<std::size_t>(tw) * static_cast<std::size_t>(th) * 4U) {
                                    auto is_opaque_px = [&](int px, int py) noexcept -> bool {
                                        if (px < 0 || px >= tw || py < 0 || py >= th) return false;
                                        const std::size_t idx = (static_cast<std::size_t>(py) * static_cast<std::size_t>(tw) +
                                                                 static_cast<std::size_t>(px)) * 4U;
                                        return rgba[idx + 3U] >= 128U;
                                    };
                                    const float px_w = (2.0f * kHalfW) / static_cast<float>(tw);
                                    const float px_h = (2.0f * kHalfW) / static_cast<float>(th);
                                    const float inv_w = 1.0f / static_cast<float>(tw);
                                    const float inv_h = 1.0f / static_cast<float>(th);
                                    for (int py = 0; py < th; ++py) {
                                        for (int px = 0; px < tw; ++px) {
                                            if (!is_opaque_px(px, py)) continue;
                                            const float pu0 = -kHalfW + static_cast<float>(px) * px_w;
                                            const float pu1 = pu0 + px_w;
                                            const float pv1 = kHalfW - static_cast<float>(py) * px_h;
                                            const float pv0 = pv1 - px_h;
                                            const float uc = (static_cast<float>(px) + 0.5f) * inv_w;
                                            const float vc = (static_cast<float>(py) + 0.5f) * inv_h;
                                            const std::array<Vec2, 4> pt_uv = {{{uc, vc}, {uc, vc}, {uc, vc}, {uc, vc}}};
                                            if (!is_opaque_px(px - 1, py)) { // Left (-u)
                                                emit_iq({frame_pt_rot(pu0, pv1, kD0), frame_pt_rot(pu0, pv0, kD0),
                                                         frame_pt_rot(pu0, pv0, kD1), frame_pt_rot(pu0, pv1, kD1)},
                                                        pt_uv, assets::AlphaClass::Opaque);
                                            }
                                            if (!is_opaque_px(px + 1, py)) { // Right (+u)
                                                emit_iq({frame_pt_rot(pu1, pv1, kD1), frame_pt_rot(pu1, pv0, kD1),
                                                         frame_pt_rot(pu1, pv0, kD0), frame_pt_rot(pu1, pv1, kD0)},
                                                        pt_uv, assets::AlphaClass::Opaque);
                                            }
                                            if (!is_opaque_px(px, py - 1)) { // Top (+v)
                                                emit_iq({frame_pt_rot(pu0, pv1, kD0), frame_pt_rot(pu0, pv1, kD1),
                                                         frame_pt_rot(pu1, pv1, kD1), frame_pt_rot(pu1, pv1, kD0)},
                                                        pt_uv, assets::AlphaClass::Opaque);
                                            }
                                            if (!is_opaque_px(px, py + 1)) { // Bottom (-v)
                                                emit_iq({frame_pt_rot(pu0, pv0, kD1), frame_pt_rot(pu0, pv0, kD0),
                                                         frame_pt_rot(pu1, pv0, kD0), frame_pt_rot(pu1, pv0, kD1)},
                                                        pt_uv, assets::AlphaClass::Opaque);
                                            }
                                        }
                                    }
                                }
                                rendered_item = true;
                            }

                            // Case B: 3D Block Item (e.g. diamond_block, oak_stairs, lantern) -> Real 3D Block Model!
                            if (!rendered_item) {
                                rendered_item = emit_embedded_block_model(
                                    ent.item_id, {},
                                    [&](Vec3 bp) noexcept -> Vec3 {
                                        // Map block [0..1]^3 -> 7px wide x 7px tall x 3.5px deep inside frame
                                        const float u_px = (bp[0] - 0.5f) * 7.0f;
                                        const float v_px = (bp[1] - 0.5f) * 7.0f;
                                        const float d_px = 0.62f + bp[2] * 3.5f;
                                        return frame_pt_rot(u_px, v_px, d_px);
                                    });
                            }
                            // Case C: fallback block texture sprite if model missing
                            if (!rendered_item) {
                                const std::string btex = pick_tex({item_ns + ":block/" + item_short});
                                if (btex != "mmep:solid_fallback") {
                                    constexpr float kHalfW = 3.5f;
                                    const std::array<Vec3, 4> pts{
                                        frame_pt_rot(-kHalfW, kHalfW, 1.0f), frame_pt_rot(-kHalfW, -kHalfW, 1.0f),
                                        frame_pt_rot(kHalfW, -kHalfW, 1.0f), frame_pt_rot(kHalfW, kHalfW, 1.0f),
                                    };
                                    collector.emit_quad(btex, assets::AlphaClass::Cutout, pts,
                                                        compute_quad_normal(pts[0], pts[1], pts[2]),
                                                        {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}},
                                                        {255, 255, 255, 255});
                                }
                            }
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && (eid.ends_with("boat") || eid.ends_with("raft"))) {
                        // Exact vanilla Mojang BoatModel (128x64), ChestBoatModel (128x128), and Bamboo RaftModel!
                        const bool has_chest = (eid.find("chest_") != std::string_view::npos);
                        const bool is_raft = eid.ends_with("raft");
                        std::string wood = ent.variant;
                        if (wood.empty()) {
                            std::string_view sv = eid;
                            if (sv.starts_with("minecraft:")) sv.remove_prefix(10);
                            if (sv.ends_with("_chest_boat")) sv.remove_suffix(11);
                            else if (sv.ends_with("_chest_raft")) sv.remove_suffix(11);
                            else if (sv.ends_with("_boat")) sv.remove_suffix(5);
                            else if (sv.ends_with("_raft")) sv.remove_suffix(5);
                            if (sv != "boat" && sv != "chest_boat" && !sv.empty()) {
                                wood = std::string(sv);
                            } else {
                                wood = is_raft ? "bamboo" : "oak";
                            }
                        }
                        const std::string boat_tex = has_chest
                            ? pick_tex({"minecraft:entity/chest_boat/" + wood,
                                        "minecraft:entity/chest_boat/oak",
                                        "minecraft:entity/boat/" + wood,
                                        "minecraft:entity/boat/oak"})
                            : pick_tex({"minecraft:entity/boat/" + wood,
                                        "minecraft:entity/boat/oak"});
                        const bool has_chest_atlas = (boat_tex.find("entity/chest_boat/") != std::string::npos);
                        const float tex_w = 128.0f;
                        const float tex_h = has_chest_atlas ? 128.0f : 64.0f;
                        // Align BoatModel bow (+X) with Minecraft entity yaw (yaw=0 -> South +Z)
                        const float byaw = ent.yaw_deg + 90.0f;

                        const bool has_boat_atlas = (boat_tex != "mmep:solid_fallback");
                        const std::array<std::uint8_t, 4> boat_col = has_boat_atlas
                            ? std::array<std::uint8_t, 4>{255, 255, 255, 255}
                            : std::array<std::uint8_t, 4>{168, 126, 78, 255};
                        {
                            if (is_raft) {
                                // Authentic Bamboo RaftModel (bottom 28x20x4 + top 28x16x4 + 2 bamboo paddles)
                                emit_ent_part(c_rel, byaw, 1.0f, {-14.0f, -10.0f, -2.0f}, {14.0f, 10.0f, 2.0f},
                                              {0.0f, 0.0f, 0.0f}, {90.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 0.0f, 28.0f, 20.0f, 4.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-14.0f, -8.0f, -2.0f}, {14.0f, 8.0f, 2.0f},
                                              {0.0f, 0.0f, 0.0f}, {90.0f, 0.0f, 0.0f}, {0.0f, 6.0f, 0.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 0.0f, 28.0f, 16.0f, 4.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                // Bamboo paddles (UV (0, 24) & (40, 24), blades angled gently down toward water)
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.0f, -1.0f, -5.0f}, {1.0f, 1.0f, 13.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 145.0f, 0.0f}, {3.0f, 9.0f, -9.5f},
                                              boat_tex, tex_w, tex_h, 0.0f, 24.0f, 2.0f, 2.0f, 18.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.02f, -3.0f, 8.0f}, {-0.02f, 3.0f, 15.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 145.0f, 0.0f}, {3.0f, 9.0f, -9.5f},
                                              boat_tex, tex_w, tex_h, 0.0f, 24.0f, 1.0f, 6.0f, 7.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.0f, -1.0f, -5.0f}, {1.0f, 1.0f, 13.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 35.0f, 0.0f}, {3.0f, 9.0f, 9.5f},
                                              boat_tex, tex_w, tex_h, 40.0f, 24.0f, 2.0f, 2.0f, 18.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {0.02f, -3.0f, 8.0f}, {1.02f, 3.0f, 15.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 35.0f, 0.0f}, {3.0f, 9.0f, 9.5f},
                                              boat_tex, tex_w, tex_h, 40.0f, 24.0f, 1.0f, 6.0f, 7.0f,
                                              false, false, 0U, 0.0f, boat_col);
                            } else {
                                // Authentic Wooden BoatModel (bottom + stern + bow + left/right walls + 2 carved oars)
                                // Zero-overlap wall seams: bottom X=[-14..+14],Z=[-8..+8],Y=[0..3];
                                // left/right X=[-14..+14],Z=[±8..±10],Y=[2..8]; stern/bow X=[±14..±16],Z=[-8..+8],Y=[2..8].
                                emit_ent_part(c_rel, byaw, 1.0f, {-14.0f, -8.0f, -1.5f}, {14.0f, 8.0f, 1.5f},
                                              {0.0f, 0.0f, 0.0f}, {90.0f, 0.0f, 0.0f}, {0.0f, 1.5f, 0.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 0.0f, 28.0f, 16.0f, 3.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 6.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-15.0f, 2.0f, 0.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 19.0f, 18.0f, 6.0f, 2.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 6.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, -90.0f, 0.0f}, {15.0f, 2.0f, 0.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 27.0f, 16.0f, 6.0f, 2.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-14.0f, 0.0f, -1.0f}, {14.0f, 6.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 180.0f, 0.0f}, {0.0f, 2.0f, 9.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 35.0f, 28.0f, 6.0f, 2.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-14.0f, 0.0f, -1.0f}, {14.0f, 6.0f, 1.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 2.0f, -9.0f},
                                              boat_tex, tex_w, tex_h, 0.0f, 43.0f, 28.0f, 6.0f, 2.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                // Left & Right Carved Oars (UV (62, 0) & (62, 20), shaft 2x2x18 + blade 1x6x7 angled down)
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.0f, -1.0f, -5.0f}, {1.0f, 1.0f, 13.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 145.0f, 0.0f}, {3.0f, 9.0f, -9.0f},
                                              boat_tex, tex_w, tex_h, 62.0f, 0.0f, 2.0f, 2.0f, 18.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.02f, -3.0f, 8.0f}, {-0.02f, 3.0f, 15.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 145.0f, 0.0f}, {3.0f, 9.0f, -9.0f},
                                              boat_tex, tex_w, tex_h, 62.0f, 0.0f, 1.0f, 6.0f, 7.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {-1.0f, -1.0f, -5.0f}, {1.0f, 1.0f, 13.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 35.0f, 0.0f}, {3.0f, 9.0f, 9.0f},
                                              boat_tex, tex_w, tex_h, 62.0f, 20.0f, 2.0f, 2.0f, 18.0f,
                                              false, false, 0U, 0.0f, boat_col);
                                emit_ent_part(c_rel, byaw, 1.0f, {0.02f, -3.0f, 8.0f}, {1.02f, 3.0f, 15.0f},
                                              {0.0f, 0.0f, 0.0f}, {26.0f, 35.0f, 0.0f}, {3.0f, 9.0f, 9.0f},
                                              boat_tex, tex_w, tex_h, 62.0f, 20.0f, 1.0f, 6.0f, 7.0f,
                                              false, false, 0U, 0.0f, boat_col);
                            }
                            if (has_chest) {
                                const float chest_y = is_raft ? 8.0f : 3.0f;
                                constexpr unsigned kSkipUp   = (1U << static_cast<unsigned>(assets::Direction::Up));
                                constexpr unsigned kSkipDown = (1U << static_cast<unsigned>(assets::Direction::Down));
                                if (has_chest_atlas) {
                                    // Authentic 12x12x12 Chest built directly into entity/chest_boat/<wood>.png (128x128)!
                                    emit_ent_part(c_rel, byaw, 1.0f, {-6.0f, 0.0f, -6.0f}, {6.0f, 8.0f, 6.0f},
                                                  {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-6.0f, chest_y, 0.0f},
                                                  boat_tex, tex_w, tex_h, 0.0f, 76.0f, 12.0f, 8.0f, 12.0f, false, false, kSkipUp);
                                    emit_ent_part(c_rel, byaw, 1.0f, {-6.0f, 8.0f, -6.0f}, {6.0f, 12.0f, 6.0f},
                                                  {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-6.0f, chest_y, 0.0f},
                                                  boat_tex, tex_w, tex_h, 0.0f, 59.0f, 12.0f, 4.0f, 12.0f, false, false, kSkipDown);
                                    emit_ent_part(c_rel, byaw, 1.0f, {-1.0f, 6.0f, -7.0f}, {1.0f, 10.0f, -6.0f},
                                                  {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-6.0f, chest_y, 0.0f},
                                                  boat_tex, tex_w, tex_h, 0.0f, 59.0f, 2.0f, 4.0f, 1.0f, false, false, 0U);
                                } else {
                                    const std::string ctex = pick_tex({"minecraft:entity/chest/normal"});
                                    if (ctex != "mmep:solid_fallback") {
                                        emit_ent_part(c_rel, byaw, 0.85f, {-7.0f, 0.0f, -7.0f}, {7.0f, 9.0f, 7.0f},
                                                      {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-7.0f, chest_y / 0.85f, 0.0f},
                                                      ctex, 64.0f, 64.0f, 0.0f, 19.0f, 14.0f, 10.0f, 14.0f, true, true, kSkipUp, 1.0f);
                                        emit_ent_part(c_rel, byaw, 0.85f, {-7.0f, 9.0f, -7.0f}, {7.0f, 14.0f, 7.0f},
                                                      {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-7.0f, chest_y / 0.85f, 0.0f},
                                                      ctex, 64.0f, 64.0f, 0.0f, 0.0f, 14.0f, 5.0f, 14.0f, true, true, kSkipDown, 0.0f);
                                        emit_ent_part(c_rel, byaw, 0.85f, {-1.0f, 7.0f, -8.0f}, {1.0f, 11.0f, -7.0f},
                                                      {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {-7.0f, chest_y / 0.85f, 0.0f},
                                                      ctex, 64.0f, 64.0f, 0.0f, 0.0f, 2.0f, 4.0f, 1.0f, true, true, 0U, 0.0f);
                                    }
                                }
                            }
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && eid == "minecraft:armor_stand") {
                        // Exact vanilla Mojang ArmorStandModel using 64x64 entity/armorstand/armorstand.png (or wood.png)!
                        const std::string as_tex = pick_tex({
                            "minecraft:entity/armorstand/armorstand",
                            "minecraft:entity/armorstand/wood",
                            "minecraft:block/oak_planks",
                        });
                        const float ayaw = ent.yaw_deg + 180.0f; // Local -Z front -> yaw=0 faces South (+Z)
                        const float ascale = ent.is_small ? 0.5f : 1.0f;
                        {
                            if (!ent.no_base_plate) {
                                emit_ent_part(c_rel, ayaw, ascale, {-6.0f, 0.0f, -6.0f}, {6.0f, 1.0f, 6.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                              as_tex, 64.0f, 64.0f, 0.0f, 32.0f, 12.0f, 1.0f, 12.0f);
                            }
                            // Right leg (+X), Left leg (-X)
                            emit_ent_part(c_rel, ayaw, ascale, {0.9f, 1.0f, -1.0f}, {2.9f, 12.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 8.0f, 0.0f, 2.0f, 11.0f, 2.0f);
                            emit_ent_part(c_rel, ayaw, ascale, {-2.9f, 1.0f, -1.0f}, {-0.9f, 12.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 40.0f, 16.0f, 2.0f, 11.0f, 2.0f);
                            // Waist crossbar (8x2x2)
                            emit_ent_part(c_rel, ayaw, ascale, {-4.0f, 12.0f, -1.0f}, {4.0f, 14.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 0.0f, 48.0f, 8.0f, 2.0f, 2.0f);
                            // Right & Left torso rods (2x7x2)
                            emit_ent_part(c_rel, ayaw, ascale, {1.0f, 14.0f, -1.0f}, {3.0f, 21.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 16.0f, 0.0f, 2.0f, 7.0f, 2.0f);
                            emit_ent_part(c_rel, ayaw, ascale, {-3.0f, 14.0f, -1.0f}, {-1.0f, 21.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 48.0f, 16.0f, 2.0f, 7.0f, 2.0f);
                            // Shoulder beam (Mojang ArmorStandModel: 12x3x3 at UV (0, 26))
                            emit_ent_part(c_rel, ayaw, ascale, {-6.0f, 20.5f, -1.5f}, {6.0f, 23.5f, 1.5f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 0.0f, 26.0f, 12.0f, 3.0f, 3.0f);
                            // Head peg (2x7x2)
                            emit_ent_part(c_rel, ayaw, ascale, {-1.0f, 23.5f, -1.0f}, {1.0f, 30.5f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                          as_tex, 64.0f, 64.0f, 0.0f, 0.0f, 2.0f, 7.0f, 2.0f);
                            if (ent.show_arms) {
                                emit_ent_part(c_rel, ayaw, ascale, {6.05f, 11.0f, -1.0f}, {8.05f, 23.0f, 1.0f},
                                              {7.05f, 23.0f, 0.0f}, {-8.0f, 0.0f, 8.0f}, {0.0f, 0.0f, 0.0f},
                                              as_tex, 64.0f, 64.0f, 24.0f, 0.0f, 2.0f, 12.0f, 2.0f);
                                emit_ent_part(c_rel, ayaw, ascale, {-8.05f, 11.0f, -1.0f}, {-6.05f, 23.0f, 1.0f},
                                              {-7.05f, 23.0f, 0.0f}, {-12.0f, 0.0f, -8.0f}, {0.0f, 0.0f, 0.0f},
                                              as_tex, 64.0f, 64.0f, 32.0f, 16.0f, 2.0f, 12.0f, 2.0f);
                            }
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && eid.find("minecart") != std::string_view::npos) {
                        // Exact vanilla Mojang MinecartModel using 64x32 entity/minecart/minecart.png (or entity/minecart.png)!
                        // Lift cart by +0.005f so undercarriage sits cleanly above flat rail (y=0.0625) without coplanar Z-fighting.
                        const Vec3 mc_pos{c_rel[0], c_rel[1] + 0.005f, c_rel[2]};
                        const std::string mc_tex = pick_tex({
                            "minecraft:entity/minecart/minecart",
                            "minecraft:entity/minecart",
                            "minecraft:block/anvil",
                        });
                        const float myaw = ent.yaw_deg;
                        {
                            // Bottom floor + ribbed dark undercarriage (20x16x2 rotated -90deg around X -> horizontal Y=[0..2])
                            emit_ent_part(mc_pos, myaw, 1.0f, {-10.0f, -8.0f, -1.0f}, {10.0f, 8.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {-90.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                          mc_tex, 64.0f, 32.0f, 0.0f, 10.0f, 20.0f, 16.0f, 2.0f);
                            // 4 Iron Cart Walls (16x8x2 each, bright steel rim + shaded exterior, UV (0, 0), zero corner overlap!)
                            emit_ent_part(mc_pos, myaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 8.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 90.0f, 0.0f}, {9.0f, 2.0f, 0.0f},
                                          mc_tex, 64.0f, 32.0f, 0.0f, 0.0f, 16.0f, 8.0f, 2.0f);
                            emit_ent_part(mc_pos, myaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 8.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, -90.0f, 0.0f}, {-9.0f, 2.0f, 0.0f},
                                          mc_tex, 64.0f, 32.0f, 0.0f, 0.0f, 16.0f, 8.0f, 2.0f);
                            emit_ent_part(mc_pos, myaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 8.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 2.0f, -7.0f},
                                          mc_tex, 64.0f, 32.0f, 0.0f, 0.0f, 16.0f, 8.0f, 2.0f);
                            emit_ent_part(mc_pos, myaw, 1.0f, {-8.0f, 0.0f, -1.0f}, {8.0f, 8.0f, 1.0f},
                                          {0.0f, 0.0f, 0.0f}, {0.0f, 180.0f, 0.0f}, {0.0f, 2.0f, 7.0f},
                                          mc_tex, 64.0f, 32.0f, 0.0f, 0.0f, 16.0f, 8.0f, 2.0f);
                        }

                        // Authentic 0.75x Scaled Minecart Cargo (real chest atlas, real TNT/Furnace/Hopper block models!)
                        const float myaw_rad = myaw * (kPi / 180.0f);
                        const float mcy = std::cos(myaw_rad);
                        const float msy = std::sin(myaw_rad);
                        auto cart_block_pt = [&](Vec3 bp) noexcept -> Vec3 {
                            const float lx = (bp[0] - 0.5f) * 0.75f;
                            const float ly = 0.15625f + bp[1] * 0.75f; // sits cleanly at y=2.5px above cart floor
                            const float lz = (bp[2] - 0.5f) * 0.75f;
                            return {
                                c_rel[0] + lx * mcy - lz * msy,
                                c_rel[1] + ly,
                                c_rel[2] + lx * msy + lz * mcy,
                            };
                        };

                        if (eid == "minecraft:chest_minecart") {
                            const std::string ctex = pick_tex({"minecraft:entity/chest/normal"});
                            if (ctex != "mmep:solid_fallback") {
                                constexpr unsigned kSkipUp   = (1U << static_cast<unsigned>(assets::Direction::Up));
                                constexpr unsigned kSkipDown = (1U << static_cast<unsigned>(assets::Direction::Down));
                                emit_ent_part(c_rel, myaw, 0.75f, {-7.0f, 0.0f, -7.0f}, {7.0f, 9.0f, 7.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 3.2f, 0.0f},
                                              ctex, 64.0f, 64.0f, 0.0f, 19.0f, 14.0f, 10.0f, 14.0f, true, true, kSkipUp, 1.0f);
                                emit_ent_part(c_rel, myaw, 0.75f, {-7.0f, 9.0f, -7.0f}, {7.0f, 14.0f, 7.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 3.2f, 0.0f},
                                              ctex, 64.0f, 64.0f, 0.0f, 0.0f, 14.0f, 5.0f, 14.0f, true, true, kSkipDown, 0.0f);
                                emit_ent_part(c_rel, myaw, 0.75f, {-1.0f, 7.0f, -8.0f}, {1.0f, 11.0f, -7.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 3.2f, 0.0f},
                                              ctex, 64.0f, 64.0f, 0.0f, 0.0f, 2.0f, 4.0f, 1.0f, true, true, 0U, 0.0f);
                            }
                        } else if (eid == "minecraft:tnt_minecart") {
                            emit_embedded_block_model("minecraft:tnt", {}, cart_block_pt);
                        } else if (eid == "minecraft:furnace_minecart") {
                            emit_embedded_block_model("minecraft:furnace", {{"facing", "north"}, {"lit", "false"}}, cart_block_pt);
                        } else if (eid == "minecraft:hopper_minecart") {
                            emit_embedded_block_model("minecraft:hopper", {{"facing", "down"}}, cart_block_pt);
                        } else if (eid == "minecraft:command_block_minecart") {
                            emit_embedded_block_model("minecraft:command_block", {}, cart_block_pt);
                        } else if (eid == "minecraft:spawner_minecart") {
                            emit_embedded_block_model("minecraft:spawner", {}, cart_block_pt);
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && eid == "minecraft:end_crystal") {
                        // Authentic vanilla Mojang EndCrystalModel (64x32 UV space mapped onto 128x64 end_crystal.png):
                        // optional 12x4x12 bedrock base (@2x -> 24x8x24px) + glowing 8x8x8 magenta core
                        // + two nested tilted 8x8x8 translucent glass frames!
                        const std::string ec_tex = pick_tex({
                            "minecraft:entity/end_crystal/end_crystal",
                        });
                        const bool has_ec = (ec_tex != "mmep:solid_fallback");
                        const float crystal_y_px = ent.show_bottom ? 12.5f : 8.5f; // pre-2x model px
                        if (has_ec) {
                            if (ent.show_bottom) {
                                emit_ent_part(c_rel, 0.0f, 2.0f,
                                              {-6.0f, 0.0f, -6.0f}, {6.0f, 4.0f, 6.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                              ec_tex, 64.0f, 32.0f, 0.0f, 16.0f, 12.0f, 4.0f, 12.0f,
                                              false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Opaque);
                            }
                            // 1. Glowing inner magenta core cube (Opaque first so glass frames blend cleanly on top)
                            const float core_s = 2.0f * 0.765625f;
                            emit_ent_part(c_rel, 0.0f, core_s,
                                          {-4.0f, -4.0f, -4.0f}, {4.0f, 4.0f, 4.0f},
                                          {0.0f, 0.0f, 0.0f}, {35.0f, 45.0f, 25.0f}, {0.0f, crystal_y_px * (2.0f / core_s), 0.0f},
                                          ec_tex, 64.0f, 32.0f, 32.0f, 0.0f, 8.0f, 8.0f, 8.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Opaque);
                            // 2. Inner translucent glass frame cube
                            const float inner_s = 2.0f * 0.875f;
                            emit_ent_part(c_rel, 0.0f, inner_s,
                                          {-4.0f, -4.0f, -4.0f}, {4.0f, 4.0f, 4.0f},
                                          {0.0f, 0.0f, 0.0f}, {-28.0f, 22.0f, 42.0f}, {0.0f, crystal_y_px * (2.0f / inner_s), 0.0f},
                                          ec_tex, 64.0f, 32.0f, 0.0f, 0.0f, 8.0f, 8.0f, 8.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Translucent);
                            // 3. Outer translucent glass frame cube
                            emit_ent_part(c_rel, 0.0f, 2.0f,
                                          {-4.0f, -4.0f, -4.0f}, {4.0f, 4.0f, 4.0f},
                                          {0.0f, 0.0f, 0.0f}, {45.0f, 45.0f, 35.0f}, {0.0f, crystal_y_px, 0.0f},
                                          ec_tex, 64.0f, 32.0f, 0.0f, 0.0f, 8.0f, 8.0f, 8.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Translucent);
                        } else {
                            if (ent.show_bottom) {
                                emit_ent_part(c_rel, 0.0f, 1.0f,
                                              {-12.0f, 0.0f, -12.0f}, {12.0f, 8.0f, 12.0f},
                                              {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                              "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                              false, false, 0U, 0.0f, {74, 72, 82, 255}, assets::AlphaClass::Opaque);
                            }
                            emit_ent_part(c_rel, 0.0f, 1.0f,
                                          {-6.0f, -6.0f, -6.0f}, {6.0f, 6.0f, 6.0f},
                                          {0.0f, 0.0f, 0.0f}, {35.0f, 45.0f, 25.0f}, {0.0f, crystal_y_px * 2.0f, 0.0f},
                                          "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                          false, false, 0U, 0.0f, {226, 74, 218, 255}, assets::AlphaClass::Opaque);
                        }
                        ++result.stats.entities_emitted;
                    } else if (options.include_entities && eid == "minecraft:shulker") {
                        // Authentic vanilla Mojang ShulkerModel (64x64 entity/shulker/shulker[_<color>].png):
                        // base (16x8x16 @ 0,28), lid (16x12x16 @ 0,0), inner head (6x6x6 @ 0,52),
                        // oriented to AttachFace (0=Down..5=East) around center of the 1x1x1 block.
                        std::string sh_tex;
                        if (ent.color >= 0 && ent.color <= 15) {
                            sh_tex = pick_tex({
                                "minecraft:entity/shulker/shulker_" + std::string(dye_id_to_color_name(ent.color)),
                                "minecraft:entity/shulker/shulker",
                            });
                        } else {
                            sh_tex = pick_tex({"minecraft:entity/shulker/shulker"});
                        }
                        Vec3 attach_rot{0.0f, 0.0f, 0.0f};
                        switch (ent.attach_face) {
                            case 1: attach_rot = {180.0f, 0.0f, 0.0f}; break; // Ceiling (Up)
                            case 2: attach_rot = {90.0f, 0.0f, 0.0f};  break; // North wall (-Z) -> opens +Z
                            case 3: attach_rot = {-90.0f, 0.0f, 0.0f}; break; // South wall (+Z) -> opens -Z
                            case 4: attach_rot = {0.0f, 0.0f, -90.0f}; break; // West wall (-X) -> opens +X
                            case 5: attach_rot = {0.0f, 0.0f, 90.0f};  break; // East wall (+X) -> opens -X
                            default: break;
                        }
                        if (sh_tex != "mmep:solid_fallback") {
                            const Vec3 pivot{0.0f, 8.0f, 0.0f};
                            // Base lower shell (16x8x16 at UV 0,28; Cutout for clean interlocking top teeth)
                            emit_ent_part(c_rel, 0.0f, 1.0f,
                                          {-8.0f, 0.0f, -8.0f}, {8.0f, 8.0f, 8.0f},
                                          pivot, attach_rot, {0.0f, 0.0f, 0.0f},
                                          sh_tex, 64.0f, 64.0f, 0.0f, 28.0f, 16.0f, 8.0f, 16.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Cutout);
                            // Inner peeking head (6x6x6 at UV 0,52)
                            emit_ent_part(c_rel, 0.0f, 1.0f,
                                          {-3.0f, 5.0f, -3.0f}, {3.0f, 11.0f, 3.0f},
                                          pivot, attach_rot, {0.0f, 0.0f, 0.0f},
                                          sh_tex, 64.0f, 64.0f, 0.0f, 52.0f, 6.0f, 6.0f, 6.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Opaque);
                            // Upper lid shell (16x12x16 at UV 0,0; tiny 0.04px flare prevents Z-fighting on tooth band)
                            emit_ent_part(c_rel, 0.0f, 1.0f,
                                          {-8.04f, 4.02f, -8.04f}, {8.04f, 16.02f, 8.04f},
                                          pivot, attach_rot, {0.0f, 0.0f, 0.0f},
                                          sh_tex, 64.0f, 64.0f, 0.0f, 0.0f, 16.0f, 12.0f, 16.0f,
                                          false, false, 0U, 0.0f, {255, 255, 255, 255}, assets::AlphaClass::Cutout);
                        } else {
                            const auto scol = (ent.color >= 0 && ent.color <= 15)
                                ? dye_color_rgba(dye_id_to_color_name(ent.color))
                                : std::array<std::uint8_t, 4>{152, 108, 152, 255};
                            emit_ent_part(c_rel, 0.0f, 1.0f,
                                          {-8.0f, 0.0f, -8.0f}, {8.0f, 16.0f, 8.0f},
                                          {0.0f, 8.0f, 0.0f}, attach_rot, {0.0f, 0.0f, 0.0f},
                                          "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                          false, false, 0U, 0.0f, scol, assets::AlphaClass::Opaque);
                        }
                        ++result.stats.entities_emitted;
                    } else if ((eid == "minecraft:block_display" || eid == "minecraft:item_display") &&
                               options.include_display_entities && ent.has_display_data) {
                        // MC 1.19.4-26.4+ Display Entities (server datapack custom decorations/models!)
                        // Apply entity Rotation (yaw/pitch) * display_matrix (row-major 4x4), guarding degenerate/mirrored scales.
                        const auto& m = ent.display_matrix;
                        const bool all_m_finite = std::all_of(
                            m.begin(), m.begin() + 12, [](float v) noexcept { return std::isfinite(v); });
                        const float det3 =
                            m[0] * (m[5] * m[10] - m[6] * m[9]) -
                            m[1] * (m[4] * m[10] - m[6] * m[8]) +
                            m[2] * (m[4] * m[9]  - m[5] * m[8]);
                        if (all_m_finite && std::isfinite(det3) && std::fabs(det3) > 1e-7f) {
                            const bool flip_winding = (det3 < 0.0f);
                            const float safe_yaw = std::isfinite(ent.yaw_deg) ? ent.yaw_deg : 0.0f;
                            const float safe_pitch = std::isfinite(ent.pitch_deg) ? ent.pitch_deg : 0.0f;
                            const float yr = -safe_yaw * (kPi / 180.0f);
                            const float pr = safe_pitch * (kPi / 180.0f);
                            const float cy = std::cos(yr), sy = std::sin(yr);
                            const float cp = std::cos(pr), sp = std::sin(pr);
                            const bool is_item_disp = (eid == "minecraft:item_display");

                            auto xform_display_pt = [&](Vec3 p) noexcept -> Vec3 {
                                // item_display is centered at origin with an extra 180-deg Y flip in vanilla
                                float lx = is_item_disp ? -(p[0] - 0.5f) : p[0];
                                float ly = is_item_disp ?  (p[1] - 0.5f) : p[1];
                                float lz = is_item_disp ? -(p[2] - 0.5f) : p[2];
                                // Apply display transformation matrix (row-major)
                                const float mx = m[0] * lx + m[1] * ly + m[2] * lz + m[3];
                                const float my = m[4] * lx + m[5] * ly + m[6] * lz + m[7];
                                const float mz = m[8] * lx + m[9] * ly + m[10] * lz + m[11];
                                // Apply entity pitch (X) then yaw (Y)
                                const float py = my * cp - mz * sp;
                                const float pz = my * sp + mz * cp;
                                const float wx_r = mx * cy + pz * sy;
                                const float wz_r = -mx * sy + pz * cy;
                                return {c_rel[0] + wx_r, c_rel[1] + py, c_rel[2] + wz_r};
                            };

                            ScopedSeparatedGuard disp_guard{collector};
                            if (options.separate_display_entities) {
                                collector.begin_separated_named("MMEP_DisplayEntities", "DisplayEntities", {0.0f, 0.0f, 0.0f});
                            }

                            std::string target_block_id = is_item_disp ? ent.item_id : ent.display_block_state.id;
                            const std::map<std::string, std::string> empty_props;
                            const auto& target_props = is_item_disp ? empty_props : ent.display_block_state.properties;
                            if (!target_block_id.empty() && target_block_id != "minecraft:air") {
                                const auto app = models.resolve(target_block_id, target_props, 0);
                                const TintKind disp_tint = is_item_disp
                                    ? TintKind::None
                                    : assets::classify_block_tint(target_block_id);
                                const std::int32_t disp_wx = static_cast<std::int32_t>(std::floor(ent.x));
                                const std::int32_t disp_wy = static_cast<std::int32_t>(std::floor(ent.y));
                                const std::int32_t disp_wz = static_cast<std::int32_t>(std::floor(ent.z));
                                const std::uint8_t disp_block_emissive = is_item_disp
                                    ? std::uint8_t{0}
                                    : block_emissive_level(ent.display_block_state);
                                bool emitted_disp = false;
                                if (!app.is_missing_fallback && !app.parts.empty()) {
                                    for (const auto& part : app.parts) {
                                        if (!part.model) continue;
                                        for (const auto& elem : part.model->elements) {
                                            const Vec3 elo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
                                            const Vec3 ehi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};
                                            const float esx = std::fabs(ehi[0] - elo[0]);
                                            const float esy = std::fabs(ehi[1] - elo[1]);
                                            const float esz = std::fabs(ehi[2] - elo[2]);
                                            const std::uint8_t disp_emissive = std::max<std::uint8_t>(
                                                static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15)),
                                                disp_block_emissive);
                                            for (int di = 0; di < 6; ++di) {
                                                const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                                                if (!fopt.has_value() || fopt->texture.empty()) continue;
                                                const auto base_dir = static_cast<assets::Direction>(di);
                                                const bool degen =
                                                    ((base_dir == assets::Direction::Down || base_dir == assets::Direction::Up) && (esx < 1e-4f || esz < 1e-4f)) ||
                                                    ((base_dir == assets::Direction::North || base_dir == assets::Direction::South) && (esx < 1e-4f || esy < 1e-4f)) ||
                                                    ((base_dir == assets::Direction::West || base_dir == assets::Direction::East) && (esy < 1e-4f || esz < 1e-4f));
                                                if (degen) continue;
                                                auto corners = build_face_corners(elo, ehi, base_dir);
                                                bool finite_quad = true;
                                                for (auto& p : corners) {
                                                    if (elem.rotation.has_value()) {
                                                        p = rotate_point_element(p, *elem.rotation);
                                                    }
                                                    p = rotate_point_variant(p, part.rot_x, part.rot_y, part.rot_z);
                                                    p = xform_display_pt(p);
                                                    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
                                                        finite_quad = false;
                                                    }
                                                }
                                                if (!finite_quad) continue;
                                                auto uvs = build_face_uvs(fopt->uv, fopt->rotation);
                                                if (part.uvlock && (part.rot_x != 0 || part.rot_y != 0 || part.rot_z != 0)) {
                                                    apply_uvlock_to_face_uvs(uvs, base_dir, part.rot_x, part.rot_y, part.rot_z);
                                                }
                                                if (flip_winding) {
                                                    std::swap(corners[1], corners[3]);
                                                    std::swap(uvs[1], uvs[3]);
                                                }
                                                std::string disp_tex = fopt->texture;
                                                if (options.adapters != nullptr) {
                                                    if (auto alias_t = options.adapters->find_texture_alias(disp_tex)) {
                                                        disp_tex = std::string(*alias_t);
                                                    }
                                                }
                                                const auto col = (fopt->tintindex >= 0 && disp_tint != TintKind::None)
                                                    ? sample_blended_tint(disp_wx, disp_wy, disp_wz, disp_tint,
                                                                          &ent.display_block_state, fopt->tintindex)
                                                    : std::array<std::uint8_t, 4>{255, 255, 255, 255};
                                                const Vec3 n = compute_quad_normal(corners[0], corners[1], corners[2]);
                                                collector.emit_quad(disp_tex, std::nullopt, corners, n, uvs, col, disp_emissive);
                                                emitted_disp = true;
                                            }
                                        }
                                    }
                                }
                                if (!emitted_disp && is_item_disp) {
                                    // Try flat item texture quad (assets/<ns>/textures/item/<path>.png)
                                    std::string item_tex = target_block_id;
                                    if (const std::size_t colon = item_tex.find(':'); colon != std::string::npos) {
                                        item_tex = item_tex.substr(0, colon + 1) + "item/" + item_tex.substr(colon + 1);
                                    } else {
                                        item_tex = "minecraft:item/" + item_tex;
                                    }
                                    if (textures.load_texture(item_tex).ok()) {
                                        std::array<Vec3, 4> qf{{
                                            xform_display_pt({0.0f, 1.0f, 0.5f}),
                                            xform_display_pt({0.0f, 0.0f, 0.5f}),
                                            xform_display_pt({1.0f, 0.0f, 0.5f}),
                                            xform_display_pt({1.0f, 1.0f, 0.5f}),
                                        }};
                                        std::array<Vec2, 4> quv{{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
                                        if (flip_winding) { std::swap(qf[1], qf[3]); std::swap(quv[1], quv[3]); }
                                        const Vec3 nf = compute_quad_normal(qf[0], qf[1], qf[2]);
                                        collector.emit_quad(item_tex, assets::AlphaClass::Cutout, qf, nf, quv, {255, 255, 255, 255});
                                        if (!options.deduplicate_double_sided_faces) {
                                            std::array<Vec3, 4> qb{{qf[0], qf[3], qf[2], qf[1]}};
                                            std::array<Vec2, 4> quvb{{quv[0], quv[3], quv[2], quv[1]}};
                                            collector.emit_quad(item_tex, assets::AlphaClass::Cutout, qb, {-nf[0], -nf[1], -nf[2]}, quvb, {255, 255, 255, 255});
                                        }
                                        emitted_disp = true;
                                    }
                                }
                                if (emitted_disp) {
                                    ++result.stats.entities_emitted;
                                }
                            }
                        }
                    } else if (ent.is_living_mob && options.include_generic_mob_markers) {
                        // Compact, clean 3D stylized mob totem marker (zero triangle bloat, color-coded by mob role)
                        auto classify_mob_marker = [](std::string_view id) noexcept -> std::pair<std::array<std::uint8_t, 4>, float> {
                            if (id.starts_with("minecraft:")) id.remove_prefix(10);
                            if (id == "ender_dragon" || id == "wither" || id == "warden" || id == "elder_guardian") {
                                return {{214, 78, 224, 255}, 1.35f}; // Boss
                            }
                            if (id == "villager" || id == "wandering_trader" || id == "iron_golem" ||
                                id == "snow_golem" || id == "allay") {
                                return {{64, 198, 134, 255}, 0.95f}; // Friendly NPC / Golem
                            }
                            if (id == "cow" || id == "pig" || id == "sheep" || id == "chicken" ||
                                id == "horse" || id == "donkey" || id == "mule" || id == "camel" ||
                                id == "llama" || id == "trader_llama" || id == "wolf" || id == "cat" ||
                                id == "fox" || id == "rabbit" || id == "bee" || id == "axolotl" ||
                                id == "turtle" || id == "panda" || id == "frog" || id == "sniffer" ||
                                id == "armadillo" || id == "goat" || id == "mooshroom" || id == "parrot" ||
                                id == "squid" || id == "glow_squid" || id == "dolphin" || id == "cod" ||
                                id == "salmon" || id == "tropical_fish" || id == "pufferfish" ||
                                id == "strider" || id == "bat" || id == "ocelot" || id == "polar_bear" ||
                                id == "tadpole") {
                                return {{116, 206, 118, 255}, 0.72f}; // Passive animal
                            }
                            if (id == "zombie" || id == "skeleton" || id == "creeper" || id == "spider" ||
                                id == "cave_spider" || id == "enderman" || id == "blaze" || id == "ghast" ||
                                id == "wither_skeleton" || id == "piglin" || id == "piglin_brute" ||
                                id == "zombified_piglin" || id == "hoglin" || id == "zoglin" ||
                                id == "pillager" || id == "vindicator" || id == "evoker" || id == "ravager" ||
                                id == "vex" || id == "witch" || id == "slime" || id == "magma_cube" ||
                                id == "phantom" || id == "drowned" || id == "husk" || id == "stray" ||
                                id == "bogged" || id == "breeze" || id == "guardian" || id == "silverfish" ||
                                id == "endermite" || id == "creaking" || id == "zombie_villager" ||
                                id == "illusioner") {
                                return {{224, 88, 96, 255}, 0.90f}; // Hostile mob
                            }
                            return {{228, 178, 76, 255}, 0.85f}; // Neutral / Modded mob
                        };
                        const auto [mcol, mscale] = classify_mob_marker(eid);
                        const std::array<std::uint8_t, 4> body_col{
                            static_cast<std::uint8_t>(mcol[0] * 3 / 4),
                            static_cast<std::uint8_t>(mcol[1] * 3 / 4),
                            static_cast<std::uint8_t>(mcol[2] * 3 / 4),
                            255,
                        };
                        const float myaw = ent.yaw_deg + 180.0f;
                        // Compact body column + head + facing visor accent (36 tris total)
                        emit_ent_part(c_rel, myaw, mscale,
                                      {-3.2f, 0.0f, -2.2f}, {3.2f, 11.0f, 2.2f},
                                      {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                      "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                      false, false, 0U, 0.0f, body_col, assets::AlphaClass::Opaque);
                        emit_ent_part(c_rel, myaw, mscale,
                                      {-3.2f, 11.5f, -3.2f}, {3.2f, 17.9f, 3.2f},
                                      {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                      "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                      false, false, 0U, 0.0f, mcol, assets::AlphaClass::Opaque);
                        emit_ent_part(c_rel, myaw, mscale,
                                      {-2.4f, 14.0f, -3.55f}, {2.4f, 15.6f, -3.15f},
                                      {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f},
                                      "mmep:solid_fallback", 16.0f, 16.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f,
                                      false, false, 0U, 0.0f, {245, 248, 252, 255}, assets::AlphaClass::Opaque);
                        ++result.stats.entities_emitted;
                    }
                }
            }
        }
    }

    return result;
}

io::Result<MeshResult> mesh_snapshot_chunk_lod(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::ChunkPos chunk_pos,
    int cell_size,
    std::int32_t min_y,
    std::int32_t max_y,
    const MeshOptions& options) {
    if (snapshot.block_interner == nullptr || snapshot.biome_interner == nullptr) {
        return io::make_error("ChunkGridSnapshot missing block/biome interners");
    }

    const int step = (cell_size <= 2) ? 2 : 4;
    const int grid_n = 16 / step; // 8 or 4 cells per axis
    const std::int32_t y0 = std::min(min_y, max_y);
    const std::int32_t raw_y1 = std::max(min_y, max_y);
    const std::int32_t y1 = options.custom_y_cut_enabled
        ? std::min(raw_y1, options.custom_y_cut_max)
        : raw_y1;
    const std::int32_t scan_y_hi = (options.surface_skip_nether_ceiling && !options.custom_y_cut_enabled)
        ? std::min<std::int32_t>(y1, 126)
        : y1;

    MeshResult result;
    result.origin = world::BlockPos{chunk_pos.x * 16, 0, chunk_pos.z * 16};

    auto cit = snapshot.chunks.find(chunk_pos);
    if (cit == snapshot.chunks.end() || cit->second == nullptr) {
        return result;
    }

    const auto& block_interner = *snapshot.block_interner;
    const auto& biome_interner = *snapshot.biome_interner;

    struct StateColorInfo {
        std::array<std::uint8_t, 4> base_rgba{140, 140, 140, 255};
        TintKind tint_kind = TintKind::None;
        bool is_water = false;
    };
    std::unordered_map<world::RuntimeStateId, StateColorInfo> color_cache;

    auto resolve_state_color = [&](world::RuntimeStateId sid) -> const StateColorInfo& {
        if (auto it = color_cache.find(sid); it != color_cache.end()) {
            return it->second;
        }
        StateColorInfo info{};
        const auto& st = block_interner.get(sid);
        const FluidKind fl = detect_fluid_kind(st);
        if (fl == FluidKind::Water) {
            info.is_water = true;
            info.tint_kind = TintKind::Water;
            if (auto t = textures.load_texture("minecraft:block/water_still"); t && t.value()) {
                info.base_rgba = t.value()->average_rgba;
                info.base_rgba[3] = 255;
            } else {
                info.base_rgba = {76, 124, 198, 255};
            }
            return color_cache.emplace(sid, info).first->second;
        }
        if (fl == FluidKind::Lava) {
            if (auto t = textures.load_texture("minecraft:block/lava_still"); t && t.value()) {
                info.base_rgba = t.value()->average_rgba;
                info.base_rgba[3] = 255;
            } else {
                info.base_rgba = {224, 102, 32, 255};
            }
            return color_cache.emplace(sid, info).first->second;
        }

        const auto app = models.resolve(st.id, st.properties, 0);
        if (!app.is_missing_fallback && !app.parts.empty()) {
            std::string top_tex;
            int top_tint = -1;
            for (const auto& part : app.parts) {
                if (!part.model) continue;
                for (const auto& elem : part.model->elements) {
                    const auto& up_f = elem.faces[static_cast<std::size_t>(assets::Direction::Up)];
                    if (up_f.has_value() && !up_f->texture.empty()) {
                        top_tex = up_f->texture;
                        top_tint = up_f->tintindex;
                        break;
                    }
                    for (const auto& f : elem.faces) {
                        if (f.has_value() && !f->texture.empty()) {
                            top_tex = f->texture;
                            top_tint = f->tintindex;
                            break;
                        }
                    }
                    if (!top_tex.empty()) break;
                }
                if (top_tex.empty()) {
                    if (auto pit = part.model->textures.find("particle"); pit != part.model->textures.end()) {
                        top_tex = pit->second;
                    }
                }
                if (!top_tex.empty()) break;
            }
            if (!top_tex.empty()) {
                if (auto t = textures.load_texture(top_tex); t && t.value() && t.value()->average_rgba[3] > 0) {
                    info.base_rgba = t.value()->average_rgba;
                    info.base_rgba[3] = 255;
                    if (top_tint >= 0) {
                        info.tint_kind = assets::classify_block_tint(st.id);
                    }
                    return color_cache.emplace(sid, info).first->second;
                }
            }
        }

        bool use_bio = false;
        TintKind tk = TintKind::None;
        info.base_rgba = procedural_fallback_block_color(st, use_bio, tk);
        info.base_rgba[3] = 255;
        if (use_bio) {
            info.tint_kind = tk;
        }
        return color_cache.emplace(sid, info).first->second;
    };

    auto sample_top_column = [&](std::int32_t wx, std::int32_t wz, std::int32_t& out_y, world::RuntimeStateId& out_sid, world::BiomeId& out_bid) -> bool {
        const world::ChunkPos cp{world::block_to_chunk(wx), world::block_to_chunk(wz)};
        auto it = snapshot.chunks.find(cp);
        if (it == snapshot.chunks.end() || it->second == nullptr) {
            return false;
        }
        const world::ChunkData& ch = *it->second;
        const int lx = world::block_local_in_section(wx);
        const int lz = world::block_local_in_section(wz);
        bool passed_ceiling = !options.surface_skip_nether_ceiling;

        for (auto sit = ch.sections.rbegin(); sit != ch.sections.rend(); ++sit) {
            const auto& sec = sit->second;
            if (!sec || !sec->has_block_states()) {
                continue;
            }
            const std::int32_t base_y = static_cast<std::int32_t>(sit->first) * 16;
            if (base_y > scan_y_hi || base_y + 15 < y0) {
                continue;
            }
            if (sec->is_uniform_blocks()) {
                const auto only = sec->block_palette().empty() ? world::kAirStateId : sec->block_palette()[0];
                const auto& st = block_interner.get(only);
                const bool empty =
                    (only == world::kAirStateId) || st.is_air() ||
                    is_skipped_technical_block(st.id, options) ||
                    is_block_hidden_by_filter(st, options) ||
                    (!options.include_fluids && detect_fluid_kind(st) != FluidKind::None);
                if (empty) {
                    passed_ceiling = true;
                    continue;
                }
                if (!passed_ceiling) {
                    continue;
                }
                out_y = std::min(scan_y_hi, base_y + 15);
                out_sid = only;
                out_bid = ch.get_biome(lx, out_y, lz);
                return true;
            }
            const int ly_hi = std::min<int>(15, static_cast<int>(scan_y_hi - base_y));
            const int ly_lo = std::max<int>(0, static_cast<int>(y0 - base_y));
            for (int ly = ly_hi; ly >= ly_lo; --ly) {
                const auto sid = sec->get_block(lx, ly, lz);
                if (sid == world::kAirStateId) {
                    passed_ceiling = true;
                    continue;
                }
                const auto& st = block_interner.get(sid);
                const bool empty =
                    st.is_air() ||
                    is_skipped_technical_block(st.id, options) ||
                    is_block_hidden_by_filter(st, options) ||
                    (!options.include_fluids && detect_fluid_kind(st) != FluidKind::None);
                if (empty) {
                    passed_ceiling = true;
                    continue;
                }
                if (!passed_ceiling) {
                    continue;
                }
                out_y = base_y + ly;
                out_sid = sid;
                out_bid = ch.get_biome(lx, out_y, lz);
                return true;
            }
        }
        return false;
    };

    struct LodCell {
        bool valid = false;
        std::int32_t top_y = 0;
        std::int32_t min_y = 0;
        std::array<std::uint8_t, 4> rgba{140, 140, 140, 255};
    };

    // (grid_n + 2) x (grid_n + 2) с 1-ячеечной рамкой соседей для бесшовных склонов между чанками
    const int stride = grid_n + 2;
    std::vector<LodCell> grid(static_cast<std::size_t>(stride * stride));

    const std::int32_t base_wx = chunk_pos.x * 16;
    const std::int32_t base_wz = chunk_pos.z * 16;

    for (int gz = -1; gz <= grid_n; ++gz) {
        for (int gx = -1; gx <= grid_n; ++gx) {
            const std::int32_t cell_wx0 = base_wx + gx * step;
            const std::int32_t cell_wz0 = base_wz + gz * step;
            const bool is_border = (gx < 0 || gx >= grid_n || gz < 0 || gz >= grid_n);

            // Используем одинаковый шаг выборки внутри чанка И на 1-ячеечной рамке соседей,
            // чтобы смежные чанки всегда получали согласованную медиану и минимум высоты на стыках!
            std::int32_t sample_ys[16];
            int sample_y_cnt = 0;
            std::uint32_t sr = 0, sg = 0, sb = 0, scnt = 0;
            const int sample_step = std::max(1, step / 2);
            for (int dz = 0; dz < step; dz += sample_step) {
                for (int dx = 0; dx < step; dx += sample_step) {
                    std::int32_t sy = 0;
                    world::RuntimeStateId ssid = world::kAirStateId;
                    world::BiomeId sbid = world::kDefaultBiomeId;
                    if (!sample_top_column(cell_wx0 + dx, cell_wz0 + dz, sy, ssid, sbid)) {
                        continue;
                    }
                    ++result.stats.blocks_visited;
                    ++result.stats.non_air_blocks;
                    if (sample_y_cnt < 16) {
                        sample_ys[sample_y_cnt++] = sy;
                    }
                    if (!is_border) {
                        const auto& cinfo = resolve_state_color(ssid);
                        std::array<std::uint8_t, 4> col = cinfo.base_rgba;
                        if (cinfo.tint_kind != TintKind::None) {
                            std::array<std::uint8_t, 4> tint{255, 255, 255, 255};
                            if (cinfo.tint_kind == TintKind::SpruceFixed) tint = {0x61, 0x99, 0x61, 255};
                            else if (cinfo.tint_kind == TintKind::BirchFixed) tint = {0x80, 0xA7, 0x55, 255};
                            else if (cinfo.tint_kind == TintKind::LilyPadFixed) tint = {0x20, 0x80, 0x30, 255};
                            else if (cinfo.tint_kind == TintKind::DryFoliage) tint = {0xA3, 0x75, 0x46, 255};
                            else if (cinfo.tint_kind == TintKind::RedstoneWire) tint = {0x88, 0x18, 0x14, 255};
                            else if (cinfo.tint_kind == TintKind::Stem || cinfo.tint_kind == TintKind::AttachedStem) tint = {0x90, 0xC0, 0x20, 255};
                            else if (cinfo.tint_kind == TintKind::FlowerbedStemOnly) tint = {255, 255, 255, 255};
                            else {
                                const auto bc = biomes.get_colors(biome_interner.get(sbid));
                                const assets::RgbColor c = (cinfo.tint_kind == TintKind::Foliage)
                                    ? bc.foliage
                                    : ((cinfo.tint_kind == TintKind::Water) ? bc.water : bc.grass);
                                tint = {c.r, c.g, c.b, 255};
                            }
                            col[0] = static_cast<std::uint8_t>((static_cast<unsigned>(col[0]) * tint[0]) / 255U);
                            col[1] = static_cast<std::uint8_t>((static_cast<unsigned>(col[1]) * tint[1]) / 255U);
                            col[2] = static_cast<std::uint8_t>((static_cast<unsigned>(col[2]) * tint[2]) / 255U);
                        }
                        sr += col[0];
                        sg += col[1];
                        sb += col[2];
                        ++scnt;
                    }
                }
            }

            if (sample_y_cnt > 0) {
                std::sort(sample_ys, sample_ys + sample_y_cnt);
                const std::int32_t chosen_y = sample_ys[sample_y_cnt / 2];
                LodCell& cell = grid[static_cast<std::size_t>((gz + 1) * stride + (gx + 1))];
                cell.valid = true;
                cell.top_y = chosen_y;
                cell.min_y = sample_ys[0];
                if (scnt > 0) {
                    cell.rgba = {
                        static_cast<std::uint8_t>(sr / scnt),
                        static_cast<std::uint8_t>(sg / scnt),
                        static_cast<std::uint8_t>(sb / scnt),
                        255,
                    };
                }
            }
        }
    }

    BatchCollector collector(textures, result);
    const std::string lod_tex = "mmep:solid_fallback";
    // Sample strictly at the dead center of the isolated white solid tile so dFdx/dFdy == 0
    // (guarantees mip 0 pure white with 0% chance of bleeding from neighboring atlas tiles!).
    const std::array<Vec2, 4> full_uv = {{{0.5f, 0.5f}, {0.5f, 0.5f}, {0.5f, 0.5f}, {0.5f, 0.5f}}};
    const float fstep = static_cast<float>(step);

    for (int gz = 0; gz < grid_n; ++gz) {
        for (int gx = 0; gx < grid_n; ++gx) {
            const LodCell& cell = grid[static_cast<std::size_t>((gz + 1) * stride + (gx + 1))];
            if (!cell.valid) {
                continue;
            }
            const float x0 = static_cast<float>(gx * step);
            const float x1 = x0 + fstep;
            const float z0 = static_cast<float>(gz * step);
            const float z1 = z0 + fstep;
            const float y_top = static_cast<float>(cell.top_y + 1);
            // Respect world_min_y floor (e.g. pre-1.18 y=0 or 1.18+ y=-64) without clipping valid sub-floor blocks
            const std::int32_t y_floor =
                (y0 <= options.world_min_y && cell.top_y >= options.world_min_y) ? options.world_min_y : y0;

            // 1. Верхняя горизонтальная грань макро-колонны
            const std::array<Vec3, 4> top_q{{
                {x0, y_top, z0},
                {x0, y_top, z1},
                {x1, y_top, z1},
                {x1, y_top, z0},
            }};
            collector.emit_quad(lod_tex, assets::AlphaClass::Opaque, top_q, {0.0f, 1.0f, 0.0f}, full_uv, cell.rgba);

            // 2. Вертикальные обрывы (skirts) к более низким соседним макро-колоннам и краям пустых чанков
            const std::array<std::uint8_t, 4> side_rgba{
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[0]) * 215U) / 255U),
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[1]) * 215U) / 255U),
                static_cast<std::uint8_t>((static_cast<unsigned>(cell.rgba[2]) * 215U) / 255U),
                255,
            };

            auto emit_skirt = [&](int ngx, int ngz, assets::Direction dir) {
                const bool is_chunk_edge = (ngx < 0 || ngx >= grid_n || ngz < 0 || ngz >= grid_n);
                const LodCell& nb = grid[static_cast<std::size_t>((ngz + 1) * stride + (ngx + 1))];
                std::int32_t bot_y = cell.top_y;
                if (nb.valid) {
                    // On chunk edges, check neighbor's minimum sampled height (seals detailed<->LOD and LOD2<->LOD4
                    // slope seams without adding any extra quads on flat terrain where min_y == top_y!).
                    const std::int32_t nb_floor_y = is_chunk_edge ? nb.min_y : nb.top_y;
                    if (nb_floor_y >= cell.top_y) {
                        return;
                    }
                    bot_y = nb_floor_y;
                } else {
                    // Neighbor chunk/column is empty (void edge / empty ring): seal cleanly down to world_min_y
                    // on low/superflat terrain (<=16 blocks above y_floor), or drop 8 blocks (matching surface_margin_below).
                    const std::int32_t dist_to_floor = std::max<std::int32_t>(0, cell.top_y - y_floor);
                    const std::int32_t drop = (dist_to_floor <= 16) ? dist_to_floor : 8;
                    bot_y = cell.top_y - drop;
                }
                const std::int32_t clamped_bot = std::min(cell.top_y, std::max(y_floor, bot_y));
                const float y_bot = static_cast<float>(clamped_bot);
                if (y_top - y_bot < 0.5f) {
                    return;
                }
                const auto corners = build_face_corners({x0, y_bot, z0}, {x1, y_top, z1}, dir);
                const auto off = direction_offset(dir);
                collector.emit_quad(
                    lod_tex,
                    assets::AlphaClass::Opaque,
                    corners,
                    {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)},
                    full_uv,
                    side_rgba);
            };

            emit_skirt(gx, gz - 1, assets::Direction::North);
            emit_skirt(gx, gz + 1, assets::Direction::South);
            emit_skirt(gx - 1, gz, assets::Direction::West);
            emit_skirt(gx + 1, gz, assets::Direction::East);
        }
    }

    return result;
}

io::Result<MeshResult> mesh_world_box(
    world::WorldSession& session,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options) {
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const std::int64_t border = static_cast<std::int64_t>(std::clamp(options.biome_blend_radius, 1, 7));
    auto clamp_i32 = [](std::int64_t v) noexcept -> std::int32_t {
        return static_cast<std::int32_t>(std::clamp<std::int64_t>(
            v, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
    };
    const std::int32_t cx_min = world::block_to_chunk(clamp_i32(static_cast<std::int64_t>(x0) - border));
    const std::int32_t cx_max = world::block_to_chunk(clamp_i32(static_cast<std::int64_t>(x1) + border));
    const std::int32_t cz_min = world::block_to_chunk(clamp_i32(static_cast<std::int64_t>(z0) - border));
    const std::int32_t cz_max = world::block_to_chunk(clamp_i32(static_cast<std::int64_t>(z1) + border));

    ChunkGridSnapshot snapshot{};
    snapshot.block_interner = &session.block_interner();
    snapshot.biome_interner = &session.biome_interner();
    for (std::int32_t cz = cz_min; cz <= cz_max; ++cz) {
        if (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed)) {
            return io::make_error("Meshing cancelled");
        }
        for (std::int32_t cx = cx_min; cx <= cx_max; ++cx) {
            auto c_res = session.get_chunk_shared(world::ChunkPos{cx, cz});
            if (!c_res) {
                return c_res.error();
            }
            if (c_res.value()) {
                snapshot.chunks.emplace(world::ChunkPos{cx, cz}, std::move(c_res.value()));
            }
        }
    }

    return mesh_snapshot_box(snapshot, models, textures, biomes, min_pos, max_pos, options);
}

} // namespace mmep::mesher
