// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/hash.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/brush_ops.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct TempWorldGuard {
    std::filesystem::path dir;

    explicit TempWorldGuard(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_ws_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }

    ~TempWorldGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

mmep::world::RawChunkPayload make_test_chunk_payload(
    int cx,
    int cz,
    std::int32_t data_version,
    std::uint8_t comp_id,
    bool with_chest_be) {
    using namespace mmep::world;
    BlockStateInterner b_int;
    BiomeInterner bm_int;

    ChunkData c;
    c.pos = ChunkPos{cx, cz};
    c.data_version = data_version;
    c.source_compression_id = comp_id;
    c.passthrough_root.set("Status", mmep::nbt::NbtTag(std::string("minecraft:full")));
    c.passthrough_root.set("Heightmaps", mmep::nbt::NbtTag(mmep::nbt::NbtCompound{}));
    c.passthrough_root.set("isLightOn", mmep::nbt::NbtTag(static_cast<std::int8_t>(1)));

    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto chest = b_int.intern_simple("minecraft:chest");
    for (int x = 0; x < 4; ++x) {
        for (int z = 0; z < 4; ++z) {
            c.set_block(x, 64, z, stone);
        }
    }

    if (with_chest_be) {
        c.set_block(2, 64, 2, chest);
        mmep::nbt::NbtCompound be;
        be.set("id", mmep::nbt::NbtTag(std::string("minecraft:chest")));
        be.set("x", mmep::nbt::NbtTag(static_cast<std::int32_t>(cx * 16 + 2)));
        be.set("y", mmep::nbt::NbtTag(static_cast<std::int32_t>(64)));
        be.set("z", mmep::nbt::NbtTag(static_cast<std::int32_t>(cz * 16 + 2)));
        be.set("CustomName", mmep::nbt::NbtTag(std::string("LootBox")));
        auto be_wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
        REQUIRE(be_wire.ok());
        c.block_entities.push_back(
            RawBlockEntity{BlockPos{cx * 16 + 2, 64, cz * 16 + 2}, "minecraft:chest", be_wire.value()});
    }

    c.dirty = false; // Keep initial Heightmaps intact on disk
    auto nbt_res = encode_chunk_nbt(c, b_int, bm_int);
    REQUIRE(nbt_res.ok());
    auto wire_res = mmep::nbt::serialize_nbt(nbt_res.value());
    REQUIRE(wire_res.ok());

    return RawChunkPayload{comp_id, 1000, std::move(wire_res.value())};
}

mmep::world::RawChunkPayload make_test_poi_payload() {
    mmep::nbt::NbtCompound sec4;
    sec4.set("Valid", mmep::nbt::NbtTag(static_cast<std::int8_t>(1)));

    mmep::nbt::NbtCompound sections;
    sections.set("4", mmep::nbt::NbtTag(std::move(sec4)));

    mmep::nbt::NbtCompound root;
    root.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(4189)));
    root.set("Sections", mmep::nbt::NbtTag(std::move(sections)));

    auto wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
    REQUIRE(wire.ok());
    return mmep::world::RawChunkPayload{mmep::world::kChunkCompZlib, 1000, std::move(wire.value())};
}

} // namespace

TEST_CASE("discover_dimensions supports classic, 26.1+, and modded dimensions", "[world][session]") {
    TempWorldGuard tmp("dims");

    std::filesystem::create_directories(tmp.dir / "dimensions" / "minecraft" / "overworld" / "region");
    std::filesystem::create_directories(tmp.dir / "dimensions" / "examplemod" / "sky_realm" / "region");
    std::filesystem::create_directories(tmp.dir / "DIM-1" / "region");

    const auto dims = mmep::world::discover_dimensions(tmp.dir);
    REQUIRE(dims.size() == 3);
    REQUIRE(dims[0].id == "minecraft:overworld");

    bool found_mod = false;
    bool found_nether = false;
    for (const auto& d : dims) {
        if (d.id == "examplemod:sky_realm") found_mod = true;
        if (d.id == "minecraft:the_nether") found_nether = true;
    }
    REQUIRE(found_mod);
    REQUIRE(found_nether);
}

