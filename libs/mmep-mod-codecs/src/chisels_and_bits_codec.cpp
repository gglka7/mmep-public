// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"

#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mmep::mod_codecs {
namespace {

constexpr int kGrid = 16;
constexpr std::size_t kTotalBits = 16ULL * 16ULL * 16ULL; // 4096 sub-voxels
constexpr std::size_t kMaxPaletteEntries = 512;

int bit_index(int x, int y, int z) noexcept {
    return (y << 8) | (z << 4) | x;
}

world::BlockState parse_cb_palette_entry(const nbt::NbtTag& tag) {
    if (const auto* s = tag.as_string()) {
        return detail::parse_blockstate_string(*s);
    }
    if (const auto* comp = tag.as_compound()) {
        const nbt::NbtCompound* state_comp = comp->get_compound("state");
        if (state_comp == nullptr) state_comp = comp->get_compound("blockstate");
        if (state_comp == nullptr) state_comp = comp;

        world::BlockState bs{};
        const std::string* name = state_comp->get_string("Name");
        if (name == nullptr) name = state_comp->get_string("id");
        if (name == nullptr) name = state_comp->get_string("block");
        if (name == nullptr || name->empty()) {
            return bs;
        }
        bs.id = *name;
        if (bs.id.find(':') == std::string::npos) {
            bs.id.insert(0, "minecraft:");
        }
        const auto* props = state_comp->get_compound("Properties");
        if (props == nullptr) props = state_comp->get_compound("properties");
        if (props != nullptr) {
            for (const auto& [k, v] : props->entries) {
                if (const auto* ps = v.as_string()) {
                    bs.properties[k] = *ps;
                }
            }
        }
        return bs;
    }
    return {};
}

bool is_air_state(const world::BlockState& bs) noexcept {
    return bs.id.empty() || bs.id == "minecraft:air" ||
           bs.id == "minecraft:cave_air" || bs.id == "minecraft:void_air";
}

// Unpacks padded (1.16+) or unpadded long-array bit storage into a 4096-entry palette index grid.
// Infers exact bit width from data.size() first (handling both 4-bit-minimum SimpleBitStorage
// and >512 serialized palettes accurately).
bool unpack_bit_storage(
    const nbt::LongArray& data,
    std::size_t orig_palette_size,
    std::size_t clamped_palette_size,
    std::array<std::uint16_t, kTotalBits>& grid) noexcept {
    if (clamped_palette_size <= 1) {
        grid.fill(0);
        return true;
    }
    int min_bits = 1;
    while ((1ULL << min_bits) < orig_palette_size && min_bits < 16) {
        ++min_bits;
    }

    auto padded_longs_for = [](int b) noexcept -> std::size_t {
        const std::size_t vals_per_long = 64ULL / static_cast<std::size_t>(b);
        return (kTotalBits + vals_per_long - 1ULL) / vals_per_long;
    };
    auto spanning_longs_for = [](int b) noexcept -> std::size_t {
        return (kTotalBits * static_cast<std::size_t>(b) + 63ULL) / 64ULL;
    };

    int chosen_bits = 0;
    bool use_padded = true;

    // 1. Prefer exact match against MC 1.16+ padded SimpleBitStorage length (e.g. 4-bit min -> 256 longs)
    for (int b = min_bits; b <= 16; ++b) {
        if (data.size() == padded_longs_for(b)) {
            chosen_bits = b;
            use_padded = true;
            break;
        }
    }
    // 2. Otherwise check exact match against 1.13-1.15 spanning length
    if (chosen_bits == 0) {
        for (int b = min_bits; b <= 16; ++b) {
            if (data.size() == spanning_longs_for(b)) {
                chosen_bits = b;
                use_padded = false;
                break;
            }
        }
    }
    // 3. Fallback: accept >= padded_longs(min_bits) or >= spanning_longs(min_bits)
    if (chosen_bits == 0) {
        if (data.size() >= padded_longs_for(min_bits)) {
            chosen_bits = min_bits;
            use_padded = true;
        } else if (data.size() >= spanning_longs_for(min_bits)) {
            chosen_bits = min_bits;
            use_padded = false;
        } else {
            return false;
        }
    }

    const std::uint64_t mask = (1ULL << chosen_bits) - 1ULL;
    if (use_padded) {
        const std::size_t vals_per_long = 64ULL / static_cast<std::size_t>(chosen_bits);
        for (std::size_t i = 0; i < kTotalBits; ++i) {
            const std::size_t li = i / vals_per_long;
            const std::size_t bit_off = (i % vals_per_long) * static_cast<std::size_t>(chosen_bits);
            const std::uint64_t word = static_cast<std::uint64_t>(data[li]);
            const std::uint64_t idx = (word >> bit_off) & mask;
            grid[i] = (idx < clamped_palette_size) ? static_cast<std::uint16_t>(idx) : 0U;
        }
        return true;
    }

    for (std::size_t i = 0; i < kTotalBits; ++i) {
        const std::size_t bit_pos = i * static_cast<std::size_t>(chosen_bits);
        const std::size_t li = bit_pos / 64ULL;
        const std::size_t bit_off = bit_pos % 64ULL;
        std::uint64_t val = static_cast<std::uint64_t>(data[li]) >> bit_off;
        if (bit_off + static_cast<std::size_t>(chosen_bits) > 64ULL && li + 1ULL < data.size()) {
            val |= static_cast<std::uint64_t>(data[li + 1ULL]) << (64ULL - bit_off);
        }
        const std::uint64_t idx = val & mask;
        grid[i] = (idx < clamped_palette_size) ? static_cast<std::uint16_t>(idx) : 0U;
    }
    return true;
}

bool decode_cb_nbt(
    const nbt::NbtCompound& root,
    std::vector<world::BlockState>& out_palette,
    std::array<std::uint16_t, kTotalBits>& out_grid) {
    out_palette.clear();
    out_grid.fill(0);

    // Search standard Chisels & Bits container compounds (`data`, `section`, `block_states`, or root)
    const nbt::NbtCompound* container = &root;
    for (const char* key : {"data", "section", "storage", "block_states", "X"}) {
        if (const auto* sub = root.get_compound(key)) {
            if (sub->get_list("palette") || sub->get_list("Palette") ||
                sub->get_compound("block_states")) {
                container = sub;
                if (const auto* bs = sub->get_compound("block_states")) {
                    container = bs;
                }
                break;
            }
        }
    }

    const nbt::NbtList* pal_list = container->get_list("palette");
    if (pal_list == nullptr) pal_list = container->get_list("Palette");
    if (pal_list == nullptr || pal_list->items.empty()) {
        return false;
    }

    const std::size_t pal_count = std::min(pal_list->items.size(), kMaxPaletteEntries);
    out_palette.reserve(pal_count);
    for (std::size_t i = 0; i < pal_count; ++i) {
        out_palette.push_back(parse_cb_palette_entry(pal_list->items[i]));
    }

    if (out_palette.size() == 1) {
        out_grid.fill(0);
        return !is_air_state(out_palette[0]);
    }

    // Try LongArray (`data`, `states`, `bits`, `compressed`)
    for (const char* k : {"data", "states", "bits", "compressed"}) {
        if (const auto* tag = container->get(k)) {
            if (const auto* la = tag->as_long_array()) {
                return unpack_bit_storage(*la, pal_list->items.size(), out_palette.size(), out_grid);
            }
            if (const auto* ia = tag->as_int_array(); ia != nullptr && ia->size() >= kTotalBits) {
                for (std::size_t i = 0; i < kTotalBits; ++i) {
                    const auto v = (*ia)[i];
                    out_grid[i] = (v >= 0 && static_cast<std::size_t>(v) < out_palette.size())
                        ? static_cast<std::uint16_t>(v)
                        : 0U;
                }
                return true;
            }
            if (const auto* ba = tag->as_byte_array(); ba != nullptr && ba->size() >= kTotalBits) {
                for (std::size_t i = 0; i < kTotalBits; ++i) {
                    const auto v = static_cast<std::uint8_t>((*ba)[i]);
                    out_grid[i] = (static_cast<std::size_t>(v) < out_palette.size())
                        ? static_cast<std::uint16_t>(v)
                        : 0U;
                }
                return true;
            }
        }
    }
    return false;
}

class ChiselsAndBitsCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "chisels_and_bits"; }
    int priority() const noexcept override { return 100; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("chiselsandbits:chiseled")) {
            return true;
        }
        return block_entity != nullptr && block_entity->id.starts_with("chiselsandbits:chiseled");
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (block_id.starts_with("chiselsandbits:chiseled")) {
            return false;
        }
        return std::nullopt;
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.block_entity == nullptr || ctx.block_entity->raw_nbt.empty()) {
            return true;
        }
        auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt);
        if (!parsed.ok()) {
            return true;
        }
        const auto* root = parsed.value().tag.as_compound();
        if (root == nullptr) {
            return true;
        }

        std::vector<world::BlockState> palette;
        std::array<std::uint16_t, kTotalBits> grid{};
        if (!decode_cb_nbt(*root, palette, grid)) {
            return true;
        }

        // Pre-resolve face materials & opacity per palette index
        std::vector<detail::ResolvedFaceMaterial> mats(palette.size());
        std::vector<bool> pal_is_air(palette.size(), false);
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (is_air_state(palette[i])) {
                pal_is_air[i] = true;
            } else {
                mats[i] = detail::resolve_material_faces(ctx, palette[i]);
            }
        }

        // Precompute outer world neighbor opacity for flush outer bit-faces
        std::array<bool, 6> opaque_neighbor = {false, false, false, false, false, false};
        if (ctx.face_culling) {
            for (int di = 0; di < 6; ++di) {
                const auto dir = static_cast<assets::Direction>(di);
                if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
                    opaque_neighbor[static_cast<std::size_t>(di)] = true;
                    continue;
                }
                const auto off = detail::dir_offset(dir);
                const auto n_sid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                if (n_sid != world::kAirStateId && ctx.is_full_opaque_neighbor(n_sid)) {
                    opaque_neighbor[static_cast<std::size_t>(di)] = true;
                }
            }
        }

        // Fast 2D greedy face meshing per slice per direction (optimal triangle count + exact internal culling!)
        // For each of 6 directions, sweep slices 0..15, mark exposed bit cells, and merge maximal 2D rectangles!
        constexpr float kInv16 = 1.0f / 16.0f;
        const float bx = ctx.local_base[0];
        const float by = ctx.local_base[1];
        const float bz = ctx.local_base[2];

        auto is_occluded_by_bit = [&](int nx, int ny, int nz, std::uint16_t self_pid) -> bool {
            if (nx < 0 || nx >= kGrid || ny < 0 || ny >= kGrid || nz < 0 || nz >= kGrid) {
                return false;
            }
            const std::uint16_t npid = grid[static_cast<std::size_t>(bit_index(nx, ny, nz))];
            if (pal_is_air[npid]) return false;
            if (mats[npid].is_opaque) return true;
            return npid == self_pid; // Same translucent material merges cleanly
        };

        for (int di = 0; di < 6; ++di) {
            const auto dir = static_cast<assets::Direction>(di);
            const auto off = detail::dir_offset(dir);

            for (int slice = 0; slice < kGrid; ++slice) {
                if (opaque_neighbor[static_cast<std::size_t>(di)]) {
                    const bool on_outer =
                        ((dir == assets::Direction::Down  || dir == assets::Direction::North || dir == assets::Direction::West) && slice == 0) ||
                        ((dir == assets::Direction::Up    || dir == assets::Direction::South || dir == assets::Direction::East) && slice == kGrid - 1);
                    if (on_outer) {
                        continue;
                    }
                }

                // Build 16x16 slice mask of exposed palette IDs (0xFFFF = not exposed)
                std::array<std::uint16_t, 256> mask{};
                mask.fill(0xFFFFU);
                bool any_in_slice = false;
                for (int v = 0; v < kGrid; ++v) {
                    for (int u = 0; u < kGrid; ++u) {
                        int x = 0, y = 0, z = 0;
                        if (dir == assets::Direction::Down || dir == assets::Direction::Up) {
                            x = u; y = slice; z = v;
                        } else if (dir == assets::Direction::North || dir == assets::Direction::South) {
                            x = u; y = v; z = slice;
                        } else {
                            x = slice; y = v; z = u;
                        }
                        const std::uint16_t pid = grid[static_cast<std::size_t>(bit_index(x, y, z))];
                        if (pal_is_air[pid]) continue;
                        if (ctx.face_culling && is_occluded_by_bit(x + off.dx, y + off.dy, z + off.dz, pid)) {
                            continue;
                        }
                        mask[static_cast<std::size_t>(v * kGrid + u)] = pid;
                        any_in_slice = true;
                    }
                }
                if (!any_in_slice) continue;

                // Greedy 2D rectangle merge on the 16x16 slice
                for (int v = 0; v < kGrid; ++v) {
                    for (int u = 0; u < kGrid; ++u) {
                        const std::uint16_t pid = mask[static_cast<std::size_t>(v * kGrid + u)];
                        if (pid == 0xFFFFU) continue;

                        int w = 1;
                        while (u + w < kGrid && mask[static_cast<std::size_t>(v * kGrid + (u + w))] == pid) {
                            ++w;
                        }
                        int h = 1;
                        bool can_grow = true;
                        while (v + h < kGrid && can_grow) {
                            for (int ku = 0; ku < w; ++ku) {
                                if (mask[static_cast<std::size_t>((v + h) * kGrid + (u + ku))] != pid) {
                                    can_grow = false;
                                    break;
                                }
                            }
                            if (can_grow) ++h;
                        }
                        for (int kv = 0; kv < h; ++kv) {
                            for (int ku = 0; ku < w; ++ku) {
                                mask[static_cast<std::size_t>((v + kv) * kGrid + (u + ku))] = 0xFFFFU;
                            }
                        }

                        detail::Vec3 lo{};
                        detail::Vec3 hi{};
                        if (dir == assets::Direction::Down || dir == assets::Direction::Up) {
                            lo = {u * kInv16, slice * kInv16, v * kInv16};
                            hi = {(u + w) * kInv16, (slice + 1) * kInv16, (v + h) * kInv16};
                        } else if (dir == assets::Direction::North || dir == assets::Direction::South) {
                            lo = {u * kInv16, v * kInv16, slice * kInv16};
                            hi = {(u + w) * kInv16, (v + h) * kInv16, (slice + 1) * kInv16};
                        } else {
                            lo = {slice * kInv16, v * kInv16, u * kInv16};
                            hi = {(slice + 1) * kInv16, (v + h) * kInv16, (u + w) * kInv16};
                        }

                        auto corners = detail::build_box_face_corners(lo, hi, dir);
                        for (auto& p : corners) {
                            p[0] += bx;
                            p[1] += by;
                            p[2] += bz;
                        }
                        const auto& mat = mats[pid];
                        const std::string& tex_id = mat.face_textures[static_cast<std::size_t>(di)];
                        std::optional<assets::AlphaClass> alpha_ov = mat.alpha_override;
                        if (!alpha_ov.has_value() && palette[pid].id.ends_with("_leaves") && ctx.solid_leaves) {
                            alpha_ov = assets::AlphaClass::Opaque;
                        }

                        ModQuad q{};
                        q.texture_id = tex_id;
                        q.alpha_override = alpha_ov;
                        q.corners = corners;
                        q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                        q.uvs = detail::build_box_face_uvs(lo, hi, dir);
                        q.color = detail::resolve_face_color(
                            ctx, palette[pid], tex_id, mat.tint_kind, mat.face_tint_index[static_cast<std::size_t>(di)]);
                        q.emissive = 0;
                        out.emit_quad(q);
                    }
                }
            }
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_chisels_and_bits_codec() {
    return std::make_unique<ChiselsAndBitsCodec>();
}

} // namespace mmep::mod_codecs
