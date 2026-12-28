// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/structure_importer.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/palette_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace mmep::exporter {
namespace {

constexpr std::int64_t kMaxStructureVolume = 256LL * 1024LL * 1024LL; // 256M blocks cap (handles large cities)

std::optional<std::int32_t> read_int_like(const nbt::NbtCompound& comp, std::string_view key) noexcept {
    const auto* tag = comp.get(key);
    if (!tag) return std::nullopt;
    if (auto v = tag->as_int()) return *v;
    if (auto v = tag->as_short()) return static_cast<std::int32_t>(*v);
    if (auto v = tag->as_byte()) return static_cast<std::int32_t>(*v);
    return std::nullopt;
}

bool read_xyz_compound(const nbt::NbtCompound& comp, std::int32_t& x, std::int32_t& y, std::int32_t& z) noexcept {
    auto ox = read_int_like(comp, "x");
    auto oy = read_int_like(comp, "y");
    auto oz = read_int_like(comp, "z");
    if (!ox || !oy || !oz) return false;
    x = *ox;
    y = *oy;
    z = *oz;
    return true;
}

world::BlockState decode_nbt_blockstate_compound(const nbt::NbtCompound& comp) {
    world::BlockState st;
    if (const auto* nm = comp.get_string("Name")) {
        st.id = *nm;
    } else if (const auto* id = comp.get_string("id")) {
        st.id = *id;
    } else {
        st.id = "minecraft:air";
    }
    if (const auto* props = comp.get_compound("Properties")) {
        for (const auto& [k, v] : props->entries) {
            if (const auto* s = v.as_string()) {
                st.properties.emplace(k, *s);
            }
        }
    } else if (const auto* props_low = comp.get_compound("properties")) {
        for (const auto& [k, v] : props_low->entries) {
            if (const auto* s = v.as_string()) {
                st.properties.emplace(k, *s);
            }
        }
    }
    return st;
}

io::Result<StructureImportResult> decode_litematic_nbt(
    const nbt::NbtCompound& root,
    std::string fallback_name) {
    const auto* regions_comp = root.get_compound("Regions");
    if (!regions_comp || regions_comp->entries.empty()) {
        return io::make_error("Litematic missing or empty 'Regions' compound");
    }

    StructureImportResult res;
    res.format = StructureFormat::Litematic;
    res.format_version = read_int_like(root, "Version").value_or(5);
    res.clipboard.data_version = read_int_like(root, "MinecraftDataVersion").value_or(3465);
    res.clipboard.name = std::move(fallback_name);

    if (const auto* meta = root.get_compound("Metadata")) {
        if (const auto* nm = meta->get_string("Name"); nm && !nm->empty()) {
            res.clipboard.name = *nm;
        }
        if (const auto* au = meta->get_string("Author"); au && !au->empty()) {
            res.author = *au;
        }
        if (const auto* desc = meta->get_string("Description"); desc && !desc->empty()) {
            res.description = *desc;
        }
    }

    struct ParsedRegion {
        const nbt::NbtCompound* comp = nullptr;
        std::int32_t min_x = 0, min_y = 0, min_z = 0;
        std::int32_t w = 0, h = 0, l = 0;
    };

    std::vector<ParsedRegion> parsed_regions;
    parsed_regions.reserve(regions_comp->entries.size());

    std::int32_t gmin_x = std::numeric_limits<std::int32_t>::max();
    std::int32_t gmin_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t gmin_z = std::numeric_limits<std::int32_t>::max();
    std::int32_t gmax_x = std::numeric_limits<std::int32_t>::min();
    std::int32_t gmax_y = std::numeric_limits<std::int32_t>::min();
    std::int32_t gmax_z = std::numeric_limits<std::int32_t>::min();

    for (const auto& [rname, rtag] : regions_comp->entries) {
        (void)rname;
        const auto* rcomp = rtag.as_compound();
        if (!rcomp) continue;
        const auto* pos_c = rcomp->get_compound("Position");
        const auto* size_c = rcomp->get_compound("Size");
        if (!pos_c || !size_c) continue;

        std::int32_t px = 0, py = 0, pz = 0;
        std::int32_t sx = 0, sy = 0, sz = 0;
        if (!read_xyz_compound(*pos_c, px, py, pz) || !read_xyz_compound(*size_c, sx, sy, sz)) {
            continue;
        }
        if (sx == 0 || sy == 0 || sz == 0) continue;

        // Guard against INT32_MIN overflow
        if (sx == std::numeric_limits<std::int32_t>::min() ||
            sy == std::numeric_limits<std::int32_t>::min() ||
            sz == std::numeric_limits<std::int32_t>::min()) {
            return io::make_error("Litematic region has invalid Size");
        }

        ParsedRegion pr;
        pr.comp = rcomp;
        const std::int64_t sx64 = static_cast<std::int64_t>(sx);
        const std::int64_t sy64 = static_cast<std::int64_t>(sy);
        const std::int64_t sz64 = static_cast<std::int64_t>(sz);
        const std::int64_t w64 = (sx64 < 0) ? -sx64 : sx64;
        const std::int64_t h64 = (sy64 < 0) ? -sy64 : sy64;
        const std::int64_t l64 = (sz64 < 0) ? -sz64 : sz64;
        if (w64 <= 0 || h64 <= 0 || l64 <= 0 ||
            w64 > 65536 || h64 > 4096 || l64 > 65536 ||
            (w64 * h64) > (kMaxStructureVolume / l64)) {
            return io::make_error("Litematic region dimensions exceed safety limit");
        }
        const auto* pal_list = rcomp->get_list("BlockStatePalette");
        const auto* packed_longs = rcomp->get("BlockStates") ? rcomp->get("BlockStates")->as_long_array() : nullptr;
        if (!pal_list || pal_list->items.empty() || !packed_longs) {
            continue;
        }
        const std::uint64_t rvol = static_cast<std::uint64_t>(w64) *
                                   static_cast<std::uint64_t>(h64) *
                                   static_cast<std::uint64_t>(l64);
        std::size_t bits = 2;
        while ((1ULL << bits) < pal_list->items.size() && bits < 31) {
            ++bits;
        }
        const std::uint64_t needed_longs = (rvol * static_cast<std::uint64_t>(bits) + 63ULL) / 64ULL;
        if (packed_longs->size() < needed_longs) {
            return io::make_error("Corrupt Litematic: truncated BlockStates array for region dimensions");
        }

        pr.w = static_cast<std::int32_t>(w64);
        pr.h = static_cast<std::int32_t>(h64);
        pr.l = static_cast<std::int32_t>(l64);
        // Litematica negative Size extends backwards from Position (inclusive of Position)
        const std::int64_t min_x64 = (sx64 < 0) ? (static_cast<std::int64_t>(px) + sx64 + 1) : px;
        const std::int64_t min_y64 = (sy64 < 0) ? (static_cast<std::int64_t>(py) + sy64 + 1) : py;
        const std::int64_t min_z64 = (sz64 < 0) ? (static_cast<std::int64_t>(pz) + sz64 + 1) : pz;
        const std::int64_t max_x64 = min_x64 + w64 - 1;
        const std::int64_t max_y64 = min_y64 + h64 - 1;
        const std::int64_t max_z64 = min_z64 + l64 - 1;
        if (min_x64 < std::numeric_limits<std::int32_t>::min() || max_x64 > std::numeric_limits<std::int32_t>::max() ||
            min_y64 < std::numeric_limits<std::int32_t>::min() || max_y64 > std::numeric_limits<std::int32_t>::max() ||
            min_z64 < std::numeric_limits<std::int32_t>::min() || max_z64 > std::numeric_limits<std::int32_t>::max()) {
            return io::make_error("Litematic region coordinates overflow 32-bit bounds");
        }
        pr.min_x = static_cast<std::int32_t>(min_x64);
        pr.min_y = static_cast<std::int32_t>(min_y64);
        pr.min_z = static_cast<std::int32_t>(min_z64);

        gmin_x = std::min(gmin_x, pr.min_x);
        gmin_y = std::min(gmin_y, pr.min_y);
        gmin_z = std::min(gmin_z, pr.min_z);
        gmax_x = std::max(gmax_x, static_cast<std::int32_t>(max_x64));
        gmax_y = std::max(gmax_y, static_cast<std::int32_t>(max_y64));
        gmax_z = std::max(gmax_z, static_cast<std::int32_t>(max_z64));
        parsed_regions.push_back(pr);
    }

    if (parsed_regions.empty()) {
        return io::make_error("Litematic contains no valid non-empty regions");
    }

    const std::int64_t total_w = static_cast<std::int64_t>(gmax_x) - static_cast<std::int64_t>(gmin_x) + 1;
    const std::int64_t total_h = static_cast<std::int64_t>(gmax_y) - static_cast<std::int64_t>(gmin_y) + 1;
    const std::int64_t total_l = static_cast<std::int64_t>(gmax_z) - static_cast<std::int64_t>(gmin_z) + 1;
    if (total_w <= 0 || total_h <= 0 || total_l <= 0 ||
        total_w > 65536 || total_h > 4096 || total_l > 65536 ||
        (total_w * total_h) > (kMaxStructureVolume / total_l)) {
        return io::make_error("Litematic enclosing volume exceeds 256M block safety limit");
    }

    res.region_count = parsed_regions.size();
    res.clipboard.width = static_cast<std::int32_t>(total_w);
    res.clipboard.height = static_cast<std::int32_t>(total_h);
    res.clipboard.length = static_cast<std::int32_t>(total_l);
    res.clipboard.source_offset = world::BlockPos{gmin_x, gmin_y, gmin_z};
    res.clipboard.palette.push_back(world::BlockState{"minecraft:air", {}, std::nullopt, false});
    res.clipboard.blocks.assign(static_cast<std::size_t>(total_w * total_h * total_l), 0U);

    std::unordered_map<std::string, std::uint32_t> key_to_clip_pid;
    key_to_clip_pid.emplace(res.clipboard.palette[0].canonical_key(), 0U);

    auto intern_clip_state = [&](world::BlockState st) -> std::uint32_t {
        if (st.is_air() || st.id == "minecraft:structure_void") {
            return 0U;
        }
        const std::string key = st.canonical_key();
        if (auto it = key_to_clip_pid.find(key); it != key_to_clip_pid.end()) {
            return it->second;
        }
        const auto pid = static_cast<std::uint32_t>(res.clipboard.palette.size());
        res.clipboard.palette.push_back(std::move(st));
        key_to_clip_pid.emplace(key, pid);
        return pid;
    };

    for (const auto& pr : parsed_regions) {
        const auto* pal_list = pr.comp->get_list("BlockStatePalette");
        if (!pal_list || pal_list->empty()) continue;

        std::vector<std::uint32_t> local_to_clip;
        local_to_clip.reserve(pal_list->size());
        for (const auto& item : pal_list->items) {
            if (const auto* sc = item.as_compound()) {
                local_to_clip.push_back(intern_clip_state(decode_nbt_blockstate_compound(*sc)));
            } else {
                local_to_clip.push_back(0U);
            }
        }

        const std::size_t reg_vol =
            static_cast<std::size_t>(pr.w) * static_cast<std::size_t>(pr.h) * static_cast<std::size_t>(pr.l);
        if (reg_vol > static_cast<std::size_t>(kMaxStructureVolume)) {
            return io::make_error("Litematic region volume exceeds safety limit");
        }

        std::vector<std::uint16_t> indices;
        if (local_to_clip.size() == 1) {
            indices.assign(reg_vol, 0U);
        } else {
            const auto* bs_tag = pr.comp->get("BlockStates");
            const auto* longs = bs_tag ? bs_tag->as_long_array() : nullptr;
            if (!longs) {
                return io::make_error("Litematic region missing BlockStates LongArray");
            }
            // Litematica uses dense spanning bit-packing with minimum 2 bits per entry
            auto unp = world::unpack_palette_indices_spanning(*longs, reg_vol, local_to_clip.size(), 2);
            if (!unp) return unp.error();
            indices = std::move(unp.value());
        }

        const std::int32_t ox = pr.min_x - gmin_x;
        const std::int32_t oy = pr.min_y - gmin_y;
        const std::int32_t oz = pr.min_z - gmin_z;

        for (std::int32_t ly = 0; ly < pr.h; ++ly) {
            for (std::int32_t lz = 0; lz < pr.l; ++lz) {
                for (std::int32_t lx = 0; lx < pr.w; ++lx) {
                    const std::size_t src_i =
                        (static_cast<std::size_t>(ly) * static_cast<std::size_t>(pr.l) +
                         static_cast<std::size_t>(lz)) * static_cast<std::size_t>(pr.w) +
                        static_cast<std::size_t>(lx);
                    const std::uint32_t clip_pid = local_to_clip[indices[src_i]];
                    if (clip_pid != 0U) {
                        res.clipboard.blocks[res.clipboard.index(ox + lx, oy + ly, oz + lz)] = clip_pid;
                    }
                }
            }
        }

        if (const auto* te_list = pr.comp->get_list("TileEntities")) {
            for (const auto& item : te_list->items) {
                const auto* te = item.as_compound();
                if (!te) continue;
                std::int32_t tx = 0, ty = 0, tz = 0;
                if (!read_xyz_compound(*te, tx, ty, tz)) continue;
                const std::int32_t gx = ox + tx;
                const std::int32_t gy = oy + ty;
                const std::int32_t gz = oz + tz;
                if (gx < 0 || gx >= res.clipboard.width ||
                    gy < 0 || gy >= res.clipboard.height ||
                    gz < 0 || gz >= res.clipboard.length) {
                    continue;
                }
                std::string be_id;
                if (const auto* s = te->get_string("id")) be_id = *s;
                else if (const auto* s2 = te->get_string("Id")) be_id = *s2;
                if (be_id.empty()) continue;

                world::ClipboardBlockEntity cbe;
                cbe.local_pos = world::BlockPos{gx, gy, gz};
                cbe.id = std::move(be_id);
                for (const auto& [k, v] : te->entries) {
                    if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id") continue;
                    cbe.data.set(k, v);
                }
                res.clipboard.block_entities.push_back(std::move(cbe));
            }
        }
    }

    return res;
}

io::Result<StructureImportResult> decode_vanilla_nbt_structure(
    const nbt::NbtCompound& root,
    std::string fallback_name) {
    const auto* size_list = root.get_list("size");
    if (!size_list || size_list->items.size() < 3) {
        return io::make_error("Vanilla structure .nbt missing 'size' [W, H, L] list");
    }
    auto ow = size_list->items[0].as_int();
    auto oh = size_list->items[1].as_int();
    auto ol = size_list->items[2].as_int();
    if (!ow || !oh || !ol || *ow <= 0 || *oh <= 0 || *ol <= 0) {
        return io::make_error("Vanilla structure .nbt has invalid dimensions");
    }
    const std::int64_t w64 = static_cast<std::int64_t>(*ow);
    const std::int64_t h64 = static_cast<std::int64_t>(*oh);
    const std::int64_t l64 = static_cast<std::int64_t>(*ol);
    if (w64 > kMaxStructureVolume || h64 > kMaxStructureVolume || l64 > kMaxStructureVolume ||
        w64 > (kMaxStructureVolume / h64) || (w64 * h64) > (kMaxStructureVolume / l64)) {
        return io::make_error("Vanilla structure .nbt exceeds 256M block safety limit");
    }
    const std::int64_t vol64 = (w64 * h64) * l64;

    const nbt::NbtList* pal_list = root.get_list("palette");
    if (!pal_list) {
        // Multi-variant structures (shipwrecks, villages) store "palettes": List<List<Compound>>
        if (const auto* palettes = root.get_list("palettes"); palettes && !palettes->items.empty()) {
            pal_list = palettes->items[0].as_list();
        }
    }
    if (!pal_list) {
        return io::make_error("Vanilla structure .nbt missing 'palette' or 'palettes'");
    }

    const auto* blocks_list = root.get_list("blocks");
    if (!blocks_list) {
        return io::make_error("Vanilla structure .nbt missing 'blocks' list");
    }
    if (vol64 > 65536LL && blocks_list->items.empty()) {
        return io::make_error("Vanilla structure .nbt declares huge volume with empty blocks list");
    }
    if (vol64 > 1'048'576LL &&
        static_cast<std::uint64_t>(blocks_list->items.size()) * 4096ULL < static_cast<std::uint64_t>(vol64)) {
        return io::make_error("Vanilla structure .nbt bounding box is implausibly sparse for its declared volume");
    }

    StructureImportResult res;
    res.format = StructureFormat::VanillaNbt;
    res.clipboard.data_version = read_int_like(root, "DataVersion").value_or(3465);
    res.format_version = res.clipboard.data_version;
    res.clipboard.name = std::move(fallback_name);
    res.clipboard.width = *ow;
    res.clipboard.height = *oh;
    res.clipboard.length = *ol;
    res.region_count = 1;
    if (const auto* au = root.get_string("author"); au && !au->empty()) {
        res.author = *au;
    }

    res.clipboard.palette.push_back(world::BlockState{"minecraft:air", {}, std::nullopt, false});
    std::vector<std::uint32_t> pal_to_clip;
    pal_to_clip.reserve(pal_list->items.size());

    std::unordered_map<std::string, std::uint32_t> key_to_clip_pid;
    key_to_clip_pid.emplace(res.clipboard.palette[0].canonical_key(), 0U);

    for (const auto& item : pal_list->items) {
        const auto* pc = item.as_compound();
        if (!pc) {
            pal_to_clip.push_back(0U);
            continue;
        }
        auto st = decode_nbt_blockstate_compound(*pc);
        if (st.is_air() || st.id == "minecraft:structure_void") {
            pal_to_clip.push_back(0U);
            continue;
        }
        const std::string key = st.canonical_key();
        if (auto it = key_to_clip_pid.find(key); it != key_to_clip_pid.end()) {
            pal_to_clip.push_back(it->second);
        } else {
            const auto pid = static_cast<std::uint32_t>(res.clipboard.palette.size());
            res.clipboard.palette.push_back(std::move(st));
            key_to_clip_pid.emplace(key, pid);
            pal_to_clip.push_back(pid);
        }
    }

    res.clipboard.blocks.assign(static_cast<std::size_t>(vol64), 0U);

    for (const auto& bitem : blocks_list->items) {
        const auto* bc = bitem.as_compound();
        if (!bc) continue;
        const auto* pos_list = bc->get_list("pos");
        const auto state_opt = read_int_like(*bc, "state");
        if (!pos_list || pos_list->items.size() < 3 || !state_opt || *state_opt < 0) continue;

        auto ox = pos_list->items[0].as_int();
        auto oy = pos_list->items[1].as_int();
        auto oz = pos_list->items[2].as_int();
        if (!ox || !oy || !oz) continue;
        if (*ox < 0 || *ox >= *ow || *oy < 0 || *oy >= *oh || *oz < 0 || *oz >= *ol) continue;

        const auto st_idx = static_cast<std::size_t>(*state_opt);
        if (st_idx < pal_to_clip.size()) {
            res.clipboard.blocks[res.clipboard.index(*ox, *oy, *oz)] = pal_to_clip[st_idx];
        }

        if (const auto* be_nbt = bc->get_compound("nbt")) {
            std::string be_id;
            if (const auto* s = be_nbt->get_string("id")) be_id = *s;
            else if (const auto* s2 = be_nbt->get_string("Id")) be_id = *s2;
            if (!be_id.empty()) {
                world::ClipboardBlockEntity cbe;
                cbe.local_pos = world::BlockPos{*ox, *oy, *oz};
                cbe.id = std::move(be_id);
                for (const auto& [k, v] : be_nbt->entries) {
                    if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id") continue;
                    cbe.data.set(k, v);
                }
                res.clipboard.block_entities.push_back(std::move(cbe));
            }
        }
    }

    return res;
}

} // namespace

