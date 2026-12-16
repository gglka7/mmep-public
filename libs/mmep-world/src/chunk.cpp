// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/chunk.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/palette_codec.hpp"
#include <algorithm>
#include <utility>

namespace mmep::world {
namespace {

io::Result<BlockState> decode_palette_entry(const nbt::NbtTag& entry, PaletteSchema& schema) {
    BlockState st;
    st.raw_palette_nbt = entry;

    if (const auto* compact_id = entry.as_string()) {
        st.id = *compact_id;
        st.compact_string_form = true;
        schema = PaletteSchema::ModernIdProperties;
        return st;
    }
    const auto* comp = entry.as_compound();
    if (!comp) return io::make_error("Block palette entry must be Compound or String");

    if (const auto* wrapped_id = comp->get_string("")) {
        st.id = *wrapped_id;
        st.compact_string_form = true;
        schema = PaletteSchema::ModernIdProperties;
        return st;
    }
    if (const auto* modern_id = comp->get_string("id")) {
        st.id = *modern_id;
        schema = PaletteSchema::ModernIdProperties;
        if (const auto* props = comp->get_compound("properties")) {
            for (const auto& [k, v] : props->entries) {
                if (const auto* s = v.as_string()) st.properties.emplace(k, *s);
            }
        }
        return st;
    }
    if (const auto* legacy_name = comp->get_string("Name")) {
        st.id = *legacy_name;
        if (const auto* props = comp->get_compound("Properties")) {
            for (const auto& [k, v] : props->entries) {
                if (const auto* s = v.as_string()) st.properties.emplace(k, *s);
            }
        }
        return st;
    }
    return io::make_error("Block palette entry missing both 'Name' and 'id'");
}

nbt::NbtTag encode_palette_entry(const BlockState& st, PaletteSchema schema) {
    if (st.raw_palette_nbt.has_value()) {
        if (schema == PaletteSchema::ModernIdProperties) {
            if (st.raw_palette_nbt->as_string()) return *st.raw_palette_nbt;
            if (const auto* c = st.raw_palette_nbt->as_compound(); c && (c->contains("id") || c->contains(""))) {
                return *st.raw_palette_nbt;
            }
        } else {
            if (const auto* c = st.raw_palette_nbt->as_compound(); c && c->contains("Name")) return *st.raw_palette_nbt;
        }
    }
    if (schema == PaletteSchema::ModernIdProperties) {
        if (st.compact_string_form && st.properties.empty()) return nbt::NbtTag(st.id);
        nbt::NbtCompound c;
        c.set("id", nbt::NbtTag(st.id));
        if (!st.properties.empty()) {
            nbt::NbtCompound props;
            for (const auto& [k, v] : st.properties) props.set(k, nbt::NbtTag(v));
            c.set("properties", nbt::NbtTag(std::move(props)));
        }
        return nbt::NbtTag(std::move(c));
    }
    nbt::NbtCompound c;
    c.set("Name", nbt::NbtTag(st.id));
    if (!st.properties.empty()) {
        nbt::NbtCompound props;
        for (const auto& [k, v] : st.properties) props.set(k, nbt::NbtTag(v));
        c.set("Properties", nbt::NbtTag(std::move(props)));
    }
    return nbt::NbtTag(std::move(c));
}

} // namespace

RuntimeStateId ChunkData::get_block(int lx, int world_y, int lz) const noexcept {
    const std::int32_t sy = block_to_section_y(world_y);
    if (sy < -128 || sy > 127) return kAirStateId;
    auto it = sections.find(static_cast<std::int8_t>(sy));
    if (it == sections.end() || !it->second) return kAirStateId;
    return it->second->get_block(lx, block_local_in_section(world_y), lz);
}

void ChunkData::set_block(int lx, int world_y, int lz, RuntimeStateId state) {
    const std::int32_t sy = block_to_section_y(world_y);
    if (sy < -128 || sy > 127) return;
    const auto sy8 = static_cast<std::int8_t>(sy);
    auto it = sections.find(sy8);
    std::shared_ptr<ChunkSection> sec;
    if (it == sections.end() || !it->second) {
        if (state == kAirStateId) return;
        sec = std::make_shared<ChunkSection>();
        sec->fill_biomes(kDefaultBiomeId, default_biome_resolution);
    } else {
        if (it->second->get_block(lx, block_local_in_section(world_y), lz) == state) return;
        sec = it->second->clone_mutable();
    }
    sec->set_block(lx, block_local_in_section(world_y), lz, state);
    sections[sy8] = std::move(sec);
    dirty = true;
    ++edit_revision;
    if (lx == 0)  border_dirty_mask |= kChunkBorderWest;
    if (lx == 15) border_dirty_mask |= kChunkBorderEast;
    if (lz == 0)  border_dirty_mask |= kChunkBorderNorth;
    if (lz == 15) border_dirty_mask |= kChunkBorderSouth;
    remove_scheduled_ticks_at(BlockPos{pos.x * 16 + lx, world_y, pos.z * 16 + lz});
}

BiomeId ChunkData::get_biome(int lx, int world_y, int lz) const noexcept {
    const std::int32_t sy = block_to_section_y(world_y);
    if (sy < -128 || sy > 127) return kDefaultBiomeId;
    auto it = sections.find(static_cast<std::int8_t>(sy));
    if (it == sections.end() || !it->second) return kDefaultBiomeId;
    return it->second->get_biome(lx, block_local_in_section(world_y), lz);
}

void ChunkData::set_biome(int lx, int world_y, int lz, BiomeId biome) {
    const std::int32_t sy = block_to_section_y(world_y);
    if (sy < -128 || sy > 127) return;
    const auto sy8 = static_cast<std::int8_t>(sy);
    auto it = sections.find(sy8);
    std::shared_ptr<ChunkSection> sec;
    if (it == sections.end() || !it->second) {
        sec = std::make_shared<ChunkSection>();
        sec->fill_biomes(biome, default_biome_resolution);
    } else {
        sec = it->second->clone_mutable();
        sec->set_biome(lx, block_local_in_section(world_y), lz, biome);
    }
    sections[sy8] = std::move(sec);
    dirty = true;
    ++edit_revision;
}

bool ChunkData::remove_block_entity_at(BlockPos target) {
    const auto prev = block_entities.size();
    std::erase_if(block_entities, [target](const RawBlockEntity& be) { return be.pos == target; });
    if (block_entities.size() != prev) { dirty = true; ++edit_revision; return true; }
    return false;
}

std::size_t ChunkData::remove_scheduled_ticks_at(BlockPos target) {
    return remove_scheduled_ticks_in_box(target, target);
}

std::size_t ChunkData::remove_scheduled_ticks_in_box(BlockPos min_pos, BlockPos max_pos) {
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    std::size_t removed = 0;
    for (const char* key : {"block_ticks", "fluid_ticks", "TileTicks", "LiquidTicks"}) {
        auto* tag = passthrough_root.get(key);
        auto* lst = tag ? tag->as_list() : nullptr;
        if (lst == nullptr || lst->items.empty()) {
            continue;
        }
        const std::size_t before = lst->items.size();
        std::erase_if(lst->items, [&](const nbt::NbtTag& item) {
            const auto* c = item.as_compound();
            if (!c) return false;
            const auto tx = c->get_int("x");
            const auto ty = c->get_int("y");
            const auto tz = c->get_int("z");
            if (!tx || !ty || !tz) return false;
            return *tx >= x0 && *tx <= x1 && *ty >= y0 && *ty <= y1 && *tz >= z0 && *tz <= z1;
        });
        removed += (before - lst->items.size());
    }
    return removed;
}

ChunkData::LocalEditResult ChunkData::fill_local_box(
    int lx0,
    int lx1,
    std::int32_t y0,
    std::int32_t y1,
    int lz0,
    int lz1,
    RuntimeStateId state) {
    LocalEditResult res{};
    lx0 = std::clamp(lx0, 0, 15);
    lx1 = std::clamp(lx1, 0, 15);
    lz0 = std::clamp(lz0, 0, 15);
    lz1 = std::clamp(lz1, 0, 15);
    if (lx0 > lx1 || lz0 > lz1 || y0 > y1) {
        return res;
    }

    const std::int32_t sy_min = std::clamp(block_to_section_y(y0), -128, 127);
    const std::int32_t sy_max = std::clamp(block_to_section_y(y1), -128, 127);
    const bool full_xz = (lx0 == 0 && lx1 == 15 && lz0 == 0 && lz1 == 15);

    for (std::int32_t sy = sy_min; sy <= sy_max; ++sy) {
        const std::int32_t sec_base_y = sy * 16;
        const int ly0 = std::max<int>(0, static_cast<int>(y0 - sec_base_y));
        const int ly1 = std::min<int>(15, static_cast<int>(y1 - sec_base_y));
        if (ly0 > ly1) {
            continue;
        }
        const bool full_sec = full_xz && (ly0 == 0 && ly1 == 15);
        const auto sy8 = static_cast<std::int8_t>(sy);

        auto it = sections.find(sy8);
        if (it == sections.end() || !it->second) {
            if (state == kAirStateId) {
                continue;
            }
            auto sec = std::make_shared<ChunkSection>();
            sec->fill_biomes(kDefaultBiomeId, default_biome_resolution);
            if (full_sec) {
                sec->fill_blocks(state);
                res.blocks_changed += ChunkSection::kBlockCount;
            } else {
                for (int ly = ly0; ly <= ly1; ++ly) {
                    for (int lz = lz0; lz <= lz1; ++lz) {
                        for (int lx = lx0; lx <= lx1; ++lx) {
                            sec->set_block(lx, ly, lz, state);
                            ++res.blocks_changed;
                        }
                    }
                }
            }
            sections[sy8] = std::move(sec);
            dirty = true;
            continue;
        }

        const ChunkSection& cur = *it->second;
        if (cur.is_uniform_blocks()) {
            const RuntimeStateId only = cur.block_palette().empty() ? kAirStateId : cur.block_palette()[0];
            if (only == state) {
                continue;
            }
        }

        if (full_sec) {
            std::size_t changed_here = 0;
            if (cur.is_uniform_blocks()) {
                changed_here = ChunkSection::kBlockCount;
            } else {
                for (int ly = 0; ly < 16; ++ly) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            if (cur.get_block(lx, ly, lz) != state) {
                                ++changed_here;
                            }
                        }
                    }
                }
            }
            if (changed_here > 0) {
                auto mut = cur.clone_mutable();
                mut->fill_blocks(state);
                sections[sy8] = std::move(mut);
                res.blocks_changed += changed_here;
                dirty = true;
            }
            continue;
        }

        std::shared_ptr<ChunkSection> mut;
        for (int ly = ly0; ly <= ly1; ++ly) {
            for (int lz = lz0; lz <= lz1; ++lz) {
                for (int lx = lx0; lx <= lx1; ++lx) {
                    if (cur.get_block(lx, ly, lz) == state) {
                        continue;
                    }
                    if (!mut) {
                        mut = cur.clone_mutable();
                    }
                    mut->set_block(lx, ly, lz, state);
                    ++res.blocks_changed;
                }
            }
        }
        if (mut) {
            sections[sy8] = std::move(mut);
            dirty = true;
        }
    }

    if (res.blocks_changed > 0) {
        ++edit_revision;
        if (lx0 == 0)  border_dirty_mask |= kChunkBorderWest;
        if (lx1 == 15) border_dirty_mask |= kChunkBorderEast;
        if (lz0 == 0)  border_dirty_mask |= kChunkBorderNorth;
        if (lz1 == 15) border_dirty_mask |= kChunkBorderSouth;
        const std::int32_t wx0 = pos.x * 16 + lx0;
        const std::int32_t wx1 = pos.x * 16 + lx1;
        const std::int32_t wz0 = pos.z * 16 + lz0;
        const std::int32_t wz1 = pos.z * 16 + lz1;
        remove_scheduled_ticks_in_box(BlockPos{wx0, y0, wz0}, BlockPos{wx1, y1, wz1});
        if (!block_entities.empty()) {
            const std::size_t before_be = block_entities.size();
            std::erase_if(block_entities, [&](const RawBlockEntity& be) {
                return be.pos.x >= wx0 && be.pos.x <= wx1 &&
                       be.pos.y >= y0 && be.pos.y <= y1 &&
                       be.pos.z >= wz0 && be.pos.z <= wz1;
            });
            res.block_entities_removed = before_be - block_entities.size();
        }
    }
    return res;
}