TEST_CASE("WorldSession edits, BlockEntity Undo/Redo, LRU pinning, POI invalidation, and save", "[world][session]") {
    using namespace mmep::world;
    TempWorldGuard tmp("full_cycle");

    const auto region_dir = tmp.dir / "region";
    const auto poi_dir = tmp.dir / "poi";
    std::filesystem::create_directories(region_dir);
    std::filesystem::create_directories(poi_dir);

    // Seed region r.0.0.mca with 3 LZ4 chunks (chunk 0,0 has a chest BlockEntity at 2,64,2)
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_chunks;
    seed_chunks[{0, 0}] = make_test_chunk_payload(0, 0, 4189, kChunkCompLz4, true);
    seed_chunks[{1, 0}] = make_test_chunk_payload(1, 0, 4189, kChunkCompLz4, false);
    seed_chunks[{2, 0}] = make_test_chunk_payload(2, 0, 4189, kChunkCompLz4, false);
    REQUIRE(write_region_chunks_atomic(region_dir / "r.0.0.mca", RegionPos{0, 0}, seed_chunks).ok());

    // Seed POI region r.0.0.mca with Valid: 1 at chunk (0,0)
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_poi;
    seed_poi[{0, 0}] = make_test_poi_payload();
    REQUIRE(write_region_chunks_atomic(poi_dir / "r.0.0.mca", RegionPos{0, 0}, seed_poi).ok());

    WorldSessionOptions opts;
    opts.read_only = false;
    opts.create_region_backup_on_save = true;
    opts.max_cache_bytes = 1; // Aggressive limit to prove dirty chunks stay pinned while clean ones evict

    auto session_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(session_res.ok());
    auto& ws = *session_res.value();

    // Concurrent write session must be blocked by session.lock, while read-only succeeds
    REQUIRE_FALSE(WorldSession::open(tmp.dir, "minecraft:overworld", opts).ok());
    WorldSessionOptions ro_opts;
    ro_opts.read_only = true;
    REQUIRE(WorldSession::open(tmp.dir, "minecraft:overworld", ro_opts).ok());

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");

    // 1. Replace box covering the chest at (2, 64, 2) -> BlockEntity must be removed
    auto fill = ws.fill_box(BlockPos{1, 64, 1}, BlockPos{2, 64, 2}, gold);
    REQUIRE(fill.ok());
    REQUIRE(fill.value().blocks_changed == 4);
    REQUIRE(fill.value().block_entities_removed == 1);
    REQUIRE(ws.can_undo());

    auto c00 = ws.get_chunk(ChunkPos{0, 0});
    REQUIRE(c00.ok());
    REQUIRE(c00.value()->block_entities.empty());

    // 2. Undo must restore BOTH the chest block AND its raw BlockEntity inventory!
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.can_redo());
    auto restored_block = ws.get_block(BlockPos{2, 64, 2});
    REQUIRE(restored_block.ok());
    REQUIRE(ws.block_interner().get(restored_block.value()).id == "minecraft:chest");
    REQUIRE(c00.value()->block_entities.size() == 1);
    REQUIRE(c00.value()->block_entities[0].id == "minecraft:chest");

    // 3. Redo applies the gold box again
    REQUIRE(ws.redo().ok());
    REQUIRE(ws.block_interner().get(ws.get_block(BlockPos{2, 64, 2}).value()).id == "minecraft:gold_block");
    REQUIRE(c00.value()->block_entities.empty());

    // 4. Touching clean chunks (1,0) and (2,0) with tiny max_cache_bytes must evict clean chunks
    //    but NEVER evict dirty chunk (0,0)
    REQUIRE(ws.get_chunk(ChunkPos{1, 0}).ok());
    REQUIRE(ws.get_chunk(ChunkPos{2, 0}).ok());
    REQUIRE(ws.dirty_chunk_count() == 1);
    REQUIRE(ws.loaded_chunk_count() <= 2);

    // 5. Save dirty chunks -> creates .mmep.bak, saves LZ4 chunk, invalidates POI Valid=0
    auto save_res = ws.save_dirty_chunks();
    REQUIRE(save_res.ok());
    REQUIRE(save_res.value().regions_written == 1);
    REQUIRE(save_res.value().chunks_written == 1);
    REQUIRE(save_res.value().backups_created == 1);
    REQUIRE(save_res.value().poi_regions_invalidated == 1);
    REQUIRE(std::filesystem::exists(region_dir / "r.0.0.mca.mmep.bak"));

    // Verify POI chunk was marked Valid = 0
    auto poi_raw = read_region_chunk(poi_dir / "r.0.0.mca", RegionPos{0, 0}, 0, 0);
    REQUIRE(poi_raw.ok());
    REQUIRE(poi_raw.value().has_value());
    auto poi_nbt = mmep::nbt::parse_nbt_raw(poi_raw.value()->uncompressed_nbt);
    REQUIRE(poi_nbt.ok());
    const auto* poi_sec4 = poi_nbt.value().tag.as_compound()->get_compound("Sections")->get_compound("4");
    REQUIRE(poi_sec4 != nullptr);
    REQUIRE(poi_sec4->get_byte("Valid") == static_cast<std::int8_t>(0));

    // Release session and reopen fresh from disk to verify persistence and preserved LZ4 compression
    session_res.value().reset();

    auto ws2_res = WorldSession::open(tmp.dir, "minecraft:overworld", ro_opts);
    REQUIRE(ws2_res.ok());
    auto& ws2 = *ws2_res.value();

    auto b_after = ws2.get_block(BlockPos{2, 64, 2});
    REQUIRE(b_after.ok());
    REQUIRE(ws2.block_interner().get(b_after.value()).id == "minecraft:gold_block");

    auto c_reloaded = ws2.get_chunk(ChunkPos{0, 0});
    REQUIRE(c_reloaded.ok());
    REQUIRE(c_reloaded.value()->source_compression_id == kChunkCompLz4);
    REQUIRE(c_reloaded.value()->data_version == 4189);
    REQUIRE(c_reloaded.value()->block_entities.empty());
}

