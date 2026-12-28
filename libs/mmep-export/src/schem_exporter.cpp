// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/schem_exporter.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace mmep::exporter {
namespace {

std::string format_sponge_blockstate(const world::BlockState& st) {
    std::string out = st.id;
    if (!st.properties.empty()) {
        out.push_back('[');
        bool first = true;
        for (const auto& [k, v] : st.properties) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            out.append(k);
            out.push_back('=');
            out.append(v);
        }
        out.push_back(']');
    }
    return out;
}

void append_varint(nbt::ByteArray& out, std::uint32_t value) {
    while ((value & ~0x7FU) != 0U) {
        out.push_back(static_cast<std::int8_t>((value & 0x7FU) | 0x80U));
        value >>= 7U;
    }
    out.push_back(static_cast<std::int8_t>(value));
}

bool is_vanilla_id(std::string_view id) noexcept {
    return id.starts_with("minecraft:") || id.find(':') == std::string_view::npos;
}

} // namespace

io::Result<SchemExportStats> export_world_box_to_schem_v2(
    world::WorldSession& session,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const std::filesystem::path& schem_path,
    const SchemExportOptions& options) {
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const std::int64_t width  = static_cast<std::int64_t>(x1) - static_cast<std::int64_t>(x0) + 1;
    const std::int64_t height = static_cast<std::int64_t>(y1) - static_cast<std::int64_t>(y0) + 1;
    const std::int64_t length = static_cast<std::int64_t>(z1) - static_cast<std::int64_t>(z0) + 1;

    if (width <= 0 || height <= 0 || length <= 0) {
        return io::make_error("Empty schematic selection");
    }
    if (width > 32767 || height > 32767 || length > 32767) {
        return io::make_error("Schematic dimension exceeds Sponge v2 signed short limit (32767)");
    }
    constexpr std::int64_t kMaxSchemExportVolume = 64LL * 1024LL * 1024LL; // 64M blocks safety cap
    if (width > (kMaxSchemExportVolume / height) ||
        (width * height) > (kMaxSchemExportVolume / length)) {
        return io::make_error("Schematic volume exceeds 64M block safety limit");
    }
    const std::int64_t total_volume = width * height * length;

    // Pre-fetch chunks covering selection as shared_ptr (immune to LRU cache eviction)
    std::map<world::ChunkPos, std::shared_ptr<const world::ChunkData>> chunk_cache;
    std::int32_t detected_dv = session.world_data_version();

    for (std::int32_t cz = world::block_to_chunk(z0); cz <= world::block_to_chunk(z1); ++cz) {
        for (std::int32_t cx = world::block_to_chunk(x0); cx <= world::block_to_chunk(x1); ++cx) {
            auto c_res = session.get_chunk_shared(world::ChunkPos{cx, cz});
            if (!c_res) {
                return c_res.error();
            }
            if (c_res.value()) {
                if (detected_dv == 0 && c_res.value()->data_version > 0) {
                    detected_dv = c_res.value()->data_version;
                }
                chunk_cache.emplace(world::ChunkPos{cx, cz}, std::move(c_res.value()));
            }
        }
    }

    if (detected_dv == 0) {
        detected_dv = 3465; // Fallback 1.20.1 if world had no level.dat or loaded chunks
    }

    SchemExportStats stats;
    stats.width = static_cast<int>(width);
    stats.height = static_cast<int>(height);
    stats.length = static_cast<int>(length);
    stats.data_version = detected_dv;

    std::unordered_map<std::string, std::int32_t> palette_map;
    auto intern_palette = [&](const std::string& state_str) -> std::int32_t {
        if (auto it = palette_map.find(state_str); it != palette_map.end()) {
            return it->second;
        }
        const auto next_id = static_cast<std::int32_t>(palette_map.size());
        palette_map.emplace(state_str, next_id);
        return next_id;
    };

    const std::int32_t air_idx = intern_palette("minecraft:air");

    nbt::ByteArray block_data;
    block_data.reserve(static_cast<std::size_t>(total_volume));

    // Sponge v2 order: (y * length + z) * width + x
    for (std::int32_t wy = y0; wy <= y1; ++wy) {
        for (std::int32_t wz = z0; wz <= z1; ++wz) {
            const std::int32_t cz = world::block_to_chunk(wz);
            const int lz = world::block_local_in_section(wz);
            std::int32_t cached_cx = std::numeric_limits<std::int32_t>::min();
            const world::ChunkData* cur_chunk = nullptr;
            for (std::int32_t wx = x0; wx <= x1; ++wx) {
                const std::int32_t cx = world::block_to_chunk(wx);
                if (cx != cached_cx) {
                    cached_cx = cx;
                    auto it = chunk_cache.find(world::ChunkPos{cx, cz});
                    cur_chunk = (it != chunk_cache.end()) ? it->second.get() : nullptr;
                }
                if (cur_chunk == nullptr) {
                    append_varint(block_data, static_cast<std::uint32_t>(air_idx));
                    continue;
                }

                const auto sid = cur_chunk->get_block(world::block_local_in_section(wx), wy, lz);
                if (sid == world::kAirStateId) {
                    append_varint(block_data, static_cast<std::uint32_t>(air_idx));
                    continue;
                }

                const auto& st = session.block_interner().get(sid);
                if (options.vanilla_only && !is_vanilla_id(st.id)) {
                    ++stats.skipped_modded_blocks;
                    stats.skipped_modded_ids.insert(st.id);
                    append_varint(block_data, static_cast<std::uint32_t>(air_idx));
                    continue;
                }

                const std::int32_t pid = intern_palette(format_sponge_blockstate(st));
                append_varint(block_data, static_cast<std::uint32_t>(pid));
            }
        }
    }

    // Collect BlockEntities within selection bounds and convert to Sponge v2 local coordinates
    nbt::NbtList be_list;
    be_list.element_type = nbt::TagType::Compound;

    if (options.include_block_entities) {
        for (const auto& [cp, chunk] : chunk_cache) {
            (void)cp;
            for (const auto& raw_be : chunk->block_entities) {
                if (raw_be.pos.x < x0 || raw_be.pos.x > x1 ||
                    raw_be.pos.y < y0 || raw_be.pos.y > y1 ||
                    raw_be.pos.z < z0 || raw_be.pos.z > z1) {
                    continue;
                }
                if (options.vanilla_only && !is_vanilla_id(raw_be.id)) {
                    continue;
                }

                auto parsed = nbt::parse_nbt_raw(raw_be.raw_nbt);
                if (!parsed) {
                    continue;
                }
                const auto* src_comp = parsed.value().tag.as_compound();
                if (src_comp == nullptr) {
                    continue;
                }

                nbt::NbtCompound dst_be;
                dst_be.set("Id", nbt::NbtTag(raw_be.id));
                dst_be.set("Pos", nbt::NbtTag(nbt::IntArray{
                    raw_be.pos.x - x0,
                    raw_be.pos.y - y0,
                    raw_be.pos.z - z0
                }));

                for (const auto& [k, v] : src_comp->entries) {
                    if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id" || k == "Pos") {
                        continue;
                    }
                    dst_be.set(k, v);
                }

                be_list.items.push_back(nbt::NbtTag(std::move(dst_be)));
                ++stats.block_entities_exported;
            }
        }
    }

    // Keep TagType::Compound even when empty (matches Mine-imator & Sponge v2 spec strictly)
    be_list.element_type = nbt::TagType::Compound;

    // Assemble Palette compound
    nbt::NbtCompound palette_nbt;
    for (const auto& [state_str, pid] : palette_map) {
        palette_nbt.set(state_str, nbt::NbtTag(pid));
    }
    stats.palette_size = palette_map.size();

    nbt::NbtCompound metadata;
    metadata.set("Name", nbt::NbtTag(options.schematic_name));
    metadata.set("Author", nbt::NbtTag(std::string("MMEP")));
    metadata.set("WEOffsetX", nbt::NbtTag(static_cast<std::int32_t>(0)));
    metadata.set("WEOffsetY", nbt::NbtTag(static_cast<std::int32_t>(0)));
    metadata.set("WEOffsetZ", nbt::NbtTag(static_cast<std::int32_t>(0)));

    nbt::NbtCompound root;
    root.set("Version", nbt::NbtTag(static_cast<std::int32_t>(2)));
    root.set("DataVersion", nbt::NbtTag(detected_dv));
    root.set("Width", nbt::NbtTag(static_cast<std::int16_t>(width)));
    root.set("Height", nbt::NbtTag(static_cast<std::int16_t>(height)));
    root.set("Length", nbt::NbtTag(static_cast<std::int16_t>(length)));
    root.set("Offset", nbt::NbtTag(nbt::IntArray{x0, y0, z0}));
    root.set("Metadata", nbt::NbtTag(std::move(metadata)));
    root.set("PaletteMax", nbt::NbtTag(static_cast<std::int32_t>(palette_map.size())));
    root.set("Palette", nbt::NbtTag(std::move(palette_nbt)));
    root.set("BlockData", nbt::NbtTag(std::move(block_data)));
    root.set("BlockEntities", nbt::NbtTag(std::move(be_list)));

    if (options.include_biomes) {
        std::unordered_map<std::string, std::int32_t> biome_palette_map;
        auto intern_biome_palette = [&](const std::string& bid) -> std::int32_t {
            if (auto it = biome_palette_map.find(bid); it != biome_palette_map.end()) {
                return it->second;
            }
            const auto next_id = static_cast<std::int32_t>(biome_palette_map.size());
            biome_palette_map.emplace(bid, next_id);
            return next_id;
        };
        const std::int32_t default_biome_idx = intern_biome_palette("minecraft:plains");
        const std::int32_t sample_y = y0 + static_cast<std::int32_t>((y1 - y0) / 2);

        nbt::ByteArray biome_data;
        biome_data.reserve(static_cast<std::size_t>(width * length));
        // Sponge Schematic v2 2D BiomeData order: z * width + x
        for (std::int32_t wz = z0; wz <= z1; ++wz) {
            const std::int32_t cz = world::block_to_chunk(wz);
            const int lz = world::block_local_in_section(wz);
            std::int32_t cached_cx = std::numeric_limits<std::int32_t>::min();
            const world::ChunkData* cur_chunk = nullptr;
            for (std::int32_t wx = x0; wx <= x1; ++wx) {
                const std::int32_t cx = world::block_to_chunk(wx);
                if (cx != cached_cx) {
                    cached_cx = cx;
                    auto it = chunk_cache.find(world::ChunkPos{cx, cz});
                    cur_chunk = (it != chunk_cache.end()) ? it->second.get() : nullptr;
                }
                if (cur_chunk == nullptr) {
                    append_varint(biome_data, static_cast<std::uint32_t>(default_biome_idx));
                    continue;
                }
                const auto bid = cur_chunk->get_biome(world::block_local_in_section(wx), sample_y, lz);
                const std::string& bname = session.biome_interner().get(bid);
                if (bname.empty() || (options.vanilla_only && !is_vanilla_id(bname))) {
                    append_varint(biome_data, static_cast<std::uint32_t>(default_biome_idx));
                    continue;
                }
                const std::int32_t bpid = intern_biome_palette(bname);
                append_varint(biome_data, static_cast<std::uint32_t>(bpid));
            }
        }
        nbt::NbtCompound biome_palette_nbt;
        for (const auto& [bname, bpid] : biome_palette_map) {
            biome_palette_nbt.set(bname, nbt::NbtTag(bpid));
        }
        root.set("BiomePaletteMax", nbt::NbtTag(static_cast<std::int32_t>(biome_palette_map.size())));
        root.set("BiomePalette", nbt::NbtTag(std::move(biome_palette_nbt)));
        root.set("BiomeData", nbt::NbtTag(std::move(biome_data)));
    }

    nbt::WriteOptions wopt;
    wopt.compression = nbt::CompressionKind::Gzip;
    auto gzip_res = nbt::serialize_nbt(nbt::NamedTag{"Schematic", nbt::NbtTag(std::move(root))}, wopt);
    if (!gzip_res) {
        return gzip_res.error();
    }

    auto write_res = io::write_file_atomic_durable(schem_path, gzip_res.value());
    if (!write_res) {
        return write_res.error();
    }

    stats.file_bytes = gzip_res.value().size();
    return stats;
}

} // namespace mmep::exporter