ChunkData::LocalEditResult ChunkData::replace_local_box(
    int lx0,
    int lx1,
    std::int32_t y0,
    std::int32_t y1,
    int lz0,
    int lz1,
    const std::function<bool(RuntimeStateId)>& match_pred,
    RuntimeStateId to_state) {
    LocalEditResult res{};
    lx0 = std::clamp(lx0, 0, 15);
    lx1 = std::clamp(lx1, 0, 15);
    lz0 = std::clamp(lz0, 0, 15);
    lz1 = std::clamp(lz1, 0, 15);
    if (lx0 > lx1 || lz0 > lz1 || y0 > y1 || !match_pred) {
        return res;
    }

    const bool air_matches = (to_state != kAirStateId) && match_pred(kAirStateId);
    const std::int32_t sy_min = std::clamp(block_to_section_y(y0), -128, 127);
    const std::int32_t sy_max = std::clamp(block_to_section_y(y1), -128, 127);
    const bool full_xz = (lx0 == 0 && lx1 == 15 && lz0 == 0 && lz1 == 15);

    std::vector<BlockPos> removed_be_positions;

    for (std::int32_t sy = sy_min; sy <= sy_max; ++sy) {
        const std::int32_t sec_base_y = sy * 16;
        const int ly0 = std::max<int>(0, static_cast<int>(y0 - sec_base_y));
        const int ly1 = std::min<int>(15, static_cast<int>(y1 - sec_base_y));
        if (ly0 > ly1) {
            continue;
        }
        const bool full_sec = full_xz && (ly0 == 0 && ly1 == 15);
        const auto sy8 = static_cast<std::int8_t>(sy);

        auto it = sections.find(sy8);
        if (it == sections.end() || !it->second) {
            if (!air_matches) {
                continue;
            }
            auto sec = std::make_shared<ChunkSection>();
            sec->fill_biomes(kDefaultBiomeId, default_biome_resolution);
            if (full_sec) {
                sec->fill_blocks(to_state);
                res.blocks_changed += ChunkSection::kBlockCount;
            } else {
                for (int ly = ly0; ly <= ly1; ++ly) {
                    for (int lz = lz0; lz <= lz1; ++lz) {
                        for (int lx = lx0; lx <= lx1; ++lx) {
                            sec->set_block(lx, ly, lz, to_state);
                            ++res.blocks_changed;
                        }
                    }
                }
            }
            sections[sy8] = std::move(sec);
            dirty = true;
            continue;
        }

        const ChunkSection& cur = *it->second;
        // O(palette_size) pre-check: skip entire 4096-block section immediately if no state in palette matches!
        const auto& pal = cur.block_palette();
        bool any_match = false;
        bool all_match = !pal.empty();
        for (RuntimeStateId sid : pal) {
            const bool m = (sid != to_state) && match_pred(sid);
            if (m) {
                any_match = true;
            } else if (sid != to_state) {
                all_match = false;
            }
        }
        if (!any_match) {
            continue;
        }

        if (full_sec && cur.is_uniform_blocks()) {
            auto mut = cur.clone_mutable();
            mut->fill_blocks(to_state);
            sections[sy8] = std::move(mut);
            res.blocks_changed += ChunkSection::kBlockCount;
            dirty = true;
            if (!block_entities.empty()) {
                const std::int32_t wx0 = pos.x * 16;
                const std::int32_t wz0 = pos.z * 16;
                const std::size_t before_be = block_entities.size();
                std::erase_if(block_entities, [&](const RawBlockEntity& be) {
                    return be.pos.x >= wx0 && be.pos.x <= wx0 + 15 &&
                           be.pos.y >= sec_base_y && be.pos.y <= sec_base_y + 15 &&
                           be.pos.z >= wz0 && be.pos.z <= wz0 + 15;
                });
                res.block_entities_removed += (before_be - block_entities.size());
            }
            continue;
        }

        if (full_sec && all_match) {
            std::size_t changed_here = 0;
            for (int ly = 0; ly < 16; ++ly) {
                for (int lz = 0; lz < 16; ++lz) {
                    for (int lx = 0; lx < 16; ++lx) {
                        if (cur.get_block(lx, ly, lz) != to_state) {
                            ++changed_here;
                        }
                    }
                }
            }
            if (changed_here > 0) {
                auto mut = cur.clone_mutable();
                mut->fill_blocks(to_state);
                sections[sy8] = std::move(mut);
                res.blocks_changed += changed_here;
                dirty = true;
                if (!block_entities.empty()) {
                    const std::int32_t wx0 = pos.x * 16;
                    const std::int32_t wz0 = pos.z * 16;
                    const std::size_t before_be = block_entities.size();
                    std::erase_if(block_entities, [&](const RawBlockEntity& be) {
                        return be.pos.x >= wx0 && be.pos.x <= wx0 + 15 &&
                               be.pos.y >= sec_base_y && be.pos.y <= sec_base_y + 15 &&
                               be.pos.z >= wz0 && be.pos.z <= wz0 + 15;
                    });
                    res.block_entities_removed += (before_be - block_entities.size());
                }
            }
            continue;
        }

        std::shared_ptr<ChunkSection> mut;
        const bool track_be = !block_entities.empty();
        for (int ly = ly0; ly <= ly1; ++ly) {
            const std::int32_t wy = sec_base_y + ly;
            for (int lz = lz0; lz <= lz1; ++lz) {
                for (int lx = lx0; lx <= lx1; ++lx) {
                    const RuntimeStateId old_sid = cur.get_block(lx, ly, lz);
                    if (old_sid == to_state || !match_pred(old_sid)) {
                        continue;
                    }
                    if (!mut) {
                        mut = cur.clone_mutable();
                    }
                    mut->set_block(lx, ly, lz, to_state);
                    ++res.blocks_changed;
                    if (track_be) {
                        removed_be_positions.push_back(BlockPos{pos.x * 16 + lx, wy, pos.z * 16 + lz});
                    }
                }
            }
        }
        if (mut) {
            sections[sy8] = std::move(mut);
            dirty = true;
        }
    }

    if (res.blocks_changed > 0) {
        ++edit_revision;
        if (lx0 == 0)  border_dirty_mask |= kChunkBorderWest;
        if (lx1 == 15) border_dirty_mask |= kChunkBorderEast;
        if (lz0 == 0)  border_dirty_mask |= kChunkBorderNorth;
        if (lz1 == 15) border_dirty_mask |= kChunkBorderSouth;
        remove_scheduled_ticks_in_box(
            BlockPos{pos.x * 16 + lx0, y0, pos.z * 16 + lz0},
            BlockPos{pos.x * 16 + lx1, y1, pos.z * 16 + lz1});
    }
    if (!removed_be_positions.empty() && !block_entities.empty()) {
        std::sort(removed_be_positions.begin(), removed_be_positions.end());
        const std::size_t before_be = block_entities.size();
        std::erase_if(block_entities, [&](const RawBlockEntity& be) {
            return std::binary_search(removed_be_positions.begin(), removed_be_positions.end(), be.pos);
        });
        res.block_entities_removed += (before_be - block_entities.size());
    }
    return res;
}