std::string_view structure_format_name(StructureFormat fmt) noexcept {
    switch (fmt) {
        case StructureFormat::SpongeSchem: return "Sponge Schematic (.schem)";
        case StructureFormat::Litematic:   return "Litematica (.litematic)";
        case StructureFormat::VanillaNbt:  return "Vanilla Structure (.nbt)";
    }
    return "Structure";
}

io::Result<StructureImportResult> import_litematic_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name) {
    auto parsed = nbt::parse_nbt_auto(bytes);
    if (!parsed) return parsed.error();
    const auto* root = parsed.value().tag.as_compound();
    if (!root) return io::make_error("Litematic root is not an NBT Compound");
    return decode_litematic_nbt(*root, std::move(fallback_name));
}

io::Result<StructureImportResult> import_vanilla_nbt_structure_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name) {
    auto parsed = nbt::parse_nbt_auto(bytes);
    if (!parsed) return parsed.error();
    const auto* root = parsed.value().tag.as_compound();
    if (!root) return io::make_error("Vanilla structure .nbt root is not an NBT Compound");
    return decode_vanilla_nbt_structure(*root, std::move(fallback_name));
}

io::Result<StructureImportResult> import_any_structure_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name) {
    auto parsed = nbt::parse_nbt_auto(bytes);
    if (!parsed) return parsed.error();
    const auto* root = parsed.value().tag.as_compound();
    if (!root) return io::make_error("Structure root is not an NBT Compound");

    if (root->get_compound("Regions") != nullptr) {
        return decode_litematic_nbt(*root, std::move(fallback_name));
    }
    if (root->get_list("size") != nullptr && root->get_list("blocks") != nullptr) {
        return decode_vanilla_nbt_structure(*root, std::move(fallback_name));
    }

    auto schem = import_schem_nbt(parsed.value(), std::move(fallback_name));
    if (!schem) return schem.error();

    StructureImportResult res;
    res.format = StructureFormat::SpongeSchem;
    res.format_version = schem.value().schem_version;
    res.author = std::move(schem.value().author);
    res.clipboard = std::move(schem.value().clipboard);
    res.region_count = 1;
    return res;
}

io::Result<StructureImportResult> import_any_structure_file(const std::filesystem::path& path) {
    auto bytes = io::read_file_bytes(path);
    if (!bytes) return bytes.error();
    std::string fallback = io::path_to_utf8(path.stem());
    if (fallback.empty()) fallback = "Structure";
    return import_any_structure_bytes(bytes.value(), std::move(fallback));
}

} // namespace mmep::exporter