TEST_CASE("3D BrushOps support Cube, Sphere, Smooth, Biome, Masks, and COW Undo/Redo", "[world][brush]") {
    using namespace mmep::world;
    TempWorldGuard tmp("brushes");

    const auto region_dir = tmp.dir / "region";
    std::filesystem::create_directories(region_dir);

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_chunks;
    seed_chunks[{0, 0}] = make_test_chunk_payload(0, 0, 4189, kChunkCompZlib, false);
    REQUIRE(write_region_chunks_atomic(region_dir / "r.0.0.mca", RegionPos{0, 0}, seed_chunks).ok());

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    const auto dirt = ws.block_interner().intern_simple("minecraft:dirt");
    const auto oak = ws.block_interner().intern_simple("minecraft:oak_planks");
    const auto desert = ws.biome_interner().intern("minecraft:desert");

    // 1. Cube brush with only_air mask: should fill air without overwriting existing stone floor
    REQUIRE(ws.fill_box(BlockPos{0, 60, 0}, BlockPos{15, 62, 15}, stone).ok());
    BrushMask mask_air{};
    mask_air.only_air = true;
    auto cube_res = apply_shape_brush(ws, BlockPos{8, 63, 8}, BrushShape::Cube, 1, dirt, mask_air);
    REQUIRE(cube_res.ok());
    REQUIRE(cube_res.value().has_dirty_bounds);
    REQUIRE(cube_res.value().stats.blocks_changed == 18); // 3x2x3 above y=62 (y=63,64); y=62 stone untouched
    REQUIRE(ws.get_block(BlockPos{8, 62, 8}).value() == stone);
    REQUIRE(ws.get_block(BlockPos{8, 63, 8}).value() == dirt);

    // Undo restores all 18 blocks cleanly
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{8, 63, 8}).value() == kAirStateId);

    // 2. Sphere brush with only_non_air + target_block_id mask
    BrushMask mask_stone{};
    mask_stone.only_non_air = true;
    mask_stone.target_block_id = "minecraft:stone";
    auto sph_res = apply_shape_brush(ws, BlockPos{8, 62, 8}, BrushShape::Sphere, 2, oak, mask_stone);
    REQUIRE(sph_res.ok());
    REQUIRE(sph_res.value().stats.blocks_changed > 0);
    REQUIRE(ws.get_block(BlockPos{8, 62, 8}).value() == oak);
    REQUIRE(ws.get_block(BlockPos{8, 63, 8}).value() == kAirStateId); // air above stays air
    REQUIRE(ws.get_block(BlockPos{6, 60, 6}).value() == stone);       // outside sphere stays stone

    // 3. Smooth brush: erodes a 1-block protruding spike and fills a 1-block pit while keeping flat ground
    REQUIRE(ws.fill_box(BlockPos{0, 60, 0}, BlockPos{15, 62, 15}, stone).ok());
    REQUIRE(ws.set_block(BlockPos{5, 63, 5}, dirt).ok());       // spike above flat ground
    REQUIRE(ws.set_block(BlockPos{10, 62, 10}, kAirStateId).ok()); // 1-block pit in flat ground
    auto smooth_res = apply_smooth_brush(ws, BlockPos{8, 62, 8}, 5, 1);
    REQUIRE(smooth_res.ok());
    REQUIRE(ws.get_block(BlockPos{5, 63, 5}).value() == kAirStateId); // spike eroded
    REQUIRE(ws.get_block(BlockPos{10, 62, 10}).value() == stone);     // pit filled with majority stone
    REQUIRE(ws.get_block(BlockPos{8, 62, 8}).value() == stone);       // flat plane preserved
    REQUIRE(ws.get_block(BlockPos{8, 63, 8}).value() == kAirStateId); // air above plane preserved

    // 4. Biome brush with clip_to_box mask
    BrushMask clip_mask{};
    clip_mask.clip_to_box = true;
    clip_mask.clip_min = BlockPos{4, 60, 4};
    clip_mask.clip_max = BlockPos{8, 64, 8};
    auto bio_res = apply_biome_brush(ws, BlockPos{6, 62, 6}, 4, desert, true, 60, 64, clip_mask);
    REQUIRE(bio_res.ok());
    REQUIRE(bio_res.value().stats.blocks_changed > 0);
    REQUIRE(ws.get_biome(BlockPos{6, 62, 6}).value() == desert);
    REQUIRE(ws.get_biome(BlockPos{12, 62, 12}).value() != desert);
}

