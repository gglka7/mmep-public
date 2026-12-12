// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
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