std::size_t ChunkData::fill_biome_local_box(
    int lx0,
    int lx1,
    std::int32_t y0,
    std::int32_t y1,
    int lz0,
    int lz1,
    BiomeId biome) {
    lx0 = std::clamp(lx0, 0, 15);
    lx1 = std::clamp(lx1, 0, 15);
    lz0 = std::clamp(lz0, 0, 15);
    lz1 = std::clamp(lz1, 0, 15);
    if (lx0 > lx1 || lz0 > lz1 || y0 > y1) {
        return 0;
    }

    const std::int32_t sy_min = std::clamp(block_to_section_y(y0), -128, 127);
    const std::int32_t sy_max = std::clamp(block_to_section_y(y1), -128, 127);
    const bool full_xz = (lx0 == 0 && lx1 == 15 && lz0 == 0 && lz1 == 15);
    std::size_t changed = 0;

    for (std::int32_t sy = sy_min; sy <= sy_max; ++sy) {
        const std::int32_t sec_base_y = sy * 16;
        const int ly0 = std::max<int>(0, static_cast<int>(y0 - sec_base_y));
        const int ly1 = std::min<int>(15, static_cast<int>(y1 - sec_base_y));
        if (ly0 > ly1) {
            continue;
        }
        const bool full_sec = full_xz && (ly0 == 0 && ly1 == 15);
        const auto sy8 = static_cast<std::int8_t>(sy);

        auto it = sections.find(sy8);
        if (it == sections.end() || !it->second) {
            continue;
        }

        const ChunkSection& cur = *it->second;
        if (cur.biome_palette().size() == 1 && cur.biome_palette()[0] == biome) {
            continue;
        }

        if (full_sec) {
            auto mut = cur.clone_mutable();
            mut->fill_biomes(biome, cur.biome_resolution());
            sections[sy8] = std::move(mut);
            changed += ChunkSection::kBlockCount;
            dirty = true;
            continue;
        }

        std::shared_ptr<ChunkSection> mut;
        const int step = (cur.biome_resolution() == BiomeResolution::Grid4x4x4) ? 4 : 1;
        for (int ly = ly0; ly <= ly1; ly += step) {
            for (int lz = lz0; lz <= lz1; lz += step) {
                for (int lx = lx0; lx <= lx1; lx += step) {
                    if (cur.get_biome(lx, ly, lz) == biome) {
                        continue;
                    }
                    if (!mut) {
                        mut = cur.clone_mutable();
                    }
                    mut->set_biome(lx, ly, lz, biome);
                    changed += static_cast<std::size_t>(step * step * step);
                }
            }
        }
        if (mut) {
            sections[sy8] = std::move(mut);
            dirty = true;
        }
    }
    if (changed > 0) {
        ++edit_revision;
    }
    return changed;
}