TEST_CASE("Crash-recovery autosave snapshot writes and restores dirty chunks without touching .mca", "[world][autosave]") {
    using namespace mmep::world;
    TempWorldGuard tmp("autosave");

    const auto region_dir = tmp.dir / "region";
    const auto snap_dir = tmp.dir / "autosave_snap";
    std::filesystem::create_directories(region_dir);

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_chunks;
    seed_chunks[{0, 0}] = make_test_chunk_payload(0, 0, 4189, kChunkCompZlib, false);
    REQUIRE(write_region_chunks_atomic(region_dir / "r.0.0.mca", RegionPos{0, 0}, seed_chunks).ok());

    {
        auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
        REQUIRE(ws_res.ok());
        auto& ws = *ws_res.value();

        const auto emerald = ws.block_interner().intern_simple("minecraft:emerald_block");
        REQUIRE(ws.set_block(BlockPos{4, 65, 4}, emerald).ok());
        REQUIRE(ws.dirty_chunk_count() == 1);

        // Save crash-recovery snapshot (does NOT write to r.0.0.mca and keeps chunk dirty)
        auto snap_res = ws.write_autosave_snapshot(snap_dir);
        REQUIRE(snap_res.ok());
        REQUIRE(snap_res.value() == 1);
        REQUIRE(ws.dirty_chunk_count() == 1);
        // Simulate abrupt crash: drop WorldSession without calling save_dirty_chunks()!
    }

    // Reopen fresh session: original .mca must still have air at (4,65,4)
    auto ws2_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws2_res.ok());
    auto& ws2 = *ws2_res.value();
    REQUIRE(ws2.get_block(BlockPos{4, 65, 4}).value() == kAirStateId);

    // Inspect autosave snapshot
    auto info_res = inspect_autosave_snapshot(snap_dir);
    REQUIRE(info_res.ok());
    REQUIRE(info_res.value().has_value());
    REQUIRE(info_res.value()->dimension_id == "minecraft:overworld");
    REQUIRE(info_res.value()->chunks.size() == 1);
    REQUIRE(info_res.value()->chunks[0] == ChunkPos{0, 0});

    // Restore snapshot -> emerald_block is back and marked dirty for normal save!
    auto rest_res = ws2.restore_autosave_snapshot(snap_dir);
    REQUIRE(rest_res.ok());
    REQUIRE(rest_res.value() == 1);
    REQUIRE(ws2.dirty_chunk_count() == 1);
    const auto blk = ws2.get_block(BlockPos{4, 65, 4}).value();
    REQUIRE(ws2.block_interner().get(blk).id == "minecraft:emerald_block");

    clear_autosave_snapshot(snap_dir);
    auto after_clear = inspect_autosave_snapshot(snap_dir);
    REQUIRE(after_clear.ok());
    REQUIRE_FALSE(after_clear.value().has_value());
}

