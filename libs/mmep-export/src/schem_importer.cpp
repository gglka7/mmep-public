// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/schem_importer.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mmep::exporter {
namespace {

constexpr std::int64_t kMaxSchemVolume = 256LL * 1024LL * 1024LL; // 256M blocks cap

io::Result<std::vector<std::uint32_t>> decode_varint_stream(
    const nbt::ByteArray& raw,
    std::size_t expected_count) {
    // Each varint requires at least 1 byte; reject truncated streams BEFORE reserving up to 1 GiB!
    if (raw.size() < expected_count) {
        return io::make_error(
            "Corrupt Sponge schematic: truncated varint stream (" +
            std::to_string(raw.size()) + " bytes < " + std::to_string(expected_count) + ")");
    }
    std::vector<std::uint32_t> out;
    out.reserve(expected_count);

    std::size_t pos = 0;
    while (pos < raw.size() && out.size() < expected_count) {
        std::uint32_t value = 0;
        unsigned int shift = 0;
        bool finished = false;
        while (pos < raw.size()) {
            const std::uint8_t byte = static_cast<std::uint8_t>(raw[pos++]);
            value |= static_cast<std::uint32_t>(byte & 0x7FU) << shift;
            if ((byte & 0x80U) == 0U) {
                finished = true;
                break;
            }
            shift += 7U;
            if (shift >= 35U) {
                return io::make_error("Corrupt Sponge schematic: varint overflow (> 5 bytes)");
            }
        }
        if (!finished) {
            return io::make_error("Corrupt Sponge schematic: truncated varint at end of stream");
        }
        out.push_back(value);
    }

    if (out.size() < expected_count) {
        return io::make_error(
            "Corrupt Sponge schematic: decoded " + std::to_string(out.size()) +
            " entries, expected " + std::to_string(expected_count));
    }
    return out;
}

std::optional<std::int32_t> read_int_like(const nbt::NbtCompound& comp, std::string_view key) noexcept {
    const auto* tag = comp.get(key);
    if (tag == nullptr) {
        return std::nullopt;
    }
    if (auto v = tag->as_int()) return *v;
    if (auto v = tag->as_short()) return static_cast<std::int32_t>(*v);
    if (auto v = tag->as_byte()) return static_cast<std::int32_t>(*v);
    return std::nullopt;
}

io::Result<SchemImportResult> decode_schem_nbt(
    const nbt::NamedTag& named,
    std::string fallback_name) {
    const auto* root = named.tag.as_compound();
    if (root == nullptr) {
        return io::make_error("Sponge schematic root is not an NBT Compound");
    }

    // Sponge v3 frequently wraps everything inside an outer unnamed compound with a "Schematic" child
    if (root->get("Version") == nullptr) {
        if (const auto* inner = root->get_compound("Schematic"); inner != nullptr) {
            root = inner;
        }
    }

    const int version = read_int_like(*root, "Version").value_or(2);
    if (version < 1 || version > 3) {
        return io::make_error("Unsupported Sponge schematic Version: " + std::to_string(version));
    }

    const auto opt_w = read_int_like(*root, "Width");
    const auto opt_h = read_int_like(*root, "Height");
    const auto opt_l = read_int_like(*root, "Length");
    if (!opt_w || !opt_h || !opt_l) {
        return io::make_error("Sponge schematic missing Width/Height/Length tags");
    }
    const std::int32_t width = *opt_w;
    const std::int32_t height = *opt_h;
    const std::int32_t length = *opt_l;
    if (width <= 0 || height <= 0 || length <= 0) {
        return io::make_error("Sponge schematic has non-positive dimensions");
    }
    const std::int64_t w64 = static_cast<std::int64_t>(width);
    const std::int64_t h64 = static_cast<std::int64_t>(height);
    const std::int64_t l64 = static_cast<std::int64_t>(length);
    if (w64 > kMaxSchemVolume || h64 > kMaxSchemVolume || l64 > kMaxSchemVolume ||
        w64 > (kMaxSchemVolume / h64)) {
        return io::make_error("Sponge schematic exceeds 256M block safety limit");
    }
    const std::int64_t wh64 = w64 * h64;
    if (wh64 > (kMaxSchemVolume / l64)) {
        return io::make_error("Sponge schematic exceeds 256M block safety limit");
    }
    const std::size_t volume = static_cast<std::size_t>(wh64 * l64);

    SchemImportResult res;
    res.schem_version = version;
    res.clipboard.width = width;
    res.clipboard.height = height;
    res.clipboard.length = length;
    res.clipboard.data_version = read_int_like(*root, "DataVersion").value_or(3465);
    res.clipboard.name = std::move(fallback_name);

    if (const auto* off_tag = root->get("Offset")) {
        if (const auto* arr = off_tag->as_int_array(); arr != nullptr && arr->size() >= 3) {
            res.clipboard.source_offset = world::BlockPos{(*arr)[0], (*arr)[1], (*arr)[2]};
        }
    }

    if (const auto* meta = root->get_compound("Metadata")) {
        if (const auto* nm = meta->get_string("Name"); nm != nullptr && !nm->empty()) {
            res.clipboard.name = *nm;
        }
        if (const auto* au = meta->get_string("Author"); au != nullptr && !au->empty()) {
            res.author = *au;
        }
    }

    // Locate block Palette, BlockData/Data, and BlockEntities for v1/v2 vs v3
    const nbt::NbtCompound* palette_comp = nullptr;
    const nbt::ByteArray* block_data_raw = nullptr;
    const nbt::IntArray* block_data_i32 = nullptr;
    const nbt::NbtList* be_list = nullptr;
    const nbt::NbtCompound* biome_palette_comp = nullptr;
    const nbt::ByteArray* biome_data_raw = nullptr;

    if (version == 3) {
        const auto* blocks_comp = root->get_compound("Blocks");
        if (blocks_comp == nullptr) {
            return io::make_error("Sponge v3 schematic missing 'Blocks' compound");
        }
        palette_comp = blocks_comp->get_compound("Palette");
        if (const auto* dt = blocks_comp->get("Data")) {
            block_data_raw = dt->as_byte_array();
            block_data_i32 = dt->as_int_array();
        }
        be_list = blocks_comp->get_list("BlockEntities");

        if (const auto* biomes_comp = root->get_compound("Biomes")) {
            biome_palette_comp = biomes_comp->get_compound("Palette");
            if (const auto* bdt = biomes_comp->get("Data")) {
                biome_data_raw = bdt->as_byte_array();
            }
        }
    } else {
        palette_comp = root->get_compound("Palette");
        if (const auto* dt = root->get("BlockData")) {
            block_data_raw = dt->as_byte_array();
            block_data_i32 = dt->as_int_array();
        }
        be_list = root->get_list("BlockEntities");
        if (be_list == nullptr) {
            be_list = root->get_list("TileEntities"); // Sponge v1 compatibility
        }
        biome_palette_comp = root->get_compound("BiomePalette");
        if (const auto* bdt = root->get("BiomeData")) {
            biome_data_raw = bdt->as_byte_array();
        }
    }

    if (palette_comp == nullptr || (block_data_raw == nullptr && block_data_i32 == nullptr)) {
        return io::make_error("Sponge schematic missing Palette or BlockData");
    }

    // Build normalized clipboard palette with index 0 guaranteed to be minecraft:air
    res.clipboard.palette.push_back(world::BlockState{"minecraft:air", {}, std::nullopt, false});
    std::unordered_map<std::uint32_t, std::uint32_t> schem_pid_to_clip_pid;
    std::uint32_t max_raw_pid = 0U;

    for (const auto& [state_str, val_tag] : palette_comp->entries) {
        const auto pid_opt = val_tag.as_int();
        if (!pid_opt || *pid_opt < 0) {
            continue;
        }
        auto parsed_st = world::parse_blockstate_string(state_str);
        if (!parsed_st) {
            continue;
        }
        const auto raw_pid = static_cast<std::uint32_t>(*pid_opt);
        max_raw_pid = std::max(max_raw_pid, raw_pid);
        if (parsed_st.value().is_air()) {
            schem_pid_to_clip_pid[raw_pid] = 0U;
        } else {
            const auto clip_pid = static_cast<std::uint32_t>(res.clipboard.palette.size());
            res.clipboard.palette.push_back(std::move(parsed_st.value()));
            schem_pid_to_clip_pid[raw_pid] = clip_pid;
        }
    }

    // Sponge v1 schematics exported by Mine-imator / older tools may store IntArray[volume]
    // (when PaletteMax > 256) or raw uint8_t ByteArray[volume] (when PaletteMax in [129..256]).
    std::vector<std::uint32_t> decoded_indices;
    if (block_data_i32 != nullptr) {
        if (block_data_i32->size() < volume) {
            return io::make_error("Corrupt Sponge schematic: IntArray BlockData shorter than volume");
        }
        decoded_indices.resize(volume);
        for (std::size_t i = 0; i < volume; ++i) {
            const std::int32_t v = (*block_data_i32)[i];
            decoded_indices[i] = (v >= 0) ? static_cast<std::uint32_t>(v) : 0U;
        }
    } else if (version == 1 && block_data_raw->size() == volume && max_raw_pid >= 128U && max_raw_pid <= 255U) {
        decoded_indices.resize(volume);
        for (std::size_t i = 0; i < volume; ++i) {
            decoded_indices[i] = static_cast<std::uint8_t>((*block_data_raw)[i]);
        }
    } else {
        auto decoded_blocks = decode_varint_stream(*block_data_raw, volume);
        if (!decoded_blocks) {
            return decoded_blocks.error();
        }
        decoded_indices = std::move(decoded_blocks.value());
    }

    res.clipboard.blocks.resize(volume, 0U);
    for (std::size_t i = 0; i < volume; ++i) {
        const std::uint32_t raw_pid = decoded_indices[i];
        if (auto it = schem_pid_to_clip_pid.find(raw_pid); it != schem_pid_to_clip_pid.end()) {
            res.clipboard.blocks[i] = it->second;
        } else {
            res.clipboard.blocks[i] = 0U;
        }
    }

    // Optional biomes (supports both v2 2D W*L column biomes and v3 3D W*H*L biomes)
    if (biome_palette_comp != nullptr && biome_data_raw != nullptr && !biome_data_raw->empty()) {
        res.clipboard.biome_palette.push_back("minecraft:plains");
        std::unordered_map<std::uint32_t, std::uint32_t> bmap;
        for (const auto& [bname, btag] : biome_palette_comp->entries) {
            if (auto pid = btag.as_int(); pid && *pid >= 0) {
                const auto clip_bpid = static_cast<std::uint32_t>(res.clipboard.biome_palette.size());
                res.clipboard.biome_palette.push_back(bname);
                bmap[static_cast<std::uint32_t>(*pid)] = clip_bpid;
            }
        }

        const std::size_t col_count = static_cast<std::size_t>(width) * static_cast<std::size_t>(length);
        if (biome_data_raw->size() >= volume) {
            if (auto b3d = decode_varint_stream(*biome_data_raw, volume); b3d.ok()) {
                res.clipboard.biomes.resize(volume, 0U);
                for (std::size_t i = 0; i < volume; ++i) {
                    if (auto it = bmap.find(b3d.value()[i]); it != bmap.end()) {
                        res.clipboard.biomes[i] = it->second;
                    }
                }
            }
        }
        if (res.clipboard.biomes.empty() && biome_data_raw->size() >= col_count) {
            if (auto b2d = decode_varint_stream(*biome_data_raw, col_count); b2d.ok()) {
                res.clipboard.biomes.resize(volume, 0U);
                for (std::int32_t y = 0; y < height; ++y) {
                    for (std::int32_t z = 0; z < length; ++z) {
                        for (std::int32_t x = 0; x < width; ++x) {
                            const std::size_t col_idx =
                                static_cast<std::size_t>(z) * static_cast<std::size_t>(width) +
                                static_cast<std::size_t>(x);
                            if (auto it = bmap.find(b2d.value()[col_idx]); it != bmap.end()) {
                                res.clipboard.biomes[res.clipboard.index(x, y, z)] = it->second;
                            }
                        }
                    }
                }
            }
        }
    }

    // Decode BlockEntities (v1/v2 flat tags and v3 nested "Data" compound)
    if (be_list != nullptr) {
        for (const auto& item : be_list->items) {
            const auto* comp = item.as_compound();
            if (comp == nullptr) {
                continue;
            }
            const auto* pos_tag = comp->get("Pos");
            if (pos_tag == nullptr) {
                continue;
            }
            const auto* pos_arr = pos_tag->as_int_array();
            if (pos_arr == nullptr || pos_arr->size() < 3) {
                continue;
            }
            const world::BlockPos lpos{(*pos_arr)[0], (*pos_arr)[1], (*pos_arr)[2]};
            if (lpos.x < 0 || lpos.x >= width ||
                lpos.y < 0 || lpos.y >= height ||
                lpos.z < 0 || lpos.z >= length) {
                continue;
            }

            std::string be_id;
            if (const auto* s = comp->get_string("Id")) {
                be_id = *s;
            } else if (const auto* s2 = comp->get_string("id")) {
                be_id = *s2;
            }
            if (be_id.empty()) {
                continue;
            }

            world::ClipboardBlockEntity cbe;
            cbe.local_pos = lpos;
            cbe.id = std::move(be_id);

            if (version == 3) {
                if (const auto* data_comp = comp->get_compound("Data")) {
                    for (const auto& [k, v] : data_comp->entries) {
                        if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id" || k == "Pos") {
                            continue;
                        }
                        cbe.data.set(k, v);
                    }
                }
            } else {
                for (const auto& [k, v] : comp->entries) {
                    if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id" || k == "Pos") {
                        continue;
                    }
                    cbe.data.set(k, v);
                }
            }

            res.clipboard.block_entities.push_back(std::move(cbe));
        }
    }

    return res;
}

} // namespace

io::Result<SchemImportResult> import_schem_nbt(
    const nbt::NamedTag& named,
    std::string fallback_name) {
    return decode_schem_nbt(named, std::move(fallback_name));
}

io::Result<SchemImportResult> import_schem_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name) {
    auto parsed = nbt::parse_nbt_auto(bytes);
    if (!parsed) {
        return parsed.error();
    }
    return decode_schem_nbt(parsed.value(), std::move(fallback_name));
}

io::Result<SchemImportResult> import_schem_file(const std::filesystem::path& path) {
    auto bytes = io::read_file_bytes(path);
    if (!bytes) {
        return bytes.error();
    }
    std::string fallback = io::path_to_utf8(path.stem());
    if (fallback.empty()) {
        fallback = "Schematic";
    }
    return import_schem_bytes(bytes.value(), std::move(fallback));
}

} // namespace mmep::exporter