std::size_t ChunkData::approximate_memory_bytes() const noexcept {
    std::size_t total = sizeof(ChunkData);
    for (const auto& [sy, sec] : sections) { (void)sy; if (sec) total += sec->approximate_memory_bytes(); }
    for (const auto& be : block_entities) total += sizeof(RawBlockEntity) + be.id.capacity() + be.raw_nbt.capacity();
    return total;
}

io::Result<ChunkData> decode_chunk_nbt(
    const nbt::NamedTag& root,
    BlockStateInterner& block_interner,
    BiomeInterner& biome_interner,
    std::uint8_t source_compression_id) {
    const auto* comp = root.tag.as_compound();
    if (!comp) return io::make_error("Chunk NBT root is not Compound");

    const auto dv = comp->get_int("DataVersion");
    if (!dv || *dv < kMinTier1DataVersion) return io::make_error("Chunk DataVersion outside Tier 1 (1.18+)");

    ChunkData chunk;
    chunk.data_version = *dv;
    chunk.source_compression_id = source_compression_id;
    chunk.read_only_warning = (*dv > kMaxVerifiedDataVersion);
    if (*dv >= kMinPerBlockBiomeDataVersion) {
        chunk.default_biome_resolution = BiomeResolution::PerBlock16x16x16;
    }
    chunk.pos.x = comp->get_int("xPos").value_or(0);
    chunk.pos.z = comp->get_int("zPos").value_or(0);
    chunk.y_pos = comp->get_int("yPos").value_or(-4);
    if (const auto* st = comp->get_string("Status")) {
        chunk.status = *st;
    } else if (const auto* st_low = comp->get_string("status")) {
        chunk.status = *st_low;
    }

    for (const auto& [k, v] : comp->entries) {
        if (k != "sections" && k != "block_entities") chunk.passthrough_root.set(k, v);
    }

    if (const auto* sec_list = comp->get_list("sections")) {
        for (const auto& item : sec_list->items) {
            const auto* sec_nbt = item.as_compound();
            if (!sec_nbt) return io::make_error("Section entry is not Compound");
            const auto y_opt = sec_nbt->get_byte("Y");
            if (!y_opt) return io::make_error("Section missing byte Y");

            auto sec = std::make_shared<ChunkSection>();
            sec->set_has_block_states(false);
            sec->set_has_biomes(false);
            for (const auto& [sk, sv] : sec_nbt->entries) {
                if (sk != "Y" && sk != "block_states" && sk != "biomes") sec->passthrough_nbt().set(sk, sv);
            }

            if (const auto* bs = sec_nbt->get_compound("block_states")) {
                const auto* pal_list = bs->get_list("palette");
                if (!pal_list || pal_list->empty()) return io::make_error("Missing block_states palette");
                std::vector<RuntimeStateId> palette;
                palette.reserve(pal_list->size());
                for (const auto& p : pal_list->items) {
                    auto dec = decode_palette_entry(p, chunk.palette_schema);
                    if (!dec) return dec.error();
                    palette.push_back(block_interner.intern(std::move(dec.value())));
                }
                std::vector<std::uint16_t> indices;
                if (palette.size() > 1) {
                    const auto* dt = bs->get("data");
                    const auto* longs = dt ? dt->as_long_array() : nullptr;
                    if (!longs) return io::make_error("block_states palette > 1 missing data");
                    auto unp = unpack_palette_indices(*longs, ChunkSection::kBlockCount, palette.size(), 4);
                    if (!unp) return unp.error();
                    indices = std::move(unp.value());
                }
                sec->load_blocks_from_palette(std::move(palette), indices);
            }

            if (const auto* bm = sec_nbt->get_compound("biomes")) {
                const auto* pal_list = bm->get_list("palette");
                if (!pal_list || pal_list->empty()) return io::make_error("Missing biomes palette");
                std::vector<BiomeId> palette;
                palette.reserve(pal_list->size());
                for (const auto& p : pal_list->items) {
                    const auto* bname = p.as_string();
                    if (!bname) return io::make_error("Biome palette entry not String");
                    palette.push_back(biome_interner.intern(*bname));
                }
                BiomeResolution res = chunk.default_biome_resolution;
                std::vector<std::uint16_t> indices;
                if (palette.size() > 1) {
                    const auto* dt = bm->get("data");
                    const auto* longs = dt ? dt->as_long_array() : nullptr;
                    if (!longs) return io::make_error("biomes palette > 1 missing data");
                    const int bits = compute_palette_bits(palette.size(), 1);
                    const std::size_t l4 = compute_packed_long_count(ChunkSection::kBiome4x4x4Count, bits);
                    const std::size_t l16 = compute_packed_long_count(ChunkSection::kBlockCount, bits);
                    if (longs->size() >= l16) {
                        res = BiomeResolution::PerBlock16x16x16;
                        chunk.default_biome_resolution = BiomeResolution::PerBlock16x16x16;
                        auto unp = unpack_palette_indices(*longs, ChunkSection::kBlockCount, palette.size(), 1);
                        if (!unp) return unp.error();
                        indices = std::move(unp.value());
                    } else if (longs->size() >= l4) {
                        res = BiomeResolution::Grid4x4x4;
                        auto unp = unpack_palette_indices(*longs, ChunkSection::kBiome4x4x4Count, palette.size(), 1);
                        if (!unp) return unp.error();
                        indices = std::move(unp.value());
                    } else {
                        return io::make_error("biomes data LongArray too short");
                    }
                }
                sec->load_biomes_from_palette(res, std::move(palette), indices);
            }
            chunk.sections.emplace(*y_opt, std::move(sec));
        }
    }

    if (const auto* be_list = comp->get_list("block_entities")) {
        chunk.block_entities.reserve(be_list->size());
        for (const auto& item : be_list->items) {
            const auto* be = item.as_compound();
            if (!be) continue;
            RawBlockEntity raw;
            raw.pos = BlockPos{be->get_int("x").value_or(0), be->get_int("y").value_or(0), be->get_int("z").value_or(0)};
            if (const auto* id_str = be->get_string("id")) raw.id = *id_str;
            auto bytes = nbt::serialize_nbt(nbt::NamedTag{"", item});
            if (!bytes) return bytes.error();
            raw.raw_nbt = std::move(bytes.value());
            chunk.block_entities.push_back(std::move(raw));
        }
    }
    return chunk;
}

