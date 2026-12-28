// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/chunk.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/legacy_flattening.hpp"
#include "mmep/world/palette_codec.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <unordered_map>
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
        // True Copy-on-Write: mutate in place when exclusively owned by this ChunkData
        // (undo/redo snapshots hold their own shared_ptr, bumping use_count() > 1).
        // Acquire fence pairs with release-decrement from any thread that dropped the prior reference (ARM64 safety).
        if (it->second.use_count() == 1) {
            std::atomic_thread_fence(std::memory_order_acquire);
            sec = std::const_pointer_cast<ChunkSection>(it->second);
        } else {
            sec = it->second->clone_mutable();
        }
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
        if (it->second->get_biome(lx, block_local_in_section(world_y), lz) == biome) return;
        if (it->second.use_count() == 1) {
            std::atomic_thread_fence(std::memory_order_acquire);
            sec = std::const_pointer_cast<ChunkSection>(it->second);
        } else {
            sec = it->second->clone_mutable();
        }
        sec->set_biome(lx, block_local_in_section(world_y), lz, biome);
    }
    sections[sy8] = std::move(sec);
    dirty = true;
    biomes_modified = true;
    ++edit_revision;
}

void ChunkData::compact_palettes() {
    for (auto& [sy, sec_ptr] : sections) {
        (void)sy;
        if (!sec_ptr || sec_ptr.use_count() != 1) {
            continue;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        auto mutable_sec = std::const_pointer_cast<ChunkSection>(sec_ptr);
        mutable_sec->compact_block_palette();
        mutable_sec->compact_biome_palette();
    }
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
    const std::int32_t chunk_wx0 = pos.x * 16;
    const std::int32_t chunk_wz0 = pos.z * 16;

    // Erases only block entities and scheduled ticks inside [b_x0..b_x1, b_y0..b_y1, b_z0..b_z1]
    // whose underlying block actually changed (preserving untouched chests/signs/ticks).
    auto erase_be_and_ticks_if = [&](std::int32_t b_x0,
                                     std::int32_t b_x1,
                                     std::int32_t b_y0,
                                     std::int32_t b_y1,
                                     std::int32_t b_z0,
                                     std::int32_t b_z1,
                                     const auto& pos_changed_pred) {
        if (!block_entities.empty()) {
            const std::size_t before_be = block_entities.size();
            std::erase_if(block_entities, [&](const RawBlockEntity& be) {
                if (be.pos.x < b_x0 || be.pos.x > b_x1 ||
                    be.pos.y < b_y0 || be.pos.y > b_y1 ||
                    be.pos.z < b_z0 || be.pos.z > b_z1) {
                    return false;
                }
                return pos_changed_pred(be.pos.x, be.pos.y, be.pos.z);
            });
            res.block_entities_removed += (before_be - block_entities.size());
        }
        for (const char* key : {"block_ticks", "fluid_ticks", "TileTicks", "LiquidTicks"}) {
            auto* tag = passthrough_root.get(key);
            auto* lst = tag ? tag->as_list() : nullptr;
            if (lst == nullptr || lst->items.empty()) {
                continue;
            }
            std::erase_if(lst->items, [&](const nbt::NbtTag& item) {
                const auto* c = item.as_compound();
                if (!c) return false;
                const auto tx = c->get_int("x");
                const auto ty = c->get_int("y");
                const auto tz = c->get_int("z");
                if (!tx || !ty || !tz) return false;
                if (*tx < b_x0 || *tx > b_x1 ||
                    *ty < b_y0 || *ty > b_y1 ||
                    *tz < b_z0 || *tz > b_z1) {
                    return false;
                }
                return pos_changed_pred(*tx, *ty, *tz);
            });
        }
    };

    for (std::int32_t sy = sy_min; sy <= sy_max; ++sy) {
        const std::int32_t sec_base_y = sy * 16;
        const int ly0 = std::max<int>(0, static_cast<int>(y0 - sec_base_y));
        const int ly1 = std::min<int>(15, static_cast<int>(y1 - sec_base_y));
        if (ly0 > ly1) {
            continue;
        }
        const bool full_sec = full_xz && (ly0 == 0 && ly1 == 15);
        const auto sy8 = static_cast<std::int8_t>(sy);
        const std::int32_t box_wx0 = chunk_wx0 + lx0;
        const std::int32_t box_wx1 = chunk_wx0 + lx1;
        const std::int32_t box_wy0 = sec_base_y + ly0;
        const std::int32_t box_wy1 = sec_base_y + ly1;
        const std::int32_t box_wz0 = chunk_wz0 + lz0;
        const std::int32_t box_wz1 = chunk_wz0 + lz1;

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
            erase_be_and_ticks_if(
                box_wx0, box_wx1, box_wy0, box_wy1, box_wz0, box_wz1,
                [](std::int32_t, std::int32_t, std::int32_t) { return true; });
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
            erase_be_and_ticks_if(
                chunk_wx0, chunk_wx0 + 15, sec_base_y, sec_base_y + 15, chunk_wz0, chunk_wz0 + 15,
                [](std::int32_t, std::int32_t, std::int32_t) { return true; });
            sections[sy8] = std::move(mut);
            res.blocks_changed += ChunkSection::kBlockCount;
            dirty = true;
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
                erase_be_and_ticks_if(
                    chunk_wx0, chunk_wx0 + 15, sec_base_y, sec_base_y + 15, chunk_wz0, chunk_wz0 + 15,
                    [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) {
                        return cur.get_block(wx - chunk_wx0, wy - sec_base_y, wz - chunk_wz0) != to_state;
                    });
                auto mut = cur.clone_mutable();
                mut->fill_blocks(to_state);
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
                    const RuntimeStateId old_sid = cur.get_block(lx, ly, lz);
                    if (old_sid == to_state || !match_pred(old_sid)) {
                        continue;
                    }
                    if (!mut) {
                        mut = cur.clone_mutable();
                    }
                    mut->set_block(lx, ly, lz, to_state);
                    ++res.blocks_changed;
                }
            }
        }
        if (mut) {
            erase_be_and_ticks_if(
                box_wx0, box_wx1, box_wy0, box_wy1, box_wz0, box_wz1,
                [&](std::int32_t wx, std::int32_t wy, std::int32_t wz) {
                    const RuntimeStateId old_sid =
                        cur.get_block(wx - chunk_wx0, wy - sec_base_y, wz - chunk_wz0);
                    return old_sid != to_state && match_pred(old_sid);
                });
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
            biomes_modified = true;
            continue;
        }

        std::shared_ptr<ChunkSection> mut;
        if (cur.biome_resolution() == BiomeResolution::Grid4x4x4) {
            const int bx0 = lx0 >> 2;
            const int bx1 = lx1 >> 2;
            const int by0 = ly0 >> 2;
            const int by1 = ly1 >> 2;
            const int bz0 = lz0 >> 2;
            const int bz1 = lz1 >> 2;
            for (int by = by0; by <= by1; ++by) {
                const int ly = by * 4;
                for (int bz = bz0; bz <= bz1; ++bz) {
                    const int lz = bz * 4;
                    for (int bx = bx0; bx <= bx1; ++bx) {
                        const int lx = bx * 4;
                        if (cur.get_biome(lx, ly, lz) == biome) {
                            continue;
                        }
                        if (!mut) {
                            mut = cur.clone_mutable();
                        }
                        mut->set_biome(lx, ly, lz, biome);
                        changed += 64ULL;
                    }
                }
            }
        } else {
            for (int ly = ly0; ly <= ly1; ++ly) {
                for (int lz = lz0; lz <= lz1; ++lz) {
                    for (int lx = lx0; lx <= lx1; ++lx) {
                        if (cur.get_biome(lx, ly, lz) == biome) {
                            continue;
                        }
                        if (!mut) {
                            mut = cur.clone_mutable();
                        }
                        mut->set_biome(lx, ly, lz, biome);
                        ++changed;
                    }
                }
            }
        }
        if (mut) {
            sections[sy8] = std::move(mut);
            dirty = true;
            biomes_modified = true;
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

io::Result<ChunkData> decode_legacy_level_chunk(
    const nbt::NbtCompound& root_comp,
    const nbt::NbtCompound& level,
    std::optional<std::int32_t> dv,
    BlockStateInterner& block_interner,
    BiomeInterner& biome_interner,
    std::uint8_t source_compression_id,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids) {
    (void)root_comp;
    ChunkData chunk;
    chunk.has_data_version = dv.has_value();
    chunk.data_version = dv.value_or(0);
    chunk.source_compression_id = source_compression_id;
    chunk.pos.x = level.get_int("xPos").value_or(0);
    chunk.pos.z = level.get_int("zPos").value_or(0);
    chunk.y_pos = 0;
    chunk.palette_schema = PaletteSchema::LegacyNameProperties;
    chunk.default_biome_resolution = BiomeResolution::Grid4x4x4;

    if (const auto* st = level.get_string("Status")) {
        chunk.status = *st;
    } else if (const auto* st_low = level.get_string("status")) {
        chunk.status = *st_low;
    }

    for (const auto& [k, v] : level.entries) {
        if (k != "Sections" && k != "TileEntities" && k != "Biomes") {
            chunk.passthrough_root.set(k, v);
        }
    }

    // Detect pre-flattening (1.2-1.12.2) vs flattening 1.13-1.15 vs 1.16-1.17
    const auto* sec_list = level.get_list("Sections");
    bool has_blocks_byte_array = false;
    bool has_palette_list = false;
    if (sec_list != nullptr) {
        for (const auto& item : sec_list->items) {
            if (const auto* sc = item.as_compound()) {
                if (const auto* b = sc->get("Blocks"); b && b->as_byte_array()) {
                    has_blocks_byte_array = true;
                }
                if (sc->get_list("Palette") != nullptr) {
                    has_palette_list = true;
                }
            }
        }
    }

    // JEID (JustEnoughIDs) backports 1.13 Palette/BlockStates into 1.12.2 chunks (DataVersion < 1451),
    // so ALWAYS check Palette presence before falling back to DataVersion!
    if (has_palette_list) {
        if (chunk.data_version >= kMinPaddedLongsDataVersion) {
            chunk.storage_format = ChunkStorageFormat::Anvil116To117;
        } else {
            chunk.storage_format = ChunkStorageFormat::Anvil113To115;
        }
    } else if (has_blocks_byte_array || !dv.has_value() || *dv < kMinFlatteningDataVersion) {
        chunk.storage_format = ChunkStorageFormat::AnvilPreFlattening;
    } else if (chunk.data_version >= kMinPaddedLongsDataVersion) {
        chunk.storage_format = ChunkStorageFormat::Anvil116To117;
    } else {
        chunk.storage_format = ChunkStorageFormat::Anvil113To115;
    }

    // Extract chunk-level Biomes (ByteArray 256 in 1.2-1.12.2, IntArray 256 in 1.13-1.14, IntArray 1024 in 1.15-1.17)
    const nbt::IntArray* biomes_i32 = nullptr;
    const nbt::ByteArray* biomes_u8 = nullptr;
    if (const auto* btag = level.get("Biomes")) {
        biomes_i32 = btag->as_int_array();
        biomes_u8 = btag->as_byte_array();
    }
    if (biomes_i32 != nullptr && biomes_i32->size() >= 1024) {
        chunk.legacy_biomes_3d = true;
    }

    auto populate_section_biomes = [&](ChunkSection& sec, std::int8_t sy) {
        if (biomes_i32 == nullptr && biomes_u8 == nullptr) {
            return;
        }
        std::vector<BiomeId> pal;
        std::vector<std::uint16_t> idx(ChunkSection::kBiome4x4x4Count, 0);
        auto intern_local = [&](std::int32_t raw_id) -> std::uint16_t {
            const BiomeId bid = biome_interner.intern(legacy_biome_id_to_name(raw_id));
            for (std::size_t i = 0; i < pal.size(); ++i) {
                if (pal[i] == bid) return static_cast<std::uint16_t>(i);
            }
            pal.push_back(bid);
            return static_cast<std::uint16_t>(pal.size() - 1);
        };

        if (biomes_i32 != nullptr && biomes_i32->size() >= 1024) {
            const int base_by = std::clamp(static_cast<int>(sy) * 4, 0, 60);
            for (int ly = 0; ly < 4; ++ly) {
                const int by = std::clamp(base_by + ly, 0, 63);
                for (int lz = 0; lz < 4; ++lz) {
                    for (int lx = 0; lx < 4; ++lx) {
                        const std::size_t src = static_cast<std::size_t>(by * 16 + lz * 4 + lx);
                        const std::size_t dst = static_cast<std::size_t>(ly * 16 + lz * 4 + lx);
                        idx[dst] = intern_local((*biomes_i32)[src]);
                    }
                }
            }
        } else if (biomes_i32 != nullptr && biomes_i32->size() >= 256) {
            for (int lz = 0; lz < 4; ++lz) {
                for (int lx = 0; lx < 4; ++lx) {
                    const std::int32_t raw_id = (*biomes_i32)[static_cast<std::size_t>((lz * 4) * 16 + (lx * 4))];
                    const std::uint16_t pi = intern_local(raw_id);
                    for (int ly = 0; ly < 4; ++ly) {
                        idx[static_cast<std::size_t>(ly * 16 + lz * 4 + lx)] = pi;
                    }
                }
            }
        } else if (biomes_u8 != nullptr && biomes_u8->size() >= 256) {
            for (int lz = 0; lz < 4; ++lz) {
                for (int lx = 0; lx < 4; ++lx) {
                    const auto raw_id = static_cast<std::int32_t>(
                        static_cast<std::uint8_t>((*biomes_u8)[static_cast<std::size_t>((lz * 4) * 16 + (lx * 4))]));
                    const std::uint16_t pi = intern_local(raw_id);
                    for (int ly = 0; ly < 4; ++ly) {
                        idx[static_cast<std::size_t>(ly * 16 + lz * 4 + lx)] = pi;
                    }
                }
            }
        }
        if (!pal.empty()) {
            sec.load_biomes_from_palette(BiomeResolution::Grid4x4x4, std::move(pal), idx);
        }
    };

    if (sec_list != nullptr) {
        for (const auto& item : sec_list->items) {
            const auto* sec_nbt = item.as_compound();
            if (!sec_nbt) return io::make_error("Legacy section entry is not Compound");
            const auto y_opt = sec_nbt->get_byte("Y");
            if (!y_opt) return io::make_error("Legacy section missing byte Y");

            auto sec = std::make_shared<ChunkSection>();
            sec->set_has_block_states(false);
            sec->set_has_biomes(false);
            for (const auto& [sk, sv] : sec_nbt->entries) {
                if (sk != "Y" && sk != "Palette" && sk != "BlockStates" &&
                    sk != "Blocks" && sk != "Add" && sk != "Data") {
                    sec->passthrough_nbt().set(sk, sv);
                }
            }

            if (chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening) {
                const auto* blocks_tag = sec_nbt->get("Blocks");
                const auto* blocks_arr = blocks_tag ? blocks_tag->as_byte_array() : nullptr;
                if (blocks_arr != nullptr && blocks_arr->size() >= ChunkSection::kBlockCount) {
                    const auto* data_tag = sec_nbt->get("Data");
                    const auto* data_arr = data_tag ? data_tag->as_byte_array() : nullptr;
                    const auto* add_tag = sec_nbt->get("Add");
                    const auto* add_arr = add_tag ? add_tag->as_byte_array() : nullptr;
                    const bool has_data = (data_arr != nullptr && data_arr->size() >= 2048);
                    const bool has_add = (add_arr != nullptr && add_arr->size() >= 2048);

                    std::vector<RuntimeStateId> palette;
                    std::unordered_map<std::uint32_t, std::uint16_t> key_to_pal;
                    std::vector<std::uint16_t> indices(ChunkSection::kBlockCount, 0);

                    for (std::size_t i = 0; i < ChunkSection::kBlockCount; ++i) {
                        std::uint16_t bid = static_cast<std::uint8_t>((*blocks_arr)[i]);
                        if (has_add) {
                            const auto ab = static_cast<std::uint8_t>((*add_arr)[i >> 1U]);
                            const std::uint16_t nibble = (i & 1U) ? ((ab >> 4U) & 0x0FU) : (ab & 0x0FU);
                            bid |= static_cast<std::uint16_t>(nibble << 8U);
                        }
                        std::uint8_t meta = 0;
                        if (has_data) {
                            const auto db = static_cast<std::uint8_t>((*data_arr)[i >> 1U]);
                            meta = static_cast<std::uint8_t>((i & 1U) ? ((db >> 4U) & 0x0FU) : (db & 0x0FU));
                        }
                        const std::uint32_t packed_key = (static_cast<std::uint32_t>(bid) << 4U) | meta;
                        auto [it, inserted] = key_to_pal.emplace(packed_key, static_cast<std::uint16_t>(palette.size()));
                        if (inserted) {
                            BlockState mapped_state;
                            bool mapped_from_fml = false;
                            if (fml_block_ids != nullptr && bid >= 256U) {
                                if (auto fit = fml_block_ids->find(bid); fit != fml_block_ids->end() && !fit->second.empty()) {
                                    mapped_state.id = fit->second;
                                    if (meta != 0) {
                                        mapped_state.properties["meta"] = std::to_string(meta);
                                    }
                                    mapped_from_fml = true;
                                }
                            }
                            if (!mapped_from_fml) {
                                mapped_state = legacy_block_to_modern(bid, meta);
                                if (fml_block_ids != nullptr && mapped_state.id.starts_with("legacy:block_")) {
                                    if (auto fit = fml_block_ids->find(bid);
                                        fit != fml_block_ids->end() && !fit->second.empty()) {
                                        mapped_state.id = fit->second;
                                        mapped_state.properties.clear();
                                        if (meta != 0) {
                                            mapped_state.properties["meta"] = std::to_string(meta);
                                        }
                                    }
                                }
                            }
                            palette.push_back(block_interner.intern(std::move(mapped_state)));
                        }
                        indices[i] = it->second;
                    }
                    sec->load_blocks_from_palette(std::move(palette), indices);
                }
            } else {
                if (const auto* pal_list = sec_nbt->get_list("Palette"); pal_list && !pal_list->empty()) {
                    std::vector<RuntimeStateId> palette;
                    palette.reserve(pal_list->size());
                    for (const auto& p : pal_list->items) {
                        auto dec = decode_palette_entry(p, chunk.palette_schema);
                        if (!dec) return dec.error();
                        palette.push_back(block_interner.intern(std::move(dec.value())));
                    }
                    std::vector<std::uint16_t> indices;
                    if (palette.size() > 1) {
                        const auto* dt = sec_nbt->get("BlockStates");
                        const auto* longs = dt ? dt->as_long_array() : nullptr;
                        if (!longs) return io::make_error("Legacy section Palette > 1 missing BlockStates");

                        const int bits = compute_palette_bits(palette.size(), 4);
                        const std::size_t padded_len = compute_packed_long_count(ChunkSection::kBlockCount, bits);
                        const std::size_t spanning_len = compute_spanning_long_count(ChunkSection::kBlockCount, bits);

                        const bool use_spanning =
                            (chunk.storage_format == ChunkStorageFormat::Anvil113To115) ||
                            (longs->size() == spanning_len && longs->size() < padded_len);

                        auto unp = use_spanning
                            ? unpack_palette_indices_spanning(*longs, ChunkSection::kBlockCount, palette.size(), 4)
                            : unpack_palette_indices(*longs, ChunkSection::kBlockCount, palette.size(), 4);
                        if (!unp) return unp.error();
                        indices = std::move(unp.value());
                    }
                    sec->load_blocks_from_palette(std::move(palette), indices);
                }
            }

            populate_section_biomes(*sec, *y_opt);
            chunk.sections.emplace(*y_opt, std::move(sec));
        }

        // Pre-1.13 legacy doors store facing/open ONLY in the lower half and hinge ONLY in the upper half.
        // Synchronize vertically adjacent halves within the chunk so ModelResolver gets complete states
        // (and iron_door[half=upper] resolves its windowed top texture with the right facing/open/hinge!).
        if (chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening) {
            auto is_legacy_door_id = [](std::string_view id) noexcept -> bool {
                return id.ends_with("_door");
            };
            bool any_door = false;
            for (const auto& [sy, sec_ptr] : chunk.sections) {
                (void)sy;
                if (!sec_ptr || !sec_ptr->has_block_states()) continue;
                for (RuntimeStateId sid : sec_ptr->block_palette()) {
                    if (is_legacy_door_id(block_interner.get(sid).id)) {
                        any_door = true;
                        break;
                    }
                }
                if (any_door) break;
            }
            if (any_door) {
                for (const auto& [sy, sec_ptr] : chunk.sections) {
                    if (!sec_ptr || !sec_ptr->has_block_states()) continue;
                    bool sec_has_door = false;
                    for (RuntimeStateId sid : sec_ptr->block_palette()) {
                        if (is_legacy_door_id(block_interner.get(sid).id)) {
                            sec_has_door = true;
                            break;
                        }
                    }
                    if (!sec_has_door) continue;
                    const std::int32_t base_y = static_cast<std::int32_t>(sy) * 16;
                    for (int ly = 0; ly < 16; ++ly) {
                        const std::int32_t wy = base_y + ly;
                        for (int lz = 0; lz < 16; ++lz) {
                            for (int lx = 0; lx < 16; ++lx) {
                                const RuntimeStateId lo_sid = sec_ptr->get_block(lx, ly, lz);
                                const BlockState& lo_st = block_interner.get(lo_sid);
                                if (!is_legacy_door_id(lo_st.id)) continue;
                                auto hit = lo_st.properties.find("half");
                                if (hit == lo_st.properties.end() || hit->second != "lower") continue;

                                const RuntimeStateId hi_sid = chunk.get_block(lx, wy + 1, lz);
                                if (hi_sid == kAirStateId) continue;
                                const BlockState& hi_st = block_interner.get(hi_sid);
                                if (hi_st.id != lo_st.id) continue;
                                auto uhit = hi_st.properties.find("half");
                                if (uhit == hi_st.properties.end() || uhit->second != "upper") continue;

                                BlockState new_hi = hi_st;
                                if (auto fit = lo_st.properties.find("facing"); fit != lo_st.properties.end()) {
                                    new_hi.properties["facing"] = fit->second;
                                }
                                if (auto oit = lo_st.properties.find("open"); oit != lo_st.properties.end()) {
                                    new_hi.properties["open"] = oit->second;
                                }
                                auto set_block_quiet = [&](int bx, std::int32_t by, int bz, RuntimeStateId st_id) {
                                    const std::int32_t s_i = block_to_section_y(by);
                                    if (s_i < -128 || s_i > 127) return;
                                    const auto s8 = static_cast<std::int8_t>(s_i);
                                    auto sit = chunk.sections.find(s8);
                                    if (sit == chunk.sections.end() || !sit->second) return;
                                    auto sec_m = sit->second->clone_mutable();
                                    sec_m->set_block(bx, block_local_in_section(by), bz, st_id);
                                    sit->second = std::move(sec_m);
                                };
                                const RuntimeStateId synced_hi = block_interner.intern(std::move(new_hi));
                                if (synced_hi != hi_sid) {
                                    set_block_quiet(lx, wy + 1, lz, synced_hi);
                                }

                                if (auto hng = hi_st.properties.find("hinge"); hng != hi_st.properties.end()) {
                                    BlockState new_lo = lo_st;
                                    new_lo.properties["hinge"] = hng->second;
                                    const RuntimeStateId synced_lo = block_interner.intern(std::move(new_lo));
                                    if (synced_lo != lo_sid) {
                                        set_block_quiet(lx, wy, lz, synced_lo);
                                    }
                                }
                            }
                        }
                    }
                }
                // Normalization during decode must NEVER mark freshly read chunks as modified/dirty!
                chunk.dirty = false;
                chunk.edit_revision = 0;
                chunk.border_dirty_mask = 0;
            }
        }
    }

    if (const auto* te_list = level.get_list("TileEntities")) {
        chunk.block_entities.reserve(te_list->size());
        for (const auto& item : te_list->items) {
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

    if (const auto* ent_list = level.get_list("Entities")) {
        chunk.entities = parse_entities_nbt_list(*ent_list, chunk.data_version);
    }

    return chunk;
}

io::Result<nbt::NamedTag> encode_legacy_level_chunk(
    const ChunkData& chunk,
    const BlockStateInterner& block_interner,
    const BiomeInterner& biome_interner,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids,
    bool force_light_invalidation) {
    nbt::NbtCompound level = chunk.passthrough_root;
    level.set("xPos", nbt::NbtTag(chunk.pos.x));
    level.set("zPos", nbt::NbtTag(chunk.pos.z));

    const bool is_pre_flattening = (chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening);
    std::unordered_map<std::string, std::uint16_t> reverse_fml_ids;
    if (is_pre_flattening && fml_block_ids != nullptr && !fml_block_ids->empty()) {
        reverse_fml_ids.reserve(fml_block_ids->size());
        for (const auto& [bid, name] : *fml_block_ids) {
            if (!name.empty() && bid <= 4095U) {
                // Prefer modded IDs (>=256) or first mapping if duplicates exist
                auto [it, inserted] = reverse_fml_ids.emplace(name, bid);
                if (!inserted && it->second < 256U && bid >= 256U) {
                    it->second = bid;
                }
            }
        }
    }
    std::unordered_map<RuntimeStateId, LegacyBlockIdMeta> pre_flat_state_cache;
    const bool invalidate_light = chunk.dirty || chunk.light_invalidation_only || force_light_invalidation;
    if (chunk.dirty && !is_pre_flattening) {
        level.entries.erase("Heightmaps");
        level.entries.erase("HeightMap");
    }
    if (invalidate_light) {
        if (is_pre_flattening) {
            level.set("LightPopulated", nbt::NbtTag(static_cast<std::int8_t>(0)));
        } else {
            level.set("isLightOn", nbt::NbtTag(static_cast<std::int8_t>(0)));
        }
    }

    // Minecraft 1.2 - 1.12.2 AnvilChunkLoader requires a valid 256-int HeightMap and valid 2048-byte
    // BlockLight & SkyLight nibble arrays on EVERY section (missing arrays throw IllegalArgumentException
    // "ChunkNibbleArrays should be 2048 bytes not: 0" and force Minecraft to regenerate/wipe the chunk!).
    nbt::IntArray pre_flat_heightmap;
    if (is_pre_flattening) {
        pre_flat_heightmap.assign(256, 0);
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                int top_y = 0;
                for (auto it = chunk.sections.rbegin(); it != chunk.sections.rend(); ++it) {
                    const std::int8_t sy = it->first;
                    if (sy < 0 || sy > 15 || !it->second || !it->second->has_block_states()) {
                        continue;
                    }
                    bool found = false;
                    for (int ly = 15; ly >= 0; --ly) {
                        const RuntimeStateId sid = it->second->get_block(lx, ly, lz);
                        if (sid != kAirStateId && !block_interner.get(sid).is_air()) {
                            top_y = static_cast<int>(sy) * 16 + ly + 1;
                            found = true;
                            break;
                        }
                    }
                    if (found) {
                        break;
                    }
                }
                pre_flat_heightmap[static_cast<std::size_t>(lz * 16 + lx)] = std::clamp(top_y, 0, 256);
            }
        }
        const auto* existing_hm = level.get("HeightMap");
        const bool existing_hm_valid =
            existing_hm != nullptr && existing_hm->as_int_array() != nullptr &&
            existing_hm->as_int_array()->size() == 256;
        if (chunk.dirty || !existing_hm_valid) {
            level.set("HeightMap", nbt::NbtTag(pre_flat_heightmap));
        }
    }

    nbt::NbtList sec_list;
    sec_list.element_type = nbt::TagType::Compound;
    sec_list.items.reserve(chunk.sections.size());

    for (const auto& [sy, sec_ptr] : chunk.sections) {
        if (!sec_ptr) continue;
        const ChunkSection& sec = *sec_ptr;
        if (is_pre_flattening && (sy < 0 || sy > 15 || !sec.has_block_states())) {
            continue;
        }
        nbt::NbtCompound sec_nbt = sec.passthrough_nbt();
        if (is_pre_flattening) {
            const auto* existing_bl = sec_nbt.get("BlockLight");
            const bool bl_valid =
                existing_bl != nullptr && existing_bl->as_byte_array() != nullptr &&
                existing_bl->as_byte_array()->size() == 2048;
            if (invalidate_light || !bl_valid) {
                sec_nbt.set("BlockLight", nbt::NbtTag(nbt::ByteArray(2048, 0)));
            }
            const auto* existing_sl = sec_nbt.get("SkyLight");
            const bool sl_valid =
                existing_sl != nullptr && existing_sl->as_byte_array() != nullptr &&
                existing_sl->as_byte_array()->size() == 2048;
            if (invalidate_light || !sl_valid) {
                nbt::ByteArray sky_light(2048, 0);
                for (int ly = 0; ly < 16; ++ly) {
                    const int wy = static_cast<int>(sy) * 16 + ly;
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            if (wy >= pre_flat_heightmap[static_cast<std::size_t>(lz * 16 + lx)]) {
                                const std::size_t idx = static_cast<std::size_t>(ly * 256 + lz * 16 + lx);
                                auto& sb = reinterpret_cast<std::uint8_t&>(sky_light[idx >> 1U]);
                                sb = (idx & 1U) ? static_cast<std::uint8_t>(sb | 0xF0U)
                                                : static_cast<std::uint8_t>(sb | 0x0FU);
                            }
                        }
                    }
                }
                sec_nbt.set("SkyLight", nbt::NbtTag(std::move(sky_light)));
            }
        } else if (invalidate_light) {
            sec_nbt.entries.erase("BlockLight");
            sec_nbt.entries.erase("SkyLight");
        }
        sec_nbt.set("Y", nbt::NbtTag(sy));

        if (sec.has_block_states()) {
            if (chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening) {
                nbt::ByteArray blocks(ChunkSection::kBlockCount, 0);
                nbt::ByteArray data(2048, 0);
                nbt::ByteArray add(2048, 0);
                bool any_add = false;

                for (int ly = 0; ly < 16; ++ly) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            const std::size_t idx = static_cast<std::size_t>(ly * 256 + lz * 16 + lx);
                            const RuntimeStateId sid = sec.get_block(lx, ly, lz);
                            LegacyBlockIdMeta lm{0, 0};
                            if (auto cit = pre_flat_state_cache.find(sid); cit != pre_flat_state_cache.end()) {
                                lm = cit->second;
                            } else {
                                const auto& st = block_interner.get(sid);
                                if (auto conv = modern_block_to_legacy(st)) {
                                    lm = *conv;
                                } else if (st.is_air()) {
                                    lm = LegacyBlockIdMeta{0, 0};
                                } else if (auto rit = reverse_fml_ids.find(st.id); rit != reverse_fml_ids.end()) {
                                    std::uint8_t meta = 0;
                                    if (auto mit = st.properties.find("meta"); mit != st.properties.end()) {
                                        try {
                                            meta = static_cast<std::uint8_t>(std::stoi(mit->second) & 0x0F);
                                        } catch (...) {
                                            meta = 0;
                                        }
                                    }
                                    lm = LegacyBlockIdMeta{rit->second, meta};
                                } else {
                                    return io::make_error(
                                        "Cannot encode pre-1.13 block '" + st.id +
                                        "': missing legacy numeric ID or FML registry mapping (refusing silent fallback to stone)");
                                }
                                pre_flat_state_cache.emplace(sid, lm);
                            }

                            blocks[idx] = static_cast<std::int8_t>(lm.id & 0xFFU);
                            if (lm.id >= 256U) {
                                any_add = true;
                                const auto hi4 = static_cast<std::uint8_t>((lm.id >> 8U) & 0x0FU);
                                auto& ab = reinterpret_cast<std::uint8_t&>(add[idx >> 1U]);
                                ab = (idx & 1U) ? static_cast<std::uint8_t>((ab & 0x0FU) | (hi4 << 4U))
                                                : static_cast<std::uint8_t>((ab & 0xF0U) | hi4);
                            }
                            if (lm.meta != 0U) {
                                const auto m4 = static_cast<std::uint8_t>(lm.meta & 0x0FU);
                                auto& db = reinterpret_cast<std::uint8_t&>(data[idx >> 1U]);
                                db = (idx & 1U) ? static_cast<std::uint8_t>((db & 0x0FU) | (m4 << 4U))
                                                : static_cast<std::uint8_t>((db & 0xF0U) | m4);
                            }
                        }
                    }
                }
                sec_nbt.set("Blocks", nbt::NbtTag(std::move(blocks)));
                sec_nbt.set("Data", nbt::NbtTag(std::move(data)));
                if (any_add) {
                    sec_nbt.set("Add", nbt::NbtTag(std::move(add)));
                } else {
                    sec_nbt.entries.erase("Add");
                }
            } else {
                nbt::NbtList pal_list;
                pal_list.element_type = nbt::TagType::Compound;
                const auto& pal = sec.block_palette();
                pal_list.items.reserve(pal.size());
                for (RuntimeStateId sid : pal) {
                    pal_list.items.push_back(encode_palette_entry(block_interner.get(sid), PaletteSchema::LegacyNameProperties));
                }
                sec_nbt.set("Palette", nbt::NbtTag(std::move(pal_list)));

                const auto indices = sec.export_block_indices();
                if (chunk.storage_format == ChunkStorageFormat::Anvil113To115) {
                    if (pal.size() <= 1) {
                        // MC 1.13-1.15.2 PalettedContainer requires 256 longs (4096 * 4 bits) even for single-entry palettes.
                        sec_nbt.set("BlockStates", nbt::NbtTag(nbt::LongArray(256, 0)));
                    } else {
                        auto packed = pack_palette_indices_spanning(indices, pal.size(), 4, true);
                        if (!packed) return packed.error();
                        sec_nbt.set("BlockStates", nbt::NbtTag(std::move(packed.value())));
                    }
                } else {
                    if (pal.size() == 1) {
                        sec_nbt.set("BlockStates", nbt::NbtTag(nbt::LongArray(256, 0)));
                    } else {
                        auto packed = pack_palette_indices(indices, pal.size(), 4);
                        if (!packed) return packed.error();
                        sec_nbt.set("BlockStates", nbt::NbtTag(std::move(packed.value())));
                    }
                }
            }
        }

        sec_list.items.push_back(nbt::NbtTag(std::move(sec_nbt)));
    }
    level.set("Sections", nbt::NbtTag(std::move(sec_list)));

    // Re-encode Level.Biomes (falls back to nearest section with biomes if Y=0/target section is absent)
    auto sample_legacy_biome = [&](int lx, std::int32_t wy, int lz) -> BiomeId {
        const std::int32_t target_sy = block_to_section_y(wy);
        if (target_sy >= -128 && target_sy <= 127) {
            if (auto it = chunk.sections.find(static_cast<std::int8_t>(target_sy));
                it != chunk.sections.end() && it->second && it->second->has_biomes()) {
                return it->second->get_biome(lx, block_local_in_section(wy), lz);
            }
        }
        const ChunkSection* nearest = nullptr;
        int best_dist = 10000;
        for (const auto& [sy, sec_ptr] : chunk.sections) {
            if (!sec_ptr || !sec_ptr->has_biomes()) continue;
            const int d = std::abs(static_cast<int>(sy) - static_cast<int>(target_sy));
            if (d < best_dist) {
                best_dist = d;
                nearest = sec_ptr.get();
            }
        }
        if (nearest != nullptr) {
            return nearest->get_biome(lx, 0, lz);
        }
        return kDefaultBiomeId;
    };

    // Preserve original Level.Biomes losslessly when biomes were NOT modified (avoids 4x4 downsampling
    // of 1x1 column biomes in 1.2-1.14 and preserves modded/extended-height 1.17 biome arrays).
    const bool has_existing_biomes = (level.get("Biomes") != nullptr);
    if (chunk.biomes_modified || !has_existing_biomes) {
        if (chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening) {
            nbt::ByteArray b256(256, 1);
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const BiomeId bid = sample_legacy_biome(lx, 0, lz);
                    const std::int32_t lid = biome_name_to_legacy_id(biome_interner.get(bid));
                    b256[static_cast<std::size_t>(lz * 16 + lx)] = static_cast<std::int8_t>(lid & 0xFF);
                }
            }
            level.set("Biomes", nbt::NbtTag(std::move(b256)));
        } else if (chunk.legacy_biomes_3d || chunk.data_version >= kMin3DBiomeDataVersion) {
            // Preserve extended 1.17 biome array sizes (>1024 entries for tall/negative-Y worlds)
            std::size_t target_len = 1024;
            if (const auto* existing_b = level.get("Biomes");
                existing_b != nullptr && existing_b->as_int_array() != nullptr &&
                existing_b->as_int_array()->size() >= 1024 &&
                (existing_b->as_int_array()->size() % 16) == 0) {
                target_len = existing_b->as_int_array()->size();
            }
            const int by_count = static_cast<int>(target_len / 16);
            const std::int32_t base_y = (target_len > 1024 && !chunk.sections.empty())
                ? std::min<std::int32_t>(0, static_cast<std::int32_t>(chunk.sections.begin()->first) * 16)
                : 0;
            nbt::IntArray b3d(target_len, 1);
            for (int by = 0; by < by_count; ++by) {
                const std::int32_t wy = base_y + by * 4;
                for (int bz = 0; bz < 4; ++bz) {
                    for (int bx = 0; bx < 4; ++bx) {
                        const BiomeId bid = sample_legacy_biome(bx * 4, wy, bz * 4);
                        b3d[static_cast<std::size_t>(by * 16 + bz * 4 + bx)] =
                            biome_name_to_legacy_id(biome_interner.get(bid));
                    }
                }
            }
            level.set("Biomes", nbt::NbtTag(std::move(b3d)));
        } else {
            nbt::IntArray b256(256, 1);
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const BiomeId bid = sample_legacy_biome(lx, 0, lz);
                    b256[static_cast<std::size_t>(lz * 16 + lx)] =
                        biome_name_to_legacy_id(biome_interner.get(bid));
                }
            }
            level.set("Biomes", nbt::NbtTag(std::move(b256)));
        }
    }

    nbt::NbtList te_list;
    te_list.element_type = chunk.block_entities.empty() ? nbt::TagType::End : nbt::TagType::Compound;
    te_list.items.reserve(chunk.block_entities.size());
    for (const auto& raw : chunk.block_entities) {
        auto parsed = nbt::parse_nbt_raw(raw.raw_nbt);
        if (!parsed) return parsed.error();
        te_list.items.push_back(std::move(parsed.value().tag));
    }
    level.set("TileEntities", nbt::NbtTag(std::move(te_list)));

    nbt::NbtCompound root;
    if (chunk.has_data_version && chunk.data_version > 0) {
        root.set("DataVersion", nbt::NbtTag(chunk.data_version));
    }
    root.set("Level", nbt::NbtTag(std::move(level)));
    return nbt::NamedTag{"", nbt::NbtTag(std::move(root))};
}