TEST_CASE("Multithreaded bulk Fill, predicate Replace, and Biome operations work across many chunks with Undo", "[world][parallel]") {
    using namespace mmep::world;
    TempWorldGuard tmp("parallel_bulk");

    const auto region_dir = tmp.dir / "region";
    std::filesystem::create_directories(region_dir);

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_chunks;
    std::vector<ChunkPos> existing;
    for (int cz = 0; cz < 4; ++cz) {
        for (int cx = 0; cx < 4; ++cx) {
            seed_chunks[{cx, cz}] = make_test_chunk_payload(cx, cz, 4189, kChunkCompZlib, false);
            existing.push_back(ChunkPos{cx, cz});
        }
    }
    REQUIRE(write_region_chunks_atomic(region_dir / "r.0.0.mca", RegionPos{0, 0}, seed_chunks).ok());

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    const auto jungle = ws.biome_interner().intern("minecraft:jungle");

    // 1. Parallel Fill across all 16 chunks (64x32x64 = 131072 blocks)
    std::size_t progress_calls = 0;
    BulkEditOptions opts{};
    opts.thread_count = 4;
    opts.existing_chunks_filter = &existing;
    opts.on_progress = [&](std::size_t, std::size_t, std::size_t) { ++progress_calls; };

    auto fill_res = ws.fill_box_parallel(BlockPos{0, 48, 0}, BlockPos{63, 79, 63}, stone, opts);
    REQUIRE(fill_res.ok());
    REQUIRE(fill_res.value().chunks_touched == 16);
    REQUIRE(fill_res.value().blocks_changed > 60000);
    REQUIRE(progress_calls >= 1);
    REQUIRE(ws.get_block(BlockPos{50, 70, 50}).value() == stone);

    // 2. Parallel predicate Replace (stone -> gold_block)
    auto rep_res = ws.replace_matching_box_parallel(
        BlockPos{0, 64, 0},
        BlockPos{63, 79, 63},
        [stone](RuntimeStateId sid) { return sid == stone; },
        gold,
        opts);
    REQUIRE(rep_res.ok());
    REQUIRE(rep_res.value().chunks_touched == 16);
    REQUIRE(ws.get_block(BlockPos{50, 70, 50}).value() == gold);
    REQUIRE(ws.get_block(BlockPos{50, 50, 50}).value() == stone);

    // 3. Parallel Clear to Air across full 16-chunk box
    auto clr_res = ws.fill_box_parallel(BlockPos{0, 48, 0}, BlockPos{63, 79, 63}, kAirStateId, opts);
    REQUIRE(clr_res.ok());
    REQUIRE(clr_res.value().chunks_touched == 16);
    REQUIRE(ws.get_block(BlockPos{50, 70, 50}).value() == kAirStateId);

    // Undo restores gold_block and stone cleanly!
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{50, 70, 50}).value() == gold);
    REQUIRE(ws.get_block(BlockPos{50, 50, 50}).value() == stone);

    // 4. Parallel Biome Fill
    auto bio_res = ws.set_biome_box_parallel(BlockPos{0, 48, 0}, BlockPos{63, 79, 63}, jungle, opts);
    REQUIRE(bio_res.ok());
    REQUIRE(bio_res.value().chunks_touched == 16);
    REQUIRE(ws.get_biome(BlockPos{50, 70, 50}).value() == jungle);
}