io::Result<nbt::NamedTag> encode_chunk_nbt(
    const ChunkData& chunk,
    const BlockStateInterner& block_interner,
    const BiomeInterner& biome_interner) {
    nbt::NbtCompound root = chunk.passthrough_root;
    root.set("DataVersion", nbt::NbtTag(chunk.data_version));
    root.set("xPos", nbt::NbtTag(chunk.pos.x));
    root.set("zPos", nbt::NbtTag(chunk.pos.z));
    root.set("yPos", nbt::NbtTag(chunk.y_pos));

    const bool invalidate_light = chunk.dirty || chunk.light_invalidation_only;
    if (chunk.dirty) {
        root.entries.erase("Heightmaps");
    }
    if (invalidate_light) {
        root.set("isLightOn", nbt::NbtTag(static_cast<std::int8_t>(0)));
    }

    nbt::NbtList sec_list;
    sec_list.element_type = nbt::TagType::Compound;
    sec_list.items.reserve(chunk.sections.size());
    for (const auto& [sy, sec_ptr] : chunk.sections) {
        if (!sec_ptr) continue;
        const ChunkSection& sec = *sec_ptr;
        nbt::NbtCompound sec_nbt = sec.passthrough_nbt();
        if (invalidate_light) {
            // Strip stale 2048-byte lighting nibble arrays so Minecraft recomputes lighting cleanly
            sec_nbt.entries.erase("BlockLight");
            sec_nbt.entries.erase("SkyLight");
        }
        sec_nbt.set("Y", nbt::NbtTag(sy));

        if (sec.has_block_states()) {
            nbt::NbtCompound bs;
            nbt::NbtList pal_list;
            const auto& pal = sec.block_palette();
            pal_list.items.reserve(pal.size());
            bool any_comp = false;
            for (RuntimeStateId sid : pal) {
                auto e = encode_palette_entry(block_interner.get(sid), chunk.palette_schema);
                if (e.type() == nbt::TagType::Compound) any_comp = true;
                pal_list.items.push_back(std::move(e));
            }
            if (any_comp) {
                pal_list.element_type = nbt::TagType::Compound;
                for (auto& e : pal_list.items) {
                    if (const auto* s = e.as_string()) {
                        nbt::NbtCompound promoted;
                        promoted.set("", nbt::NbtTag(*s));
                        e = nbt::NbtTag(std::move(promoted));
                    }
                }
            } else if (!pal_list.items.empty()) {
                pal_list.element_type = pal_list.items.front().type();
            }
            bs.set("palette", nbt::NbtTag(std::move(pal_list)));
            if (pal.size() > 1) {
                auto packed = pack_palette_indices(sec.export_block_indices(), pal.size(), 4);
                if (!packed) return packed.error();
                bs.set("data", nbt::NbtTag(std::move(packed.value())));
            }
            sec_nbt.set("block_states", nbt::NbtTag(std::move(bs)));
        }

        if (sec.has_biomes()) {
            nbt::NbtCompound bm;
            nbt::NbtList pal_list;
            pal_list.element_type = nbt::TagType::String;
            const auto& bpal = sec.biome_palette();
            pal_list.items.reserve(bpal.size());
            for (BiomeId bid : bpal) pal_list.items.push_back(nbt::NbtTag(biome_interner.get(bid)));
            bm.set("palette", nbt::NbtTag(std::move(pal_list)));
            if (bpal.size() > 1) {
                std::vector<std::uint16_t> indices = sec.export_biome_indices();
                // DataVersion guard: never emit 16x16x16 (4096) biome storage into pre-26.4 chunks
                // (which causes Minecraft ChunkMap.handleChunkLoadFailure to regenerate the chunk),
                // and upsample 4x4x4 to 16x16x16 when chunk schema requires per-block biomes!
                const bool target_per_block =
                    (chunk.data_version >= kMinPerBlockBiomeDataVersion)
                        ? (chunk.default_biome_resolution == BiomeResolution::PerBlock16x16x16 ||
                           sec.biome_resolution() == BiomeResolution::PerBlock16x16x16)
                        : false;
                if (!target_per_block && indices.size() == ChunkSection::kBlockCount) {
                    std::vector<std::uint16_t> down(ChunkSection::kBiome4x4x4Count, 0);
                    for (std::size_t by = 0; by < 4; ++by) {
                        for (std::size_t bz = 0; bz < 4; ++bz) {
                            for (std::size_t bx = 0; bx < 4; ++bx) {
                                const std::size_t src_i = (by * 4) * 256 + (bz * 4) * 16 + (bx * 4);
                                down[by * 16 + bz * 4 + bx] = indices[src_i];
                            }
                        }
                    }
                    indices = std::move(down);
                } else if (target_per_block && indices.size() == ChunkSection::kBiome4x4x4Count) {
                    std::vector<std::uint16_t> up(ChunkSection::kBlockCount, 0);
                    for (std::size_t ly = 0; ly < 16; ++ly) {
                        for (std::size_t lz = 0; lz < 16; ++lz) {
                            for (std::size_t lx = 0; lx < 16; ++lx) {
                                up[ly * 256 + lz * 16 + lx] = indices[(ly >> 2U) * 16 + (lz >> 2U) * 4 + (lx >> 2U)];
                            }
                        }
                    }
                    indices = std::move(up);
                }
                auto packed = pack_palette_indices(indices, bpal.size(), 1);
                if (!packed) return packed.error();
                bm.set("data", nbt::NbtTag(std::move(packed.value())));
            }
            sec_nbt.set("biomes", nbt::NbtTag(std::move(bm)));
        }
        sec_list.items.push_back(nbt::NbtTag(std::move(sec_nbt)));
    }
    root.set("sections", nbt::NbtTag(std::move(sec_list)));

    nbt::NbtList be_list;
    be_list.element_type = chunk.block_entities.empty() ? nbt::TagType::End : nbt::TagType::Compound;
    be_list.items.reserve(chunk.block_entities.size());
    for (const auto& raw : chunk.block_entities) {
        auto parsed = nbt::parse_nbt_raw(raw.raw_nbt);
        if (!parsed) return parsed.error();
        be_list.items.push_back(std::move(parsed.value().tag));
    }
    root.set("block_entities", nbt::NbtTag(std::move(be_list)));

    return nbt::NamedTag{"", nbt::NbtTag(std::move(root))};
}

} // namespace mmep::world