std::vector<WorldEntity> parse_entities_nbt_list(
    const nbt::NbtList& list,
    std::int32_t data_version) {
    std::vector<WorldEntity> out;
    out.reserve(list.size());

    auto read_num = [](const nbt::NbtTag& t) -> std::optional<double> {
        if (auto d = t.as_double()) return *d;
        if (auto f = t.as_float())  return static_cast<double>(*f);
        if (auto i = t.as_int())    return static_cast<double>(*i);
        return std::nullopt;
    };

    auto normalize_entity_id = [](std::string_view raw) -> std::string {
        if (raw == "Painting")         return "minecraft:painting";
        if (raw == "ItemFrame")        return "minecraft:item_frame";
        if (raw == "Item")             return "minecraft:item";
        if (raw == "XPOrb")            return "minecraft:experience_orb";
        if (raw == "Arrow")            return "minecraft:arrow";
        if (raw == "FallingSand")      return "minecraft:falling_block";
        if (raw == "PrimedTnt")        return "minecraft:tnt";
        if (raw == "LeashKnot")        return "minecraft:leash_knot";
        if (raw == "Boat")             return "minecraft:boat";
        if (raw == "ArmorStand")       return "minecraft:armor_stand";
        if (raw == "EnderCrystal")     return "minecraft:end_crystal";
        if (raw == "Shulker")          return "minecraft:shulker";
        if (raw == "EnderDragon")      return "minecraft:ender_dragon";
        if (raw == "WitherBoss")       return "minecraft:wither";
        if (raw == "Villager")         return "minecraft:villager";
        if (raw == "VillagerGolem")    return "minecraft:iron_golem";
        if (raw == "SnowMan")          return "minecraft:snow_golem";
        if (raw == "PigZombie")        return "minecraft:zombified_piglin";
        if (raw == "LavaSlime")        return "minecraft:magma_cube";
        if (raw == "MushroomCow")      return "minecraft:mooshroom";
        if (raw == "EntityHorse")      return "minecraft:horse";
        if (raw == "Ozelot")           return "minecraft:ocelot";
        if (raw == "MinecartRideable") return "minecraft:minecart";
        if (raw == "MinecartChest")    return "minecraft:chest_minecart";
        if (raw == "MinecartTNT")      return "minecraft:tnt_minecart";
        if (raw == "MinecartFurnace")  return "minecraft:furnace_minecart";
        if (raw == "MinecartHopper")   return "minecraft:hopper_minecart";
        if (raw.find(':') == std::string_view::npos && !raw.empty()) {
            std::string lower = "minecraft:";
            for (unsigned char c : raw) {
                lower.push_back(static_cast<char>(std::tolower(c)));
            }
            return lower;
        }
        return std::string(raw);
    };

    auto parse_quat_to_mat3 = [&](const nbt::NbtTag* tag, float out[9]) {
        out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f;
        out[3] = 0.0f; out[4] = 1.0f; out[5] = 0.0f;
        out[6] = 0.0f; out[7] = 0.0f; out[8] = 1.0f;
        if (tag == nullptr) return;
        float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
        if (const auto* ql = tag->as_list(); ql != nullptr && ql->size() >= 4) {
            qx = static_cast<float>(read_num(ql->items[0]).value_or(0.0));
            qy = static_cast<float>(read_num(ql->items[1]).value_or(0.0));
            qz = static_cast<float>(read_num(ql->items[2]).value_or(0.0));
            qw = static_cast<float>(read_num(ql->items[3]).value_or(1.0));
        } else if (const auto* qc = tag->as_compound(); qc != nullptr) {
            const float angle = qc->get("angle") ? static_cast<float>(read_num(*qc->get("angle")).value_or(0.0)) : 0.0f;
            float ax = 0.0f, ay = 1.0f, az = 0.0f;
            if (const auto* al = qc->get_list("axis"); al != nullptr && al->size() >= 3) {
                ax = static_cast<float>(read_num(al->items[0]).value_or(0.0));
                ay = static_cast<float>(read_num(al->items[1]).value_or(1.0));
                az = static_cast<float>(read_num(al->items[2]).value_or(0.0));
            }
            const float alen = std::sqrt(ax * ax + ay * ay + az * az);
            if (alen > 1e-6f) {
                ax /= alen; ay /= alen; az /= alen;
                const float ha = angle * 0.5f;
                const float s = std::sin(ha);
                qx = ax * s; qy = ay * s; qz = az * s; qw = std::cos(ha);
            }
        } else {
            return;
        }
        const float qlen = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (!std::isfinite(qlen) || qlen < 1e-6f) return;
        qx /= qlen; qy /= qlen; qz /= qlen; qw /= qlen;
        out[0] = 1.0f - 2.0f * (qy * qy + qz * qz);
        out[1] = 2.0f * (qx * qy - qz * qw);
        out[2] = 2.0f * (qx * qz + qy * qw);
        out[3] = 2.0f * (qx * qy + qz * qw);
        out[4] = 1.0f - 2.0f * (qx * qx + qz * qz);
        out[5] = 2.0f * (qy * qz - qx * qw);
        out[6] = 2.0f * (qx * qz - qy * qw);
        out[7] = 2.0f * (qy * qz + qx * qw);
        out[8] = 1.0f - 2.0f * (qx * qx + qy * qy);
    };

    auto parse_display_transformation = [&](const nbt::NbtCompound& c, std::array<float, 16>& mat) {
        const auto* ttag = c.get("transformation");
        if (ttag == nullptr) return;
        if (const auto* flist = ttag->as_list(); flist != nullptr && flist->size() >= 16) {
            std::array<float, 16> raw{};
            bool ok = true;
            for (std::size_t i = 0; i < 16; ++i) {
                const auto v = read_num(flist->items[i]);
                if (!v || !std::isfinite(*v)) { ok = false; break; }
                raw[i] = static_cast<float>(*v);
            }
            if (ok) {
                const float w = raw[15];
                if (std::fabs(w) > 1e-6f && std::fabs(w - 1.0f) > 1e-6f) {
                    const float inv_w = 1.0f / w;
                    for (float& x : raw) x *= inv_w;
                }
                mat = raw;
            }
            return;
        }
        if (const auto* tc = ttag->as_compound(); tc != nullptr) {
            float tx = 0.0f, ty = 0.0f, tz = 0.0f;
            if (const auto* tl = tc->get_list("translation"); tl != nullptr && tl->size() >= 3) {
                tx = static_cast<float>(read_num(tl->items[0]).value_or(0.0));
                ty = static_cast<float>(read_num(tl->items[1]).value_or(0.0));
                tz = static_cast<float>(read_num(tl->items[2]).value_or(0.0));
            }
            float sx = 1.0f, sy = 1.0f, sz = 1.0f;
            if (const auto* sl = tc->get_list("scale"); sl != nullptr && sl->size() >= 3) {
                sx = static_cast<float>(read_num(sl->items[0]).value_or(1.0));
                sy = static_cast<float>(read_num(sl->items[1]).value_or(1.0));
                sz = static_cast<float>(read_num(sl->items[2]).value_or(1.0));
            }
            float L[9], R[9];
            parse_quat_to_mat3(tc->get("left_rotation"), L);
            parse_quat_to_mat3(tc->get("right_rotation"), R);
            float LS[9] = {
                L[0] * sx, L[1] * sy, L[2] * sz,
                L[3] * sx, L[4] * sy, L[5] * sz,
                L[6] * sx, L[7] * sy, L[8] * sz,
            };
            float LSR[9]{};
            for (int r = 0; r < 3; ++r) {
                for (int col = 0; col < 3; ++col) {
                    LSR[r * 3 + col] =
                        LS[r * 3 + 0] * R[0 * 3 + col] +
                        LS[r * 3 + 1] * R[1 * 3 + col] +
                        LS[r * 3 + 2] * R[2 * 3 + col];
                }
            }
            bool ok = std::isfinite(tx) && std::isfinite(ty) && std::isfinite(tz);
            for (float v : LSR) if (!std::isfinite(v)) ok = false;
            if (ok) {
                mat = {
                    LSR[0], LSR[1], LSR[2], tx,
                    LSR[3], LSR[4], LSR[5], ty,
                    LSR[6], LSR[7], LSR[8], tz,
                    0.0f,   0.0f,   0.0f,   1.0f,
                };
            }
        }
    };

    auto parse_one_entity = [&](auto&& self, const nbt::NbtCompound* c,
                                const WorldEntity* host_parent, int depth) -> void {
        if (c == nullptr || depth > 8) {
            return;
        }
        const auto* id_str = c->get_string("id");
        if (id_str == nullptr || id_str->empty()) {
            return;
        }

        WorldEntity e{};
        e.id = normalize_entity_id(*id_str);
        if (host_parent != nullptr) {
            // Minecraft Passengers inherit their vehicle's live world position; their stored NBT `Pos`
            // is stale (often [0,0,0] from spawn time in BDStudio/Axiom display assemblies) and must NOT override host_parent!
            e.x = host_parent->x;
            e.y = host_parent->y;
            e.z = host_parent->z;
        } else if (const auto* pos = c->get_list("Pos"); pos != nullptr && pos->size() >= 3) {
            if (auto px = read_num(pos->items[0]); px && std::isfinite(*px)) e.x = *px;
            if (auto py = read_num(pos->items[1]); py && std::isfinite(*py)) e.y = *py;
            if (auto pz = read_num(pos->items[2]); pz && std::isfinite(*pz)) e.z = *pz;
        }
        if (const auto* rot = c->get_list("Rotation"); rot != nullptr && rot->size() >= 2) {
            if (auto ry = read_num(rot->items[0]); ry && std::isfinite(*ry)) e.yaw_deg = static_cast<float>(*ry);
            if (auto rp = read_num(rot->items[1]); rp && std::isfinite(*rp)) e.pitch_deg = static_cast<float>(*rp);
        }

        if (const auto* bp_tag = c->get("block_pos")) {
            if (const auto* arr = bp_tag->as_int_array(); arr != nullptr && arr->size() >= 3) {
                e.has_tile_pos = true;
                e.tile_pos = BlockPos{(*arr)[0], (*arr)[1], (*arr)[2]};
            }
        }
        if (!e.has_tile_pos && c->contains("TileX") && c->contains("TileY") && c->contains("TileZ")) {
            e.has_tile_pos = true;
            e.tile_pos = BlockPos{
                c->get_int("TileX").value_or(0),
                c->get_int("TileY").value_or(0),
                c->get_int("TileZ").value_or(0),
            };
        }

        if (e.id == "minecraft:painting") {
            auto map_2d_to_3d = [](int f2d) noexcept -> int {
                switch (f2d) {
                    case 0: return 3;
                    case 1: return 4;
                    case 2: return 2;
                    case 3: return 5;
                    default: return 3;
                }
            };
            if (auto fb = c->get_byte("facing")) {
                const int v = static_cast<int>(*fb);
                if (data_version >= 4325 || v >= 4) {
                    e.facing = std::clamp(v, 2, 5);
                } else {
                    e.facing = map_2d_to_3d(v);
                }
            } else if (auto fb_old = c->get_byte("Facing")) {
                e.facing = map_2d_to_3d(static_cast<int>(*fb_old));
            } else if (auto dir_old = c->get_byte("Direction")) {
                e.facing = map_2d_to_3d(static_cast<int>(*dir_old));
            }
        } else {
            if (auto fb = c->get_byte("Facing")) {
                e.facing = static_cast<int>(*fb);
            } else if (auto fb2 = c->get_byte("facing")) {
                e.facing = static_cast<int>(*fb2);
            }
        }

        if (const auto* v = c->get_string("variant"); v != nullptr && !v->empty()) {
            e.variant = *v;
        } else if (const auto* m = c->get_string("Motive"); m != nullptr && !m->empty()) {
            e.variant = *m;
        } else if (const auto* t = c->get_string("Type"); t != nullptr && !t->empty()) {
            e.variant = *t;
        }

        if (const auto* itm = c->get_compound("Item")) {
            if (const auto* iid = itm->get_string("id"); iid != nullptr && !iid->empty()) {
                e.item_id = *iid;
            }
        }
        if (e.item_id.empty()) {
            if (const auto* itm = c->get_compound("item")) {
                if (const auto* iid = itm->get_string("id"); iid != nullptr && !iid->empty()) {
                    e.item_id = *iid;
                }
            }
        }
        if (e.id == "minecraft:block_display" || e.id == "minecraft:item_display") {
            e.has_display_data = true;
            parse_display_transformation(*c, e.display_matrix);
            if (const auto* bb = c->get_string("billboard")) {
                e.display_billboard = *bb;
            }
            if (const auto* idm = c->get_string("item_display")) {
                e.display_item_transform = *idm;
            }
            if (const auto* bs_tag = c->get("block_state")) {
                PaletteSchema schema = PaletteSchema::LegacyNameProperties;
                if (auto dec = decode_palette_entry(*bs_tag, schema)) {
                    e.display_block_state = std::move(dec.value());
                }
            }
        }
        if (auto ir = c->get_byte("ItemRotation")) {
            e.item_rotation = static_cast<int>(*ir) & 7;
        }
        if (auto inv = c->get_byte("Invisible")) {
            e.invisible = (*inv != 0);
        }
        if (auto sa = c->get_byte("ShowArms")) {
            e.show_arms = (*sa != 0);
        }
        if (auto nbp = c->get_byte("NoBasePlate")) {
            e.no_base_plate = (*nbp != 0);
        }
        if (auto sm = c->get_byte("Small")) {
            e.is_small = (*sm != 0);
        }
        if (auto sb = c->get_byte("ShowBottom")) {
            e.show_bottom = (*sb != 0);
        }
        if (auto col = c->get_byte("Color")) {
            const int cv = static_cast<int>(static_cast<std::uint8_t>(*col));
            e.color = (cv >= 0 && cv <= 15) ? static_cast<std::int8_t>(cv) : static_cast<std::int8_t>(-1);
        }
        if (auto af = c->get_byte("AttachFace")) {
            e.attach_face = std::clamp(static_cast<int>(*af), 0, 5);
        }
        if (const auto* cn = c->get_string("CustomName"); cn != nullptr && !cn->empty()) {
            e.custom_name = *cn;
        }
        if (c->get("Health") != nullptr &&
            e.id != "minecraft:armor_stand" &&
            e.id != "minecraft:shulker" &&
            e.id != "minecraft:end_crystal" &&
            e.id != "minecraft:player" &&
            e.id != "minecraft:item" &&
            e.id != "minecraft:experience_orb" &&
            e.id != "minecraft:arrow" &&
            e.id != "minecraft:spectral_arrow" &&
            e.id != "minecraft:trident" &&
            e.id != "minecraft:falling_block" &&
            e.id != "minecraft:tnt" &&
            e.id != "minecraft:painting" &&
            e.id != "minecraft:item_frame" &&
            e.id != "minecraft:glow_item_frame" &&
            e.id != "minecraft:marker" &&
            e.id != "minecraft:area_effect_cloud" &&
            e.id != "minecraft:leash_knot" &&
            e.id != "minecraft:interaction" &&
            !e.id.ends_with("minecart") &&
            !e.id.ends_with("boat") &&
            !e.id.ends_with("_raft") &&
            !e.id.ends_with("_display")) {
            e.is_living_mob = true;
        }

        const WorldEntity parent_copy = e;
        out.push_back(std::move(e));

        if (const auto* passengers = c->get_list("Passengers")) {
            for (const auto& pitem : passengers->items) {
                self(self, pitem.as_compound(), &parent_copy, depth + 1);
            }
        }
    };

    for (const auto& item : list.items) {
        parse_one_entity(parse_one_entity, item.as_compound(), nullptr, 0);
    }
    return out;
}