TEST_CASE("Parallel bulk edits skip corrupt or missing-mcc chunks cleanly when configured", "[world][parallel][resilience]") {
    using namespace mmep::world;
    TempWorldGuard tmp("corrupt_mcc");

    const auto region_dir = tmp.dir / "region";
    std::filesystem::create_directories(region_dir);
    const auto mca_path = region_dir / "r.0.0.mca";

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed_chunks;
    seed_chunks[{0, 0}] = make_test_chunk_payload(0, 0, 4189, kChunkCompZlib, false);
    seed_chunks[{1, 0}] = make_test_chunk_payload(1, 0, 4189, kChunkCompZlib, false);
    REQUIRE(write_region_chunks_atomic(mca_path, RegionPos{0, 0}, seed_chunks).ok());

    // Mark chunk (1,0) as external .mcc (bit 0x80) without creating c.1.0.mcc on disk
    auto raw_mca = mmep::io::read_file_bytes(mca_path);
    REQUIRE(raw_mca.ok());
    auto& bytes = raw_mca.value();
    const std::size_t slot1_off = 1 * 4;
    const std::uint32_t loc = (static_cast<std::uint32_t>(bytes[slot1_off]) << 24U) |
                              (static_cast<std::uint32_t>(bytes[slot1_off + 1]) << 16U) |
                              (static_cast<std::uint32_t>(bytes[slot1_off + 2]) << 8U) |
                              static_cast<std::uint32_t>(bytes[slot1_off + 3]);
    const std::size_t chunk_off = static_cast<std::size_t>(loc >> 8U) * 4096ULL;
    REQUIRE(chunk_off + 5 <= bytes.size());
    bytes[chunk_off + 4] |= kChunkCompExternalFlag;
    {
        std::ofstream out(mca_path, std::ios::binary | std::ios::trunc);
        REQUIRE(out.good());
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    const auto desert = ws.biome_interner().intern("minecraft:desert");

    // Strict mode (skip_corrupt_chunks = false) must fail on missing .mcc
    BulkEditOptions strict_opts{};
    strict_opts.thread_count = 2;
    strict_opts.skip_corrupt_chunks = false;
    auto strict_res = ws.fill_box_parallel(BlockPos{0, 64, 0}, BlockPos{20, 64, 3}, gold, strict_opts);
    REQUIRE_FALSE(strict_res.ok());

    // Resilient mode (default skip_corrupt_chunks = true) succeeds on healthy chunk (0,0) and reports 1 skipped chunk
    BulkEditOptions safe_opts{};
    safe_opts.thread_count = 2;
    safe_opts.skip_corrupt_chunks = true;

    auto fill_res = ws.fill_box_parallel(BlockPos{0, 64, 0}, BlockPos{20, 64, 3}, gold, safe_opts);
    REQUIRE(fill_res.ok());
    REQUIRE(fill_res.value().chunks_touched == 1);
    REQUIRE(fill_res.value().chunks_skipped_errors == 1);
    REQUIRE_FALSE(fill_res.value().first_chunk_error.empty());
    REQUIRE(ws.get_block(BlockPos{1, 64, 1}).value() == gold);

    // Replace matching in resilient mode
    auto rep_res = ws.replace_matching_box_parallel(
        BlockPos{0, 64, 0},
        BlockPos{20, 64, 3},
        [gold](RuntimeStateId sid) { return sid == gold; },
        stone,
        safe_opts);
    REQUIRE(rep_res.ok());
    REQUIRE(rep_res.value().chunks_touched == 1);
    REQUIRE(rep_res.value().chunks_skipped_errors == 1);
    REQUIRE(ws.get_block(BlockPos{1, 64, 1}).value() == stone);

    // Biome edit in resilient mode
    auto bio_res = ws.set_biome_box_parallel(BlockPos{0, 64, 0}, BlockPos{20, 64, 3}, desert, safe_opts);
    REQUIRE(bio_res.ok());
    REQUIRE(bio_res.value().chunks_touched == 1);
    REQUIRE(bio_res.value().chunks_skipped_errors == 1);
    REQUIRE(ws.get_biome(BlockPos{1, 64, 1}).value() == desert);

    // Undo cleanly reverts biome and replace on chunk (0,0)
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{1, 64, 1}).value() == gold);
}