io::Result<ChunkData> decode_chunk_nbt(
    const nbt::NamedTag& root,
    BlockStateInterner& block_interner,
    BiomeInterner& biome_interner,
    std::uint8_t source_compression_id,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids) {
    const auto* comp = root.tag.as_compound();
    if (!comp) return io::make_error("Chunk NBT root is not Compound");

    const auto dv = comp->get_int("DataVersion");

    // Pre-1.18 Anvil chunks wrap payload inside root "Level" compound (1.2 - 1.17.1)
    if (const auto* level = comp->get_compound("Level"); level != nullptr && comp->get_list("sections") == nullptr) {
        return decode_legacy_level_chunk(*comp, *level, dv, block_interner, biome_interner, source_compression_id, fml_block_ids);
    }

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
    const BiomeInterner& biome_interner,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids,
    bool force_light_invalidation) {
    if (chunk.storage_format != ChunkStorageFormat::Modern118Plus) {
        return encode_legacy_level_chunk(
            chunk, block_interner, biome_interner, fml_block_ids, force_light_invalidation);
    }

    nbt::NbtCompound root = chunk.passthrough_root;
    root.set("DataVersion", nbt::NbtTag(chunk.data_version));
    root.set("xPos", nbt::NbtTag(chunk.pos.x));
    root.set("zPos", nbt::NbtTag(chunk.pos.z));
    root.set("yPos", nbt::NbtTag(chunk.y_pos));

    const bool invalidate_light = chunk.dirty || chunk.light_invalidation_only || force_light_invalidation;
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
                // DataVersion guard: pre-26.4 chunks (< 5119) require 4x4x4 (64 entries),
                // while 26.4-snapshot-1+ chunks (>= 5119) require 16x16x16 (4096 entries) whenever palette > 1.
                // Mismatched storage length causes Minecraft ChunkMap/SerializableChunkData to reject & regenerate the chunk.
                const bool target_per_block = (chunk.data_version >= kMinPerBlockBiomeDataVersion);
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
