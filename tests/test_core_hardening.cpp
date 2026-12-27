// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/brush_ops.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/edit_layers.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

struct TempHardeningDir {
    std::filesystem::path dir;

    explicit TempHardeningDir(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_hard_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }

    ~TempHardeningDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

mmep::world::RawChunkPayload make_simple_chunk(int cx, int cz, std::int32_t dv = 4189, int extra_high_y = -1) {
    using namespace mmep::world;
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{cx, cz};
    c.data_version = dv;
    const auto stone = b_int.intern_simple("minecraft:stone");
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            c.set_block(x, 64, z, stone);
        }
    }
    if (extra_high_y >= 0) {
        c.set_block(0, extra_high_y, 0, stone);
    }
    auto nbt_res = encode_chunk_nbt(c, b_int, bm_int);
    REQUIRE(nbt_res.ok());
    auto wire = mmep::nbt::serialize_nbt(nbt_res.value());
    REQUIRE(wire.ok());
    return RawChunkPayload{kChunkCompZlib, 1000, std::move(wire.value())};
}

} // namespace

TEST_CASE("Durable atomic file write replaces target safely and leaves no temp files", "[io][hardening]") {
    TempHardeningDir tmp("atomic");
    const auto target = tmp.dir / "nested" / "sub" / "world.dat";

    const std::vector<std::uint8_t> v1 = {'M', 'M', 'E', 'P', '_', '1'};
    const std::vector<std::uint8_t> v2 = {'M', 'M', 'E', 'P', '_', 'V', '2', '!'};

    REQUIRE(mmep::io::write_file_atomic_durable(target, v1).ok());
    auto r1 = mmep::io::read_file_bytes(target);
    REQUIRE(r1.ok());
    REQUIRE(r1.value() == v1);

    REQUIRE(mmep::io::write_file_atomic_durable(target, v2).ok());
    auto r2 = mmep::io::read_file_bytes(target);
    REQUIRE(r2.ok());
    REQUIRE(r2.value() == v2);

    // Ensure zero leftover .tmp files in parent directory
    int file_count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(target.parent_path())) {
        ++file_count;
        REQUIRE(entry.path().filename() == "world.dat");
    }
    REQUIRE(file_count == 1);
}

TEST_CASE("SessionLock detects external session.lock takeover and blocks unsafe save", "[world][hardening]") {
    using namespace mmep::world;
    TempHardeningDir tmp("lock_takeover");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    REQUIRE(ws.set_block(BlockPos{1, 64, 1}, gold).ok());
    REQUIRE(ws.dirty_chunk_count() == 1);

    // Simulate an external Minecraft client attempting to take over session.lock with a new timestamp
    {
        const auto lock_file = tmp.dir / "session.lock";
        std::error_code ec;
#ifdef _WIN32
        // On Windows, SessionLock holds an OS-level mandatory LockFileEx lock without FILE_SHARE_DELETE,
        // so external removal or overwrite of session.lock is blocked directly by the kernel.
        REQUIRE_FALSE(std::filesystem::remove(lock_file, ec));
        REQUIRE(SessionLock::is_locked(tmp.dir));
        REQUIRE_FALSE(SessionLock::acquire(tmp.dir).ok());
        REQUIRE(ws.save_dirty_chunks().ok());
        return;
#else
        std::filesystem::remove(lock_file, ec);
        std::ofstream out(lock_file, std::ios::binary | std::ios::trunc);
        const char fake_ts[8] = {0x00, 0x00, 0x01, 0x7F, 0x11, 0x22, 0x33, 0x44};
        out.write(fake_ts, 8);
#endif
    }

    // Save MUST abort without overwriting r.0.0.mca!
    auto save_res = ws.save_dirty_chunks();
    REQUIRE_FALSE(save_res.ok());
    REQUIRE(ws.dirty_chunk_count() == 1);

    // Verify r.0.0.mca on disk still has original stone (uncorrupted)
    WorldSessionOptions ro;
    ro.read_only = true;
    auto check_ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(check_ws.ok());
    const auto disk_blk = check_ws.value()->get_block(BlockPos{1, 64, 1});
    REQUIRE(disk_blk.ok());
    REQUIRE(check_ws.value()->block_interner().get(disk_blk.value()).id == "minecraft:stone");
}

TEST_CASE("WorldSession adaptive undo memory budget trims old steps while preserving latest undo", "[world][hardening]") {
    using namespace mmep::world;
    TempHardeningDir tmp("undo_budget");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    WorldSessionOptions opts;
    opts.max_undo_steps = 128;
    opts.max_undo_bytes = 20ULL * 1024ULL; // Very tight 20 KiB budget to exercise eviction
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    const auto diamond = ws.block_interner().intern_simple("minecraft:diamond_block");

    // Create 12 distinct edits across different sections (each section is ~4-8 KiB)
    for (int i = 0; i < 12; ++i) {
        const std::int32_t y = -48 + i * 16;
        REQUIRE(ws.set_block(BlockPos{i % 16, y, i % 16}, (i == 11) ? diamond : stone).ok());
    }

    // Oldest steps must have been evicted to stay near budget, while keeping at least the latest step!
    REQUIRE(ws.undo_count() >= 1);
    REQUIRE(ws.undo_count() < 12);
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{11, -48 + 11 * 16, 11}).value() == kAirStateId);
}

TEST_CASE("Adaptive dimension height bounds, datapack Y expansion, clipboard trim and Y clipping", "[world][hardening]") {
    using namespace mmep::world;
    TempHardeningDir tmp("heights");
    std::filesystem::create_directories(tmp.dir / "region");
    std::filesystem::create_directories(tmp.dir / "DIM-1" / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> ow_seed;
    ow_seed[{0, 0}] = make_simple_chunk(0, 0, 4189, -1);
    ow_seed[{1, 0}] = make_simple_chunk(1, 0, 4189, 390); // Tall datapack chunk up to Y=399!
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, ow_seed).ok());

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> nether_seed;
    nether_seed[{0, 0}] = make_simple_chunk(0, 0, 4189, -1);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "DIM-1" / "region" / "r.0.0.mca", RegionPos{0, 0}, nether_seed).ok());

    // Nether starts at [0..255]
    {
        WorldSessionOptions ro;
        ro.read_only = true;
        auto nws = WorldSession::open(tmp.dir, "minecraft:the_nether", ro);
        REQUIRE(nws.ok());
        REQUIRE(nws.value()->min_valid_y() == 0);
        REQUIRE(nws.value()->max_valid_y() == 255);
    }

    // Overworld starts at [-64..319]
    auto ow_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ow_res.ok());
    auto& ow = *ow_res.value();
    REQUIRE(ow.min_valid_y() == -64);
    REQUIRE(ow.max_valid_y() == 319);

    // Pasting a 2x10x2 solid pillar at Y=315 must clip Y=320..324 gracefully without creating invalid sections
    VoxelClipboard clip;
    clip.width = 4;
    clip.height = 12;
    clip.length = 4;
    clip.palette.push_back(BlockState{"minecraft:air", {}, std::nullopt, false});
    clip.palette.push_back(BlockState{"minecraft:gold_block", {}, std::nullopt, false});
    clip.blocks.assign(clip.volume(), 0U);
    for (int y = 1; y <= 10; ++y) {
        clip.blocks[clip.index(1, y, 1)] = 1U;
        clip.blocks[clip.index(2, y, 2)] = 1U;
    }
    clip.source_offset = BlockPos{10, 20, 30};

    // Trim outer air layers -> 2x10x2 with updated source_offset (11, 21, 31)
    REQUIRE(clip.trim_empty_bounds());
    REQUIRE(clip.width == 2);
    REQUIRE(clip.height == 10);
    REQUIRE(clip.length == 2);
    REQUIRE(clip.source_offset == BlockPos{11, 21, 31});

    auto paste_res = paste_clipboard_into_session(ow, clip, BlockPos{2, 315, 2});
    REQUIRE(paste_res.ok());
    REQUIRE(paste_res.value().blocks_pasted == 10);    // 2 cols * 5 layers (Y=315..319)
    REQUIRE(paste_res.value().blocks_clipped_y == 10); // 2 cols * 5 layers (Y=320..324) clipped!
    REQUIRE(ow.get_block(BlockPos{2, 319, 2}).value() != kAirStateId);
    REQUIRE(ow.get_block(BlockPos{2, 320, 2}).value() == kAirStateId);

    // Loading datapack chunk (1,0) with section Y=384..399 automatically adapts max_valid_y()!
    REQUIRE(ow.get_chunk(ChunkPos{1, 0}).ok());
    REQUIRE(ow.max_valid_y() >= 399);
}

TEST_CASE("BrushOps handles radius > 32, Y clamping, and skips corrupt .mcc neighbors cleanly", "[world][brush][hardening]") {
    using namespace mmep::world;
    TempHardeningDir tmp("brush_hard");
    std::filesystem::create_directories(tmp.dir / "region");
    const auto mca = tmp.dir / "region" / "r.0.0.mca";

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0);
    seed[{1, 0}] = make_simple_chunk(1, 0); // Will be corrupted with missing .mcc
    seed[{2, 0}] = make_simple_chunk(2, 0);
    REQUIRE(write_region_chunks_atomic(mca, RegionPos{0, 0}, seed).ok());

    // Corrupt chunk (1,0) by setting external .mcc flag without creating c.1.0.mcc
    auto mca_bytes = mmep::io::read_file_bytes(mca);
    REQUIRE(mca_bytes.ok());
    auto& bytes = mca_bytes.value();
    const std::uint32_t loc1 = (static_cast<std::uint32_t>(bytes[4]) << 24U) |
                               (static_cast<std::uint32_t>(bytes[5]) << 16U) |
                               (static_cast<std::uint32_t>(bytes[6]) << 8U) |
                               static_cast<std::uint32_t>(bytes[7]);
    const std::size_t off1 = static_cast<std::size_t>(loc1 >> 8U) * 4096ULL;
    bytes[off1 + 4] |= kChunkCompExternalFlag;
    REQUIRE(mmep::io::write_file_atomic_durable(mca, bytes).ok());

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();
    const auto emerald = ws.block_interner().intern_simple("minecraft:emerald_block");

    // Apply radius-40 cube brush centered at (0, -64, 0) -> must reach chunk (2,0) (x=32..40),
    // skip corrupt chunk (1,0) without aborting, and clamp Y >= -64!
    auto bres = apply_shape_brush(ws, BlockPos{0, -64, 0}, BrushShape::Cube, 40, emerald);
    REQUIRE(bres.ok());
    REQUIRE(bres.value().stats.chunks_skipped_errors >= 1);
    REQUIRE(bres.value().stats.chunks_touched == 2); // chunk (0,0) and chunk (2,0)
    REQUIRE(bres.value().dirty_min.y == -64);        // Never went below min_valid_y!
    REQUIRE(ws.get_block(BlockPos{38, -64, 0}).value() == emerald); // Radius 40 reached > 32!
    REQUIRE(ws.get_block(BlockPos{0, -65, 0}).value() == kAirStateId);
}

TEST_CASE("ResourceLocation validator normalizes human typos and rejects invalid IDs", "[world][hardening]") {
    using namespace mmep::world;

    auto ok1 = normalize_and_validate_resource_id("  Oak_Planks \t");
    REQUIRE(ok1.ok());
    REQUIRE(ok1.value() == "minecraft:oak_planks");

    auto ok2 = normalize_and_validate_resource_id("Create:Mechanical/Belt_1");
    REQUIRE(ok2.ok());
    REQUIRE(ok2.value() == "create:mechanical/belt_1");

    REQUIRE_FALSE(normalize_and_validate_resource_id("").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id("   ").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id(":stone").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id("minecraft:").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id("a:b:c").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id("minecraft:bad block").ok());
    REQUIRE_FALSE(normalize_and_validate_resource_id("minecraft:камень").ok());
}

TEST_CASE("Adversarial & fuzz inputs never crash NBT, RegionFile, or Sponge .schem parsers", "[fuzz][hardening]") {
    TempHardeningDir tmp("fuzz");

    // 1. Deterministic fuzz corpus across NBT and .schem parsers (runs under ASan + UBSan)
    std::mt19937 rng(0xC0FFEE42U);
    for (int iter = 0; iter < 256; ++iter) {
        const std::size_t len = static_cast<std::size_t>(rng() % 256);
        std::vector<std::uint8_t> buf(len);
        for (auto& b : buf) {
            b = static_cast<std::uint8_t>(rng() & 0xFFU);
        }
        (void)mmep::nbt::parse_nbt_auto(buf);
        (void)mmep::exporter::import_schem_bytes(buf);
    }

    // 2. Schematic volume bomb (32767 x 32767 x 32767) must be rejected instantly with zero OOM
    {
        mmep::nbt::NbtCompound pal;
        pal.set("minecraft:stone", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
        mmep::nbt::NbtCompound bomb;
        bomb.set("Version", mmep::nbt::NbtTag(static_cast<std::int32_t>(2)));
        bomb.set("Width", mmep::nbt::NbtTag(static_cast<std::int16_t>(32767)));
        bomb.set("Height", mmep::nbt::NbtTag(static_cast<std::int16_t>(32767)));
        bomb.set("Length", mmep::nbt::NbtTag(static_cast<std::int16_t>(32767)));
        bomb.set("Palette", mmep::nbt::NbtTag(std::move(pal)));
        bomb.set("BlockData", mmep::nbt::NbtTag(mmep::nbt::ByteArray{0}));
        auto wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"Schematic", mmep::nbt::NbtTag(std::move(bomb))});
        REQUIRE(wire.ok());
        REQUIRE_FALSE(mmep::exporter::import_schem_bytes(wire.value()).ok());
    }

    // 3. Malformed .mca region files (0-byte, truncated header, out-of-EOF sector, bogus compression ID, plen=0xFFFFFFFF)
    {
        const auto mca0 = tmp.dir / "r.0.0.mca";
        REQUIRE(mmep::io::write_file_atomic_durable(mca0, {}).ok());
        REQUIRE_FALSE(mmep::world::list_region_chunks(mca0).ok());
        REQUIRE_FALSE(mmep::world::read_region_chunk(mca0, mmep::world::RegionPos{0, 0}, 0, 0).ok());

        std::vector<std::uint8_t> corrupt_mca(12288, 0);
        // Slot 0 points to sector 2 (offset 8192), count 1, but payload length = 0xFFFFFFFF
        corrupt_mca[0] = 0x00; corrupt_mca[1] = 0x00; corrupt_mca[2] = 0x02; corrupt_mca[3] = 0x01;
        corrupt_mca[8192] = 0xFF; corrupt_mca[8193] = 0xFF; corrupt_mca[8194] = 0xFF; corrupt_mca[8195] = 0xFF;
        corrupt_mca[8196] = 2; // zlib
        // Slot 1 points past EOF (sector 5000)
        corrupt_mca[4] = 0x00; corrupt_mca[5] = 0x13; corrupt_mca[6] = 0x88; corrupt_mca[7] = 0x01;
        REQUIRE(mmep::io::write_file_atomic_durable(mca0, corrupt_mca).ok());

        auto keys = mmep::world::list_region_chunks(mca0);
        REQUIRE(keys.ok());
        REQUIRE_FALSE(mmep::world::read_region_chunk(mca0, mmep::world::RegionPos{0, 0}, 0, 0).ok());
        REQUIRE_FALSE(mmep::world::read_region_chunk(mca0, mmep::world::RegionPos{0, 0}, 1, 0).ok());
    }
}

TEST_CASE("Safe copy mode protects source world and save_as_world_copy writes isolated modified copy", "[world][hardening][safe_copy]") {
    using namespace mmep::world;
    TempHardeningDir tmp("safe_copy");
    const auto src_world = tmp.dir / "orig_world";
    const auto dst_world = tmp.dir / "saved_copy";
    std::filesystem::create_directories(src_world / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0, 3955);
    const auto src_mca = src_world / "region" / "r.0.0.mca";
    REQUIRE(write_region_chunks_atomic(src_mca, RegionPos{0, 0}, seed).ok());

    const auto before_bytes = mmep::io::read_file_bytes(src_mca);
    REQUIRE(before_bytes.ok());

    WorldSessionOptions opts;
    opts.safe_copy_mode = true;
    auto ws_res = WorldSession::open(src_world, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();
    REQUIRE(ws.is_safe_copy_mode());
    REQUIRE_FALSE(std::filesystem::exists(src_world / "session.lock"));

    const auto diamond = ws.block_interner().intern_simple("minecraft:diamond_block");
    REQUIRE(ws.set_block(BlockPos{2, 64, 2}, diamond).ok());
    REQUIRE(ws.dirty_chunk_count() == 1);

    // Direct overwrite must be blocked in safe copy mode unless explicitly allowed
    REQUIRE_FALSE(ws.save_dirty_chunks(false).ok());
    REQUIRE(ws.dirty_chunk_count() == 1);

    // Reject saving copy onto source directory or nested inside source directory
    REQUIRE_FALSE(ws.save_as_world_copy(src_world).ok());
    REQUIRE_FALSE(ws.save_as_world_copy(src_world / "nested_copy").ok());

    // Save into isolated world copy must succeed, leave source world byte-for-byte identical,
    // and preserve dirty flags in the source-bound session so edits aren't lost on LRU eviction!
    auto copy_res = ws.save_as_world_copy(dst_world);
    REQUIRE(copy_res.ok());
    REQUIRE(copy_res.value().chunks_written == 1);
    REQUIRE(ws.dirty_chunk_count() == 1);

    const auto after_bytes = mmep::io::read_file_bytes(src_mca);
    REQUIRE(after_bytes.ok());
    REQUIRE(after_bytes.value() == before_bytes.value());
    REQUIRE_FALSE(std::filesystem::exists(src_world / "session.lock"));

    // Verify copy actually contains the diamond edit
    WorldSessionOptions ro;
    ro.read_only = true;
    auto check_copy = WorldSession::open(dst_world, "minecraft:overworld", ro);
    REQUIRE(check_copy.ok());
    const auto b_copy = check_copy.value()->get_block(BlockPos{2, 64, 2});
    REQUIRE(b_copy.ok());
    REQUIRE(check_copy.value()->block_interner().get(b_copy.value()).id == "minecraft:diamond_block");
}

TEST_CASE("Tight LRU cache eviction stays safe under meshing, schem export, parallel edits, undo/redo, and atomic stats", "[world][hardening][lru]") {
    using namespace mmep::world;
    TempHardeningDir tmp("lru_stress");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    for (int cx = 0; cx < 4; ++cx) {
        for (int cz = 0; cz < 3; ++cz) {
            seed[{cx, cz}] = make_simple_chunk(cx, cz, 4189);
        }
    }
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    WorldSessionOptions opts;
    opts.safe_copy_mode = true;
    opts.max_cache_bytes = 64ULL * 1024ULL; // Extremely tight budget forcing continuous LRU eviction
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    // Concurrent lock-free stat reader while mutating & evicting chunks
    std::atomic<bool> stop_reader{false};
    std::atomic<std::size_t> stat_reads{0};
    std::thread reader([&]() {
        while (!stop_reader.load(std::memory_order_relaxed)) {
            (void)ws.dirty_chunk_count();
            (void)ws.cached_memory_bytes();
            (void)ws.loaded_chunk_count();
            stat_reads.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // 1. Mesh across all 12 chunks under tight LRU
    mmep::assets::AssetVfs vfs;
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);
    auto mesh_res = mmep::mesher::mesh_world_box(
        ws, models, textures, biomes, BlockPos{0, 64, 0}, BlockPos{63, 64, 47});
    REQUIRE(mesh_res.ok());
    REQUIRE(mesh_res.value().stats.non_air_blocks == 64 * 48);

    // 2. Export Sponge .schem v2 across all 12 chunks under tight LRU
    const auto schem_out = tmp.dir / "lru.schem";
    auto schem_res = mmep::exporter::export_world_box_to_schem_v2(
        ws, BlockPos{0, 64, 0}, BlockPos{63, 64, 47}, schem_out);
    REQUIRE(schem_res.ok());
    REQUIRE(schem_res.value().width == 64);
    REQUIRE(schem_res.value().length == 48);

    // 3. Parallel fill with record_undo=true, then undo + redo across evicted chunks
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    BulkEditOptions bopt1;
    bopt1.thread_count = 4;
    bopt1.record_undo = true;
    auto fill_res = ws.fill_box_parallel(BlockPos{0, 64, 0}, BlockPos{63, 64, 47}, gold, bopt1);
    REQUIRE(fill_res.ok());
    REQUIRE(fill_res.value().blocks_changed == 64 * 48);
    REQUIRE(ws.dirty_chunk_count() == 12);

    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{0, 64, 0}).value() != gold);
    REQUIRE(ws.get_block(BlockPos{63, 64, 47}).value() != gold);

    REQUIRE(ws.redo().ok());
    REQUIRE(ws.get_block(BlockPos{0, 64, 0}).value() == gold);
    REQUIRE(ws.get_block(BlockPos{63, 64, 47}).value() == gold);

    // 4. Parallel fill with record_undo=false must also preserve dirty chunks without silent eviction loss
    const auto iron = ws.block_interner().intern_simple("minecraft:iron_block");
    BulkEditOptions bopt2;
    bopt2.thread_count = 4;
    bopt2.record_undo = false;
    auto fill2 = ws.fill_box_parallel(BlockPos{0, 64, 0}, BlockPos{63, 64, 47}, iron, bopt2);
    REQUIRE(fill2.ok());
    REQUIRE(ws.dirty_chunk_count() == 12);
    REQUIRE(ws.get_block(BlockPos{62, 64, 46}).value() == iron);

    stop_reader.store(true, std::memory_order_relaxed);
    reader.join();
    REQUIRE(stat_reads.load() > 0);
}

TEST_CASE("WorldSummary inspection and .mmep metadata JSON round-trip", "[world][metadata]") {
    using namespace mmep::world;
    TempHardeningDir tmp("metadata");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0, 5023);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    REQUIRE(data_version_to_mc_label(3465).find("1.20") != std::string::npos);
    REQUIRE(data_version_to_mc_label(5023).find("26") != std::string::npos);

    const auto summary = inspect_world_summary(tmp.dir, "minecraft:overworld", 1);
    REQUIRE(summary.region_file_count == 1);
    REQUIRE(summary.chunk_count == 1);
    REQUIRE(summary.disk_size_bytes > 0);

    MmepProjectMetadata meta;
    meta.world_name = "TestWorld";
    meta.dimension_id = "minecraft:overworld";
    meta.data_version = 5023;
    meta.safe_copy_mode = true;
    meta.total_edits = 3;
    meta.local_mods.push_back({"mod_a.jar", true});
    meta.local_resource_packs.push_back({"pack_b.zip", false});
    meta.history.push_back({1700000000, "fill", "Filled area with stone", "Base", 128, 2});

    const auto mmep_file = tmp.dir / "project.mmep";
    REQUIRE(save_mmep_project_file(mmep_file, meta).ok());
    auto loaded = load_mmep_project_file(mmep_file);
    REQUIRE(loaded.ok());
    REQUIRE(loaded.value().world_name == "TestWorld");
    REQUIRE(loaded.value().data_version == 5023);
    REQUIRE(loaded.value().total_edits == 3);
    REQUIRE(loaded.value().local_mods.size() == 1);
    REQUIRE(loaded.value().local_mods[0].path == "mod_a.jar");
    REQUIRE(loaded.value().local_resource_packs.size() == 1);
    REQUIRE_FALSE(loaded.value().local_resource_packs[0].enabled);
    REQUIRE(loaded.value().history.size() == 1);
    REQUIRE(loaded.value().history[0].action == "fill");
    REQUIRE(loaded.value().history[0].blocks_changed == 128);
}

TEST_CASE("EditLayerStack supports non-destructive hide/show, clip box, flatten, and delete rollback", "[world][layers]") {
    using namespace mmep::world;
    TempHardeningDir tmp("layers");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0, 4189);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    WorldSessionOptions opts;
    opts.safe_copy_mode = true;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto stone = ws.get_block(BlockPos{4, 64, 4}).value();
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    const auto emerald = ws.block_interner().intern_simple("minecraft:emerald_block");

    EditLayerStack stack;
    const auto layer1 = stack.create_layer("Decor");
    REQUIRE(stack.active_layer_id() == layer1);

    // Set clip box [0..5, 60..70, 0..5] and verify enforcement
    auto* l1 = stack.find_layer(layer1);
    REQUIRE(l1 != nullptr);
    l1->has_clip_box = true;
    l1->clip_min = {0, 60, 0};
    l1->clip_max = {5, 70, 5};
    REQUIRE(stack.can_edit_pos(BlockPos{4, 64, 4}));
    REQUIRE_FALSE(stack.can_edit_pos(BlockPos{10, 64, 10}));

    // Record edit on layer1
    REQUIRE(ws.set_block(BlockPos{4, 64, 4}, gold).ok());
    stack.record_active_edit(BlockPos{4, 64, 4}, stone, gold);
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == gold);

    // Hide layer1 -> block reverts to base stone
    auto hide_res = stack.set_layer_visible(ws, layer1, false);
    REQUIRE(hide_res.ok());
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == stone);

    // Show layer1 -> gold returns
    auto show_res = stack.set_layer_visible(ws, layer1, true);
    REQUIRE(show_res.ok());
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == gold);

    // Create layer2, edit block, then delete layer2 -> rolls back to layer1 (gold)
    const auto layer2 = stack.create_layer("TempOverlay");
    REQUIRE(ws.set_block(BlockPos{4, 64, 4}, emerald).ok());
    stack.record_active_edit(BlockPos{4, 64, 4}, gold, emerald);
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == emerald);

    auto del_res = stack.delete_layer(ws, layer2);
    REQUIRE(del_res.ok());
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == gold);

    // Flatten layer1 -> commits edits to base and removes layer1
    REQUIRE(stack.flatten_layer(layer1));
    REQUIRE(stack.layers().empty());
    REQUIRE(ws.get_block(BlockPos{4, 64, 4}).value() == gold);
}

TEST_CASE("Golden chunk NBT round-trip, lighting/neighbor ring invalidation, tick cleanup, proto-chunk guard, and DataVersion biome guard", "[world][hardening][integrity]") {
    using namespace mmep::world;
    using namespace mmep::nbt;
    TempHardeningDir tmp("integrity");
    std::filesystem::create_directories(tmp.dir / "region");

    auto build_rich_chunk = [](int cx, int cz, std::int32_t dv, std::string status_str) {
        BlockStateInterner b_int;
        BiomeInterner bm_int;
        ChunkData c;
        c.pos = {cx, cz};
        c.data_version = dv;
        c.status = status_str;
        c.passthrough_root.set("Status", NbtTag(status_str));
        c.passthrough_root.set("isLightOn", NbtTag(static_cast<std::int8_t>(1)));
        c.passthrough_root.set("CustomModPayload", NbtTag(std::string("preserve-me-v42")));
        NbtCompound hm;
        hm.set("WORLD_SURFACE", NbtTag(LongArray{1, 2, 3}));
        c.passthrough_root.set("Heightmaps", NbtTag(std::move(hm)));

        const auto stone = b_int.intern_simple("minecraft:stone");
        c.set_block(15, 64, 4, stone);
        c.set_block(2, 64, 2, stone);

        // Scheduled ticks at (cx*16 + 15, 64, cz*16 + 4) [will be modified] and (cx*16 + 2, 64, cz*16 + 2) [untouched]
        // Added AFTER initial block seeding so set_block() does not strip them during fixture setup.
        NbtList bticks;
        bticks.element_type = TagType::Compound;
        {
            NbtCompound t1;
            t1.set("i", NbtTag(std::string("minecraft:repeater")));
            t1.set("x", NbtTag(cx * 16 + 15));
            t1.set("y", NbtTag(64));
            t1.set("z", NbtTag(cz * 16 + 4));
            t1.set("t", NbtTag(5));
            bticks.items.push_back(NbtTag(std::move(t1)));

            NbtCompound t2;
            t2.set("i", NbtTag(std::string("minecraft:stone")));
            t2.set("x", NbtTag(cx * 16 + 2));
            t2.set("y", NbtTag(64));
            t2.set("z", NbtTag(cz * 16 + 2));
            t2.set("t", NbtTag(10));
            bticks.items.push_back(NbtTag(std::move(t2)));
        }
        c.passthrough_root.set("block_ticks", NbtTag(std::move(bticks)));

        // Inject synthetic BlockLight/SkyLight into section Y=4
        auto sec_mut = c.sections.at(4)->clone_mutable();
        sec_mut->passthrough_nbt().set("BlockLight", NbtTag(ByteArray(2048, 7)));
        sec_mut->passthrough_nbt().set("SkyLight", NbtTag(ByteArray(2048, 15)));
        c.sections[4] = std::move(sec_mut);
        c.dirty = false; // Encode cleanly without stripping caches!
        c.border_dirty_mask = 0;
        c.light_invalidation_only = false;
        c.edit_revision = 0;

        auto enc = encode_chunk_nbt(c, b_int, bm_int);
        REQUIRE(enc.ok());
        auto wire = serialize_nbt(enc.value());
        REQUIRE(wire.ok());
        return RawChunkPayload{kChunkCompZlib, 1000, std::move(wire.value())};
    };

    // 1. Golden round-trip: untouched chunk must preserve custom NBT, Heightmaps, isLightOn, BlockLight, SkyLight, and ticks
    {
        auto raw0 = build_rich_chunk(0, 0, 4189, "minecraft:full");
        auto parsed0 = parse_nbt_raw(raw0.uncompressed_nbt);
        REQUIRE(parsed0.ok());
        BlockStateInterner b_int;
        BiomeInterner bm_int;
        auto dec = decode_chunk_nbt(parsed0.value(), b_int, bm_int);
        REQUIRE(dec.ok());
        REQUIRE_FALSE(dec.value().dirty);
        REQUIRE(dec.value().status == "minecraft:full");
        REQUIRE_FALSE(dec.value().is_proto_chunk());

        auto reenc = encode_chunk_nbt(dec.value(), b_int, bm_int);
        REQUIRE(reenc.ok());
        const auto* rc = reenc.value().tag.as_compound();
        REQUIRE(rc != nullptr);
        REQUIRE(*rc->get_string("CustomModPayload") == "preserve-me-v42");
        REQUIRE(rc->contains("Heightmaps"));
        REQUIRE(rc->get_byte("isLightOn").value_or(0) == 1);
        const auto* secs = rc->get_list("sections");
        REQUIRE(secs != nullptr);
        REQUIRE(secs->items[0].as_compound()->contains("BlockLight"));
        REQUIRE(secs->items[0].as_compound()->contains("SkyLight"));
        REQUIRE(rc->get_list("block_ticks")->items.size() == 2);
    }

    // 2. Border edit in (0,0) must strip Heightmaps/BlockLight/SkyLight & target tick in (0,0),
    //    reset lighting in neighbor (1,0) while preserving (1,0)'s Heightmaps, and guard proto-chunk (2,0)!
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = build_rich_chunk(0, 0, 4189, "minecraft:full");
    seed[{1, 0}] = build_rich_chunk(1, 0, 4189, "minecraft:full");
    seed[{2, 0}] = build_rich_chunk(2, 0, 4189, "minecraft:biomes"); // Proto-chunk!
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    WorldSessionOptions opts;
    opts.create_region_backup_on_save = true;
    opts.reuse_existing_region_backup = true;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");

    // Proto-chunk (2,0) must reject direct set_block and be skipped by fill_box_parallel
    REQUIRE_FALSE(ws.set_block(BlockPos{32, 64, 4}, gold).ok());
    BulkEditOptions bopt;
    bopt.thread_count = 2;
    auto fproto = ws.fill_box_parallel(BlockPos{32, 64, 4}, BlockPos{33, 64, 5}, gold, bopt);
    REQUIRE(fproto.ok());
    REQUIRE(fproto.value().blocks_changed == 0);
    REQUIRE(fproto.value().chunks_skipped_proto == 1);

    // Edit border block lx=15 in chunk (0,0) -> triggers neighbor (1,0) light invalidation!
    REQUIRE(ws.set_block(BlockPos{15, 64, 4}, gold).ok());
    auto save_res = ws.save_dirty_chunks();
    REQUIRE(save_res.ok());
    REQUIRE(save_res.value().chunks_written == 1);
    REQUIRE(save_res.value().neighbor_lighting_chunks_invalidated == 1);
    REQUIRE(save_res.value().backups_created == 1);

    // Inspect saved NBT on disk for (0,0) and (1,0)
    auto r0 = read_region_chunk(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, 0, 0);
    REQUIRE(r0.ok());
    auto n0 = parse_nbt_raw(r0.value()->uncompressed_nbt);
    REQUIRE(n0.ok());
    const auto* c0 = n0.value().tag.as_compound();
    REQUIRE_FALSE(c0->contains("Heightmaps"));
    REQUIRE(c0->get_byte("isLightOn").value_or(1) == 0);
    REQUIRE_FALSE(c0->get_list("sections")->items[0].as_compound()->contains("BlockLight"));
    REQUIRE_FALSE(c0->get_list("sections")->items[0].as_compound()->contains("SkyLight"));
    // Tick at (15,64,4) removed, tick at (2,64,2) preserved!
    REQUIRE(c0->get_list("block_ticks")->items.size() == 1);
    REQUIRE(c0->get_list("block_ticks")->items[0].as_compound()->get_int("x").value_or(-1) == 2);
    REQUIRE(*c0->get_string("CustomModPayload") == "preserve-me-v42");

    auto r1 = read_region_chunk(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, 1, 0);
    REQUIRE(r1.ok());
    auto n1 = parse_nbt_raw(r1.value()->uncompressed_nbt);
    REQUIRE(n1.ok());
    const auto* c1 = n1.value().tag.as_compound();
    REQUIRE(c1->contains("Heightmaps")); // Neighbor Heightmaps untouched!
    REQUIRE(c1->get_byte("isLightOn").value_or(1) == 0);
    REQUIRE_FALSE(c1->get_list("sections")->items[0].as_compound()->contains("BlockLight"));
    REQUIRE_FALSE(c1->get_list("sections")->items[0].as_compound()->contains("SkyLight"));

    // 3. DataVersion biome guard: pre-26.4 chunks (< 5119, e.g. 1.21.4 / 26.3) must emit 4x4x4 (1 long),
    // while 26.4-snapshot-1+ (>= 5119, e.g. 5120 / 5141) must emit 16x16x16 (64 longs) on encode!
    {
        BlockStateInterner b_int;
        BiomeInterner bm_int;
        const auto b1 = bm_int.intern("minecraft:plains");
        const auto b2 = bm_int.intern("minecraft:desert");

        for (std::int32_t old_dv : {4189, 5023}) {
            ChunkData old_c;
            old_c.pos = {0, 0};
            old_c.data_version = old_dv;
            auto sec = std::make_shared<ChunkSection>();
            sec->fill_biomes(b1, BiomeResolution::PerBlock16x16x16);
            sec->set_biome(4, 4, 4, b2); // Triggers palette size 2 with 4096 entries
            old_c.sections[0] = std::move(sec);

            auto enc = encode_chunk_nbt(old_c, b_int, bm_int);
            REQUIRE(enc.ok());
            const auto* bm_tag = enc.value().tag.as_compound()->get_list("sections")->items[0]
                                     .as_compound()->get_compound("biomes");
            REQUIRE(bm_tag != nullptr);
            const auto* longs = bm_tag->get("data")->as_long_array();
            REQUIRE(longs != nullptr);
            // 4x4x4 with 2 biomes (1 bit each) packs 64 entries into 1 Long (NOT 64 Longs for 4096 entries!)
            REQUIRE(longs->size() == 1);
        }

        for (std::int32_t modern_dv : {5119, 5120, 5136, 5141}) {
            ChunkData new_c;
            new_c.pos = {0, 0};
            new_c.data_version = modern_dv;
            auto sec = std::make_shared<ChunkSection>();
            sec->fill_biomes(b1, BiomeResolution::Grid4x4x4);
            sec->set_biome(4, 4, 4, b2); // Even if edited as 4x4x4, 26.4+ must upsample to 16x16x16!
            new_c.sections[0] = std::move(sec);

            auto enc = encode_chunk_nbt(new_c, b_int, bm_int);
            REQUIRE(enc.ok());
            const auto* bm_tag = enc.value().tag.as_compound()->get_list("sections")->items[0]
                                     .as_compound()->get_compound("biomes");
            REQUIRE(bm_tag != nullptr);
            const auto* longs = bm_tag->get("data")->as_long_array();
            REQUIRE(longs != nullptr);
            // 16x16x16 with 2 biomes (1 bit each) packs 4096 entries into 64 Longs
            REQUIRE(longs->size() == 64);
        }
    }
}

TEST_CASE("SSD write-amplification guards: zero-copy world copy, incremental autosave, and one-time backup", "[world][hardening][ssd]") {
    using namespace mmep::world;
    TempHardeningDir tmp("ssd_guards");
    const auto src_dir = tmp.dir / "src_world";
    std::filesystem::create_directories(src_dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> reg0;
    for (int cx = 0; cx < 8; ++cx) {
        reg0[{cx, 0}] = make_simple_chunk(cx, 0, 4189);
    }
    REQUIRE(write_region_chunks_atomic(src_dir / "region" / "r.0.0.mca", RegionPos{0, 0}, reg0).ok());
    // Add an untouched second region r.1.0.mca
    REQUIRE(write_region_chunks_atomic(src_dir / "region" / "r.1.0.mca", RegionPos{1, 0}, reg0).ok());

    const auto orig_r0 = mmep::io::read_file_bytes(src_dir / "region" / "r.0.0.mca");
    const auto orig_r1 = mmep::io::read_file_bytes(src_dir / "region" / "r.1.0.mca");
    REQUIRE(orig_r0.ok());
    REQUIRE(orig_r1.ok());

    WorldSessionOptions opts;
    opts.safe_copy_mode = true;
    opts.incremental_autosave = true;
    opts.world_copy_mode = WorldCopyMode::ReflinkOrCopy;
    auto ws_res = WorldSession::open(src_dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    const auto iron = ws.block_interner().intern_simple("minecraft:iron_block");
    for (int cx = 0; cx < 8; ++cx) {
        REQUIRE(ws.set_block(BlockPos{cx * 16 + 2, 64, 2}, gold).ok());
    }

    // 1a. Default safe WorldCopyMode::ReflinkOrCopy MUST isolate untouched regions even when Minecraft
    // opens the copy with RandomAccessFile("rw") and overwrites bytes IN PLACE!
    const auto safe_copy_dir = tmp.dir / "copy_safe_reflink_or_copy";
    auto safe_res = ws.save_as_world_copy(safe_copy_dir, WorldCopyMode::ReflinkOrCopy);
    REQUIRE(safe_res.ok());
    {
        // Simulate Minecraft opening untouched copy/region/r.1.0.mca in-place (rw) and mutating header bytes
        std::fstream mc_rw(safe_copy_dir / "region" / "r.1.0.mca", std::ios::binary | std::ios::in | std::ios::out);
        REQUIRE(mc_rw.is_open());
        const char mutated[8] = {'M', 'C', '_', 'R', 'W', '!', '!', '!'};
        mc_rw.seekp(0);
        mc_rw.write(mutated, 8);
        mc_rw.flush();
    }
    // Original source world MUST remain 100% byte-for-byte untouched!
    REQUIRE(mmep::io::read_file_bytes(src_dir / "region" / "r.0.0.mca").value() == orig_r0.value());
    REQUIRE(mmep::io::read_file_bytes(src_dir / "region" / "r.1.0.mca").value() == orig_r1.value());

    // 1b. Explicit archive-only WorldCopyMode::HardlinkOrReflink vs FullCopy write amplification
    mmep::io::reset_session_bytes_written();
    auto full_res = ws.save_as_world_copy(tmp.dir / "copy_full", WorldCopyMode::FullCopy);
    REQUIRE(full_res.ok());
    const std::uint64_t full_bytes = mmep::io::session_bytes_written();

    mmep::io::reset_session_bytes_written();
    auto zero_res = ws.save_as_world_copy(tmp.dir / "copy_zero", WorldCopyMode::HardlinkOrReflink);
    REQUIRE(zero_res.ok());
    const std::uint64_t zero_bytes = mmep::io::session_bytes_written();
    REQUIRE(zero_res.value().zero_copy_files_linked >= 2);
    REQUIRE(zero_bytes < full_bytes);

    // Original world must remain 100% byte-for-byte untouched!
    REQUIRE(mmep::io::read_file_bytes(src_dir / "region" / "r.0.0.mca").value() == orig_r0.value());
    REQUIRE(mmep::io::read_file_bytes(src_dir / "region" / "r.1.0.mca").value() == orig_r1.value());

    // 2. Incremental autosave across 8 dirty chunks after modifying just 1 block in 1 chunk
    const auto snap1 = tmp.dir / "snap_1";
    const auto snap2 = tmp.dir / "snap_2";
    mmep::io::reset_session_bytes_written();
    auto a1 = ws.write_autosave_snapshot(snap1);
    REQUIRE(a1.ok());
    REQUIRE(a1.value() == 8);
    const std::uint64_t snap1_bytes = mmep::io::session_bytes_written();

    REQUIRE(ws.set_block(BlockPos{2, 64, 3}, iron).ok());
    mmep::io::reset_session_bytes_written();
    auto a2 = ws.write_autosave_snapshot(snap2, snap1);
    REQUIRE(a2.ok());
    REQUIRE(a2.value() == 8);
    const std::uint64_t snap2_bytes = mmep::io::session_bytes_written();
    REQUIRE(snap2_bytes < snap1_bytes / 2ULL); // Reused 7 of 8 chunks with zero SSD writes!

    // Restoring snap2 into a fresh session must recover ALL 8 dirty chunks including the new iron edit
    auto ws2_res = WorldSession::open(src_dir, "minecraft:overworld", opts);
    REQUIRE(ws2_res.ok());
    auto rest = ws2_res.value()->restore_autosave_snapshot(snap2);
    REQUIRE(rest.ok());
    REQUIRE(rest.value() == 8);
    REQUIRE(ws2_res.value()->block_interner().get(ws2_res.value()->get_block(BlockPos{2, 64, 3}).value()).id ==
            "minecraft:iron_block");
    REQUIRE(ws2_res.value()->block_interner().get(ws2_res.value()->get_block(BlockPos{7 * 16 + 2, 64, 2}).value()).id ==
            "minecraft:gold_block");

    // 3. One-time .mmep.bak reuse across sessions
    const auto direct_world = tmp.dir / "direct_world";
    std::filesystem::create_directories(direct_world / "region");
    REQUIRE(write_region_chunks_atomic(direct_world / "region" / "r.0.0.mca", RegionPos{0, 0}, reg0).ok());
    {
        WorldSessionOptions dopts;
        dopts.reuse_existing_region_backup = true;
        auto dw = WorldSession::open(direct_world, "minecraft:overworld", dopts);
        REQUIRE(dw.ok());
        REQUIRE(dw.value()->set_block(BlockPos{1, 64, 1}, dw.value()->block_interner().intern_simple("minecraft:gold_block")).ok());
        auto s1 = dw.value()->save_dirty_chunks();
        REQUIRE(s1.ok());
        REQUIRE(s1.value().backups_created == 1);
    }
    {
        WorldSessionOptions dopts;
        dopts.reuse_existing_region_backup = true;
        auto dw2 = WorldSession::open(direct_world, "minecraft:overworld", dopts);
        REQUIRE(dw2.ok());
        REQUIRE(dw2.value()->set_block(BlockPos{2, 64, 2}, dw2.value()->block_interner().intern_simple("minecraft:iron_block")).ok());
        auto s2 = dw2.value()->save_dirty_chunks();
        REQUIRE(s2.ok());
        REQUIRE(s2.value().backups_created == 0); // Existing .mmep.bak reused without SSD rewrite!
    }
}

TEST_CASE("Book-ban / oversized-NBT chunks degrade safely to geometry-only read and stay write-protected; partial .mca IO works", "[world][hardening][bookban]") {
    using namespace mmep::world;
    using namespace mmep::nbt;
    TempHardeningDir tmp("bookban");
    std::filesystem::create_directories(tmp.dir / "region");

    // 1. Build a book-ban chunk with hundreds of chests stuffed with huge book strings (~1.2 MiB NBT)
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData book_chunk;
    book_chunk.pos = {0, 0};
    book_chunk.data_version = 4189;
    book_chunk.status = "minecraft:full";
    book_chunk.passthrough_root.set("Status", NbtTag(std::string("minecraft:full")));
    const auto diamond = b_int.intern_simple("minecraft:diamond_block");
    book_chunk.set_block(4, 64, 4, diamond);

    // Inject oversized block_entities payload (simulates book-ban chests)
    NbtCompound be_root;
    NbtList be_list;
    be_list.element_type = TagType::Compound;
    const std::string huge_page(4096, 'X');
    for (int i = 0; i < 60; ++i) {
        NbtCompound chest;
        chest.set("id", NbtTag(std::string("minecraft:chest")));
        chest.set("x", NbtTag(i % 16));
        chest.set("y", NbtTag(65));
        chest.set("z", NbtTag(i / 16));
        NbtList items;
        items.element_type = TagType::Compound;
        for (int b = 0; b < 5; ++b) {
            NbtCompound book;
            book.set("id", NbtTag(std::string("minecraft:written_book")));
            book.set("text", NbtTag(huge_page));
            items.items.push_back(NbtTag(std::move(book)));
        }
        chest.set("Items", NbtTag(std::move(items)));
        be_list.items.push_back(NbtTag(std::move(chest)));
    }
    auto enc_base = encode_chunk_nbt(book_chunk, b_int, bm_int);
    REQUIRE(enc_base.ok());
    enc_base.value().tag.as_compound()->set("block_entities", NbtTag(std::move(be_list)));
    auto wire = serialize_nbt(enc_base.value());
    REQUIRE(wire.ok());
    REQUIRE(wire.value().size() > 1000000ULL); // > 1 MiB raw NBT

    // 2. Verify zero-alloc chunk_geometry_only skip & tag-limit guard in mmep-nbt
    {
        ParseOptions strict_opts{};
        strict_opts.max_total_tags = 100; // Must trip on the 60 chests!
        auto tripped = parse_nbt_raw(wire.value(), strict_opts);
        REQUIRE_FALSE(tripped.ok());

        ParseOptions geom_opts{};
        geom_opts.chunk_geometry_only = true;
        auto fast = parse_nbt_raw(wire.value(), geom_opts);
        REQUIRE(fast.ok());
        const auto* rc = fast.value().tag.as_compound();
        REQUIRE(rc != nullptr);
        REQUIRE_FALSE(rc->contains("block_entities")); // Skipped without allocating!
        REQUIRE(rc->contains("sections"));
    }

    // 3. Write two regions (r.0.0.mca with book-ban chunk + r.2.-1.mca) and verify list_region_files & partial .mca IO
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> reg0;
    reg0[{0, 0}] = RawChunkPayload{kChunkCompZlib, 1000, wire.value()};
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, reg0).ok());

    ChunkData normal_chunk;
    normal_chunk.pos = {64, -32};
    normal_chunk.data_version = 4189;
    normal_chunk.status = "minecraft:full";
    normal_chunk.passthrough_root.set("Status", NbtTag(std::string("minecraft:full")));
    normal_chunk.set_block(1, 64, 1, diamond);
    auto enc_norm = encode_chunk_nbt(normal_chunk, b_int, bm_int);
    REQUIRE(enc_norm.ok());
    auto wire_norm = serialize_nbt(enc_norm.value());
    REQUIRE(wire_norm.ok());
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> reg2;
    reg2[{0, 0}] = RawChunkPayload{kChunkCompZlib, 1000, std::move(wire_norm.value())};
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.2.-1.mca", RegionPos{2, -1}, reg2).ok());

    const auto rfiles = list_region_files(tmp.dir / "region");
    REQUIRE(rfiles.size() == 2);
    auto keys0 = list_region_chunks(tmp.dir / "region" / "r.0.0.mca");
    REQUIRE(keys0.ok());
    REQUIRE(keys0.value().size() == 1);

    // 4. WorldSession with threshold 256 KiB must load book-ban chunk geometry cleanly and write-protect it!
    WorldSessionOptions opts;
    opts.oversized_chunk_nbt_threshold_bytes = 256ULL * 1024ULL;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    auto ch_res = ws.get_chunk_shared(ChunkPos{0, 0});
    REQUIRE(ch_res.ok());
    REQUIRE(ch_res.value() != nullptr);
    REQUIRE(ch_res.value()->oversized_nbt_skipped);
    REQUIRE(ch_res.value()->read_only_warning);
    REQUIRE(ws.oversized_chunks_protected() == 1);
    REQUIRE(ws.block_interner().get(ch_res.value()->get_block(4, 64, 4)).id == "minecraft:diamond_block");

    // Attempting to edit the protected book-ban chunk must be refused (so original chests are never lost!)
    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    REQUIRE_FALSE(ws.set_block(BlockPos{4, 64, 4}, stone).ok());

    // Normal chunk in another region still edits cleanly
    REQUIRE(ws.set_block(BlockPos{64 * 16 + 1, 64, -32 * 16 + 1}, stone).ok());
}

TEST_CASE("P0: save_as_world_copy isolates Paper/Spigot sibling Nether/End without overwriting original", "[world][hardening][p0]") {
    using namespace mmep::world;
    TempHardeningDir tmp("paper_sibling_copy");
    const auto world_dir = tmp.dir / "world";
    const auto nether_dim = tmp.dir / "world_nether" / "DIM-1";
    const auto copy_dir = tmp.dir / "world_copy";
    std::filesystem::create_directories(world_dir / "region");
    std::filesystem::create_directories(nether_dim / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> ov_seed;
    ov_seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(world_dir / "region" / "r.0.0.mca", RegionPos{0, 0}, ov_seed).ok());

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> neth_seed;
    neth_seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(nether_dim / "region" / "r.0.0.mca", RegionPos{0, 0}, neth_seed).ok());

    WorldSessionOptions opts;
    opts.safe_copy_mode = true;
    auto ws_res = WorldSession::open(world_dir, "minecraft:the_nether", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    REQUIRE(ws.set_block(BlockPos{2, 64, 2}, gold).ok());

    // Copy world right next to original (previously dest / "../world_nether/DIM-1" overwrote original!)
    auto copy_res = ws.save_as_world_copy(copy_dir);
    REQUIRE(copy_res.ok());
    REQUIRE(copy_res.value().chunks_written == 1);

    // 1. Original sibling world_nether/DIM-1 MUST be untouched (still minecraft:stone)!
    WorldSessionOptions ro;
    ro.read_only = true;
    auto orig_check = WorldSession::open(world_dir, "minecraft:the_nether", ro);
    REQUIRE(orig_check.ok());
    auto orig_blk = orig_check.value()->get_block(BlockPos{2, 64, 2});
    REQUIRE(orig_blk.ok());
    REQUIRE(orig_check.value()->block_interner().get(orig_blk.value()).id == "minecraft:stone");

    // 2. Copied world MUST contain self-contained copy_dir/DIM-1 with the new gold_block!
    REQUIRE(std::filesystem::is_regular_file(copy_dir / "DIM-1" / "region" / "r.0.0.mca"));
    auto copy_check = WorldSession::open(copy_dir, "minecraft:the_nether", ro);
    REQUIRE(copy_check.ok());
    auto copy_blk = copy_check.value()->get_block(BlockPos{2, 64, 2});
    REQUIRE(copy_blk.ok());
    REQUIRE(copy_check.value()->block_interner().get(copy_blk.value()).id == "minecraft:gold_block");
}

#ifndef _WIN32
TEST_CASE("P0: SessionLock verify_still_owned and is_locked preserve OFD lock against second process", "[world][hardening][p0]") {
    using namespace mmep::world;
    TempHardeningDir tmp("session_lock_ofd");

    auto lock_res = SessionLock::acquire(tmp.dir);
    REQUIRE(lock_res.ok());
    auto& lock = lock_res.value();

    // Call both verify_still_owned() and is_locked() — previously ifstream close dropped F_SETLK!
    REQUIRE(lock.verify_still_owned().ok());
    REQUIRE(SessionLock::is_locked(tmp.dir));
    REQUIRE(lock.verify_still_owned().ok());

    // Fork a child simulating OpenJDK DirectoryLock (fcntl F_SETLK) and verify lock is STILL held!
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        const auto lock_path = tmp.dir / "session.lock";
        const int fd = ::open(lock_path.c_str(), O_RDWR);
        if (fd < 0) ::_exit(2);
        struct flock fl{};
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET;
        fl.l_start = 0;
        fl.l_len = 0;
        const int rc = ::fcntl(fd, F_SETLK, &fl);
        ::close(fd);
        // Expected: rc == -1 (lock conflict with parent's F_OFD_SETLK!)
        ::_exit(rc == -1 ? 0 : 1);
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
#endif

TEST_CASE("P0: 1.12.2 Forge modded chunk round-trips FML block IDs >= 256 without turning into stone", "[world][hardening][p0]") {
    using namespace mmep::world;
    using namespace mmep::nbt;
    TempHardeningDir tmp("forge_1122_roundtrip");
    std::filesystem::create_directories(tmp.dir / "region");

    // 1. Write 1.12.2 Forge level.dat with FML/Registries/minecraft:blocks/ids mapping 515 -> thermal:machine_frame
    {
        NbtCompound entry;
        entry.set("K", NbtTag(std::string("thermal:machine_frame")));
        entry.set("V", NbtTag(std::int32_t{515}));
        NbtList ids;
        ids.element_type = TagType::Compound;
        ids.items.push_back(NbtTag(std::move(entry)));

        NbtCompound blk_reg;
        blk_reg.set("ids", NbtTag(std::move(ids)));
        NbtCompound regs;
        regs.set("minecraft:blocks", NbtTag(std::move(blk_reg)));
        NbtCompound fml;
        fml.set("Registries", NbtTag(std::move(regs)));

        NbtCompound data;
        data.set("DataVersion", NbtTag(std::int32_t{1343})); // MC 1.12.2
        data.set("version", NbtTag(std::int32_t{19133}));

        NbtCompound root;
        root.set("Data", NbtTag(std::move(data)));
        root.set("FML", NbtTag(std::move(fml)));

        WriteOptions wopts{};
        wopts.compression = CompressionKind::Gzip;
        auto bytes = serialize_nbt(NamedTag{"", NbtTag(std::move(root))}, wopts);
        REQUIRE(bytes.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(tmp.dir / "level.dat", bytes.value()).ok());
    }

    // 2. Write a pre-flattening chunk containing modded block ID 515 (meta=3) at (4, 64, 4)
    {
        ByteArray blocks(4096, 0);
        ByteArray data(2048, 0);
        ByteArray add(2048, 0);
        const std::size_t idx = 0 * 256 + 4 * 16 + 4;
        blocks[idx] = static_cast<std::int8_t>(515 & 0xFFU);
        add[idx >> 1U] = static_cast<std::int8_t>((515 >> 8U) & 0x0FU); // even idx -> low nibble = 2
        data[idx >> 1U] = static_cast<std::int8_t>(3);                  // even idx -> low nibble = 3

        NbtCompound sec;
        sec.set("Y", NbtTag(static_cast<std::int8_t>(4))); // Y = 64..79
        sec.set("Blocks", NbtTag(std::move(blocks)));
        sec.set("Data", NbtTag(std::move(data)));
        sec.set("Add", NbtTag(std::move(add)));
        sec.set("BlockLight", NbtTag(ByteArray(2048, 0)));
        sec.set("SkyLight", NbtTag(ByteArray(2048, -1)));

        NbtList secs;
        secs.element_type = TagType::Compound;
        secs.items.push_back(NbtTag(std::move(sec)));

        NbtCompound level;
        level.set("xPos", NbtTag(0));
        level.set("zPos", NbtTag(0));
        level.set("TerrainPopulated", NbtTag(static_cast<std::int8_t>(1)));
        level.set("Sections", NbtTag(std::move(secs)));
        level.set("Biomes", NbtTag(ByteArray(256, 1)));
        level.set("HeightMap", NbtTag(IntArray(256, 65)));
        level.set("TileEntities", NbtTag(NbtList{TagType::End, {}}));

        NbtCompound root;
        root.set("DataVersion", NbtTag(std::int32_t{1343}));
        root.set("Level", NbtTag(std::move(level)));

        auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(root))});
        REQUIRE(wire.ok());
        std::map<RegionChunkKey, std::optional<RawChunkPayload>> reg;
        reg[{0, 0}] = RawChunkPayload{kChunkCompZlib, 1000, std::move(wire.value())};
        REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, reg).ok());
    }

    // 3. Open world, edit an unrelated block (5, 64, 5), and save
    {
        auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld");
        REQUIRE(ws_res.ok());
        auto& ws = *ws_res.value();

        auto mod_blk = ws.get_block(BlockPos{4, 64, 4});
        REQUIRE(mod_blk.ok());
        const auto& mod_st = ws.block_interner().get(mod_blk.value());
        REQUIRE(mod_st.id == "thermal:machine_frame");
        REQUIRE(mod_st.properties.at("meta") == "3");

        const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
        REQUIRE(ws.set_block(BlockPos{5, 64, 5}, gold).ok());
        REQUIRE(ws.save_dirty_chunks().ok());
    }

    // 4. Reopen and verify thermal:machine_frame[meta=3] survived intact (NOT corrupted to stone!)
    {
        WorldSessionOptions ro;
        ro.read_only = true;
        auto ws2 = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
        REQUIRE(ws2.ok());
        auto mod_blk = ws2.value()->get_block(BlockPos{4, 64, 4});
        REQUIRE(mod_blk.ok());
        const auto& mod_st = ws2.value()->block_interner().get(mod_blk.value());
        CHECK(mod_st.id == "thermal:machine_frame");
        CHECK(mod_st.properties.at("meta") == "3");

        auto gold_blk = ws2.value()->get_block(BlockPos{5, 64, 5});
        REQUIRE(gold_blk.ok());
        CHECK(ws2.value()->block_interner().get(gold_blk.value()).id == "minecraft:gold_block");

        // Unmapped modded block MUST fail encode instead of silently becoming stone
        auto ch_res = ws2.value()->get_chunk_shared(ChunkPos{0, 0});
        REQUIRE(ch_res.ok());
        ChunkData copy = *ch_res.value();
        auto& bi = ws2.value()->block_interner();
        copy.set_block(1, 64, 1, bi.intern_simple("unknownmod:nonexistent_block"));
        auto bad_enc = encode_chunk_nbt(copy, bi, ws2.value()->biome_interner(), &ws2.value()->legacy_fml_block_ids());
        CHECK_FALSE(bad_enc.ok());
    }
}

TEST_CASE("P1: WorldSession concurrent get_chunk_shared and find_loaded_chunk_shared are thread-safe", "[world][hardening][p1]") {
    using namespace mmep::world;
    TempHardeningDir tmp("ws_concurrent");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    for (int z = 0; z < 4; ++z) {
        for (int x = 0; x < 4; ++x) {
            seed[{x, z}] = make_simple_chunk(x, z);
        }
    }
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    WorldSessionOptions opts;
    opts.read_only = true;
    opts.max_cache_bytes = 32ULL * 1024ULL * 1024ULL;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    std::atomic<bool> stop{false};
    std::atomic<std::size_t> reader_hits{0};

    std::thread reader([&]() {
        while (!stop.load(std::memory_order_relaxed)) {
            for (int z = 0; z < 4; ++z) {
                for (int x = 0; x < 4; ++x) {
                    if (auto ch = ws.find_loaded_chunk_shared(ChunkPos{x, z})) {
                        (void)ch->get_block(0, 64, 0);
                        reader_hits.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        }
    });

    for (int iter = 0; iter < 15; ++iter) {
        for (int z = 0; z < 4; ++z) {
            for (int x = 0; x < 4; ++x) {
                auto c = ws.get_chunk_shared(ChunkPos{x, z});
                REQUIRE(c.ok());
                REQUIRE(c.value() != nullptr);
            }
        }
        ws.clear_clean_cache();
    }
    stop.store(true, std::memory_order_relaxed);
    reader.join();
    CHECK(reader_hits.load() > 0);
}

TEST_CASE("P1: NBT TAG_List rejects OOM-bomb length before vector::reserve", "[nbt][hardening][p1]") {
    using namespace mmep::nbt;
    // Construct a 10 MiB raw NBT with TAG_Compound -> TAG_List("bomb", TAG_Byte, len=10'000'000)
    // Previously list.items.reserve(10'000'000) allocated >320 MiB BEFORE account_tag/account_alloc!
    const std::uint32_t bomb_len = 5'000'000U;
    std::vector<std::uint8_t> raw;
    raw.reserve(32 + bomb_len);
    raw.push_back(static_cast<std::uint8_t>(TagType::Compound)); // root
    raw.push_back(0); raw.push_back(0);                          // empty root name
    raw.push_back(static_cast<std::uint8_t>(TagType::List));     // child list
    raw.push_back(0); raw.push_back(4);                          // name "bomb"
    raw.push_back('b'); raw.push_back('o'); raw.push_back('m'); raw.push_back('b');
    raw.push_back(static_cast<std::uint8_t>(TagType::Byte));     // elem type = Byte
    raw.push_back(static_cast<std::uint8_t>((bomb_len >> 24U) & 0xFFU));
    raw.push_back(static_cast<std::uint8_t>((bomb_len >> 16U) & 0xFFU));
    raw.push_back(static_cast<std::uint8_t>((bomb_len >> 8U) & 0xFFU));
    raw.push_back(static_cast<std::uint8_t>(bomb_len & 0xFFU));
    raw.resize(raw.size() + bomb_len, 0x01);
    raw.push_back(0); // TAG_End

    ParseOptions opts{}; // default max_total_tags = 2M, max_alloc_bytes = 128 MiB
    auto res = parse_nbt_raw(raw, opts);
    REQUIRE_FALSE(res.ok());
}

TEST_CASE("P1: fill_box_parallel handles +-30M bounds without OOM and clone_or_link_file guards self-copy", "[world][io][hardening][p1]") {
    using namespace mmep::world;
    TempHardeningDir tmp("huge_fill_and_self_clone");
    std::filesystem::create_directories(tmp.dir / "region");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(tmp.dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld");
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    // Unfiltered +-30,000,000 box must scan existing regions instead of reserving trillions of chunks!
    auto fill_res = ws.fill_box_parallel(
        BlockPos{-30'000'000, 64, -30'000'000},
        BlockPos{30'000'000, 64, 30'000'000},
        gold);
    REQUIRE(fill_res.ok());
    CHECK(fill_res.value().chunks_touched == 1);
    CHECK(fill_res.value().blocks_changed > 0);

    // clone_or_link_file(same, same) MUST NOT unlink the file!
    const auto f = tmp.dir / "keep_me.bin";
    const std::vector<std::uint8_t> payload = {1, 2, 3, 4, 5};
    REQUIRE(mmep::io::write_file_atomic_durable(f, payload).ok());
    REQUIRE(mmep::io::clone_or_link_file(f, f, false).ok());
    REQUIRE(std::filesystem::is_regular_file(f));
    REQUIRE(std::filesystem::file_size(f) == payload.size());
}

TEST_CASE("P1: write_region_chunks_atomic refuses to silently drop corrupt untouched chunk slots", "[world][hardening][p1]") {
    using namespace mmep::world;
    TempHardeningDir tmp("corrupt_slot_guard");
    const auto rpath = tmp.dir / "r.0.0.mca";

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
    seed[{0, 0}] = make_simple_chunk(0, 0);
    REQUIRE(write_region_chunks_atomic(rpath, RegionPos{0, 0}, seed).ok());

    // Corrupt slot (1, 0) in header to point past EOF
    {
        auto bytes_res = mmep::io::read_file_bytes(rpath);
        REQUIRE(bytes_res.ok());
        auto bytes = std::move(bytes_res.value());
        // slot 1 = bytes 4..7 -> sector 9999 (past EOF), count 1
        const std::uint32_t bad_loc = (9999U << 8U) | 1U;
        bytes[4] = static_cast<std::uint8_t>((bad_loc >> 24U) & 0xFFU);
        bytes[5] = static_cast<std::uint8_t>((bad_loc >> 16U) & 0xFFU);
        bytes[6] = static_cast<std::uint8_t>((bad_loc >> 8U) & 0xFFU);
        bytes[7] = static_cast<std::uint8_t>(bad_loc & 0xFFU);
        REQUIRE(mmep::io::write_file_atomic_durable(rpath, bytes).ok());
    }

    // Updating slot (0,0) while untouched slot (1,0) is corrupt MUST fail instead of dropping (1,0)
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> upd;
    upd[{0, 0}] = make_simple_chunk(0, 0);
    auto wr = write_region_chunks_atomic(rpath, RegionPos{0, 0}, upd);
    CHECK_FALSE(wr.ok());
}

TEST_CASE("Step 4: Server world player scanning isolates launchers, resolves offline v3 scoreboard & banned-players", "[world][players][step4]") {
    using namespace mmep::world;
    using namespace mmep::nbt;
    TempHardeningDir tmp("server_players");
    const auto world_dir = tmp.dir / "world";
    std::filesystem::create_directories(world_dir / "playerdata");
    std::filesystem::create_directories(world_dir / "data");

    // 1. Server marker in parent + banned-players.json
    {
        std::ofstream sp(tmp.dir / "server.properties");
        sp << "level-name=world\n";
    }
    const std::string offline_u3 = compute_offline_player_uuid_v3_nodash("PirateBuilder");
    REQUIRE(offline_u3.size() == 32);
    CHECK(offline_u3[12] == '3'); // UUID v3 nibble

    const std::string formatted_u3 =
        offline_u3.substr(0, 8) + "-" + offline_u3.substr(8, 4) + "-" +
        offline_u3.substr(12, 4) + "-" + offline_u3.substr(16, 4) + "-" + offline_u3.substr(20, 12);

    const std::string licensed_u4 = "12345678-1234-4123-8123-123456789abc";
    {
        std::ofstream bp(tmp.dir / "banned-players.json");
        bp << R"([{"uuid":")" << licensed_u4 << R"(","name":"BannedAdmin"}])";
    }

    // 2. Write scoreboard.dat containing "PirateBuilder"
    {
        NbtCompound sc;
        sc.set("Name", NbtTag(std::string("PirateBuilder")));
        sc.set("Score", NbtTag(std::int32_t{42}));
        NbtList scores;
        scores.element_type = TagType::Compound;
        scores.items.push_back(NbtTag(std::move(sc)));
        NbtCompound data;
        data.set("PlayerScores", NbtTag(std::move(scores)));
        NbtCompound root;
        root.set("data", NbtTag(std::move(data)));
        WriteOptions wopts{};
        wopts.compression = CompressionKind::Gzip;
        auto bytes = serialize_nbt(NamedTag{"", NbtTag(std::move(root))}, wopts);
        REQUIRE(bytes.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "data" / "scoreboard.dat", bytes.value()).ok());
    }

    // 3. Write playerdata/*.dat for PirateBuilder (v3), BannedAdmin (v4), and an orphaned Data/Player in level.dat
    auto make_player_dat = [](double x, double y, double z, const std::string& bukkit_name) {
        NbtCompound root;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items.emplace_back(x);
        pos.items.emplace_back(y);
        pos.items.emplace_back(z);
        root.set("Pos", NbtTag(std::move(pos)));
        if (!bukkit_name.empty()) {
            NbtCompound bk;
            bk.set("lastKnownName", NbtTag(bukkit_name));
            root.set("bukkit", NbtTag(std::move(bk)));
        }
        WriteOptions wopts{};
        wopts.compression = CompressionKind::Gzip;
        return serialize_nbt(NamedTag{"", NbtTag(std::move(root))}, wopts);
    };
    {
        auto b1 = make_player_dat(10.0, 65.0, 20.0, "");
        REQUIRE(b1.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "playerdata" / (formatted_u3 + ".dat"), b1.value()).ok());

        auto b2 = make_player_dat(-5.0, 70.0, 30.0, "");
        REQUIRE(b2.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "playerdata" / (licensed_u4 + ".dat"), b2.value()).ok());

        // Orphaned level.dat/Data/Player MUST NOT appear on server world!
        NbtCompound sp_player;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items.emplace_back(0.0);
        pos.items.emplace_back(64.0);
        pos.items.emplace_back(0.0);
        sp_player.set("Pos", NbtTag(std::move(pos)));
        NbtCompound ldata;
        ldata.set("Player", NbtTag(std::move(sp_player)));
        NbtCompound lroot;
        lroot.set("Data", NbtTag(std::move(ldata)));
        WriteOptions wopts{};
        wopts.compression = CompressionKind::Gzip;
        auto lb = serialize_nbt(NamedTag{"", NbtTag(std::move(lroot))}, wopts);
        REQUIRE(lb.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "level.dat", lb.value()).ok());
    }

    CHECK(is_server_world(world_dir));
    const auto players = scan_world_players(world_dir);
    REQUIRE(players.size() == 2); // Orphaned singleplayer Data/Player was excluded!

    bool found_pirate = false;
    bool found_banned = false;
    for (const auto& p : players) {
        CHECK_FALSE(p.is_singleplayer);
        if (p.name == "PirateBuilder") {
            found_pirate = true;
            CHECK(p.uuid_version == 3);
            CHECK(p.name_resolved);
        } else if (p.name == "BannedAdmin") {
            found_banned = true;
            CHECK(p.uuid_version == 4);
            CHECK(p.name_resolved);
        }
    }
    CHECK(found_pirate);
    CHECK(found_banned);
}

TEST_CASE("Step 4: AssetVfs cascades set_source_enabled/remove_source to Jar-in-Jar children", "[assets][vfs][step4]") {
    TempHardeningDir tmp("vfs_jij_cascade");
    const std::vector<std::uint8_t> txt = {'o', 'k'};
    auto inner = mmep::io::create_zip_in_memory({
        {"assets/nested/textures/block/x.png", txt},
    });
    REQUIRE(inner.ok());
    const std::string fmj = R"({"id":"parent","jars":[{"file":"META-INF/jars/nested.jar"}]})";
    auto outer = mmep::io::create_zip_in_memory({
        {"fabric.mod.json", std::vector<std::uint8_t>(fmj.begin(), fmj.end())},
        {"META-INF/jars/nested.jar", inner.value()},
    });
    REQUIRE(outer.ok());
    const auto jar_path = tmp.dir / "parent.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(jar_path, outer.value()).ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source(
                {"parent", "parent", mmep::assets::SourceLayer::Mod, jar_path, true, 0}).ok());
    REQUIRE(vfs.exists("assets/nested/textures/block/x.png"));

    REQUIRE(vfs.set_source_enabled("parent", false));
    CHECK_FALSE(vfs.exists("assets/nested/textures/block/x.png"));

    REQUIRE(vfs.set_source_enabled("parent", true));
    CHECK(vfs.exists("assets/nested/textures/block/x.png"));

    REQUIRE(vfs.remove_source("parent"));
    CHECK_FALSE(vfs.exists("assets/nested/textures/block/x.png"));
    CHECK(vfs.list_sources().empty());
}

TEST_CASE("Step 6: Castano coverage-preserving mipmaps keep cutout foliage coverage across mip levels", "[render][atlas][step6]") {
    using namespace mmep::render;
    constexpr int W = 16;
    constexpr int H = 16;
    std::vector<std::uint8_t> mip0(W * H * 4, 0);
    // Realistic foliage-like leaf clusters (~56% opaque green leaves with varied gaps, like oak_leaves.png)
    static constexpr const char* kLeafRows[16] = {
        ".##.##...##.##..",
        "###.###.###.###.",
        ".##..#..##...##.",
        "..#.##...#..##..",
        ".###..#####.###.",
        "##..##.###.##...",
        ".#...#..#...##..",
        "..###..###..###.",
        ".###.##..##..##.",
        "##..###.###.###.",
        ".##..#...##..#..",
        "..#.##..###.##..",
        ".###..####..###.",
        "###.##.##..##...",
        ".##..#..##..##..",
        "..#..#...#...#..",
    };
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * W + static_cast<std::size_t>(x)) * 4ULL;
            const bool leaf = (kLeafRows[y][x] == '#');
            mip0[off + 0] = 64;
            mip0[off + 1] = 160;
            mip0[off + 2] = 48;
            mip0[off + 3] = leaf ? 255 : 0;
        }
    }
    const float cov0 = compute_alpha_coverage(mip0.data(), W, H, 128);
    REQUIRE(cov0 > 0.45f);
    REQUIRE(cov0 < 0.70f);

    const auto mip1 = downsample_atlas_mip_rgba(mip0.data(), W, H);
    const float cov1 = compute_alpha_coverage(mip1.data(), W / 2, H / 2, 128);
    CHECK(std::fabs(cov1 - cov0) < 0.18f);
    CHECK(cov1 >= 0.40f);

    const auto mip2 = downsample_atlas_mip_rgba(mip1.data(), W / 2, H / 2);
    const float cov2 = compute_alpha_coverage(mip2.data(), W / 4, H / 4, 128);
    CHECK(cov2 >= 0.35f);
}

TEST_CASE("Step 6: 256-bit face occlusion culls adjacent slabs/carpets without holes and sets lava emissive", "[mesher][step6]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::render;

    auto make_png = [](int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i + 0] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = a;
        }
        std::vector<std::uint8_t> out;
        auto cb = [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
            const auto* p = static_cast<const std::uint8_t*>(data);
            v->insert(v->end(), p, p + size);
        };
        REQUIRE(stbi_write_png_to_func(cb, &out, w, h, 4, px.data(), w * 4) != 0);
        return out;
    };
    auto str_b = [](std::string_view s) { return std::vector<std::uint8_t>(s.begin(), s.end()); };

    const auto solid_png = make_png(16, 16, 200, 200, 200, 255);
    const auto lava_png = make_png(16, 16, 240, 110, 20, 255);
    const std::string slab_bs = R"({"variants":{"type=bottom":{"model":"minecraft:block/smooth_quartz_slab"},"type=top":{"model":"minecraft:block/smooth_quartz_slab_top"}}})";
    const std::string slab_bot_m = R"({"elements":[{"from":[0,0,0],"to":[16,8,16],"faces":{"down":{"texture":"#all"},"up":{"texture":"#all"},"north":{"texture":"#all"},"south":{"texture":"#all"},"west":{"texture":"#all"},"east":{"texture":"#all"}}}],"textures":{"all":"minecraft:block/quartz"}})";
    const std::string slab_top_m = R"({"elements":[{"from":[0,8,0],"to":[16,16,16],"faces":{"down":{"texture":"#all"},"up":{"texture":"#all"},"north":{"texture":"#all"},"south":{"texture":"#all"},"west":{"texture":"#all"},"east":{"texture":"#all"}}}],"textures":{"all":"minecraft:block/quartz"}})";
    const std::string carpet_bs = R"({"variants":{"":{"model":"minecraft:block/black_carpet"}}})";
    const std::string carpet_m = R"({"elements":[{"from":[0,0,0],"to":[16,1,16],"faces":{"down":{"texture":"#wool"},"up":{"texture":"#wool"},"north":{"texture":"#wool"},"south":{"texture":"#wool"},"west":{"texture":"#wool"},"east":{"texture":"#wool"}}}],"textures":{"wool":"minecraft:block/black_wool"}})";

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/quartz.png", solid_png},
        {"assets/minecraft/textures/block/black_wool.png", solid_png},
        {"assets/minecraft/textures/block/lava_still.png", lava_png},
        {"assets/minecraft/blockstates/smooth_quartz_slab.json", str_b(slab_bs)},
        {"assets/minecraft/models/block/smooth_quartz_slab.json", str_b(slab_bot_m)},
        {"assets/minecraft/models/block/smooth_quartz_slab_top.json", str_b(slab_top_m)},
        {"assets/minecraft/blockstates/black_carpet.json", str_b(carpet_bs)},
        {"assets/minecraft/models/block/black_carpet.json", str_b(carpet_m)},
    });
    REQUIRE(zip.ok());
    TempHardeningDir tmp("mesher_256occ");
    const auto jar = tmp.dir / "assets.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(jar, zip.value()).ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"v", "v", SourceLayer::VanillaBase, jar, true, 0}).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    auto ch = std::make_shared<ChunkData>();
    ch->pos = {0, 0};

    BlockState bot_slab{"minecraft:smooth_quartz_slab", {{"type", "bottom"}}, {}};
    BlockState top_slab{"minecraft:smooth_quartz_slab", {{"type", "top"}}, {}};
    BlockState carpet{"minecraft:black_carpet", {}, {}};
    BlockState lava{"minecraft:lava", {{"level", "0"}}, {}};
    const auto s_bot = b_int.intern(bot_slab);
    const auto s_top = b_int.intern(top_slab);
    const auto s_crp = b_int.intern(carpet);
    const auto s_lav = b_int.intern(lava);

    // 4x1x4 grid of adjacent bottom slabs: without 256-bit culling = 16*6 = 96 faces;
    // with 256-bit culling = 32 (up+down) + 16 (perimeter sides) = 48 faces (all 48 internal sides culled!).
    for (int z = 0; z < 4; ++z) {
        for (int x = 0; x < 4; ++x) {
            ch->set_block(x, 64, z, s_bot);
        }
    }
    // Place a top slab at (4, 64, 0) next to bottom slab (3, 64, 0): must NOT cull the touching side (zero holes!)
    ch->set_block(4, 64, 0, s_top);

    // 2x1x2 carpets at y=66
    for (int z = 6; z < 8; ++z) {
        for (int x = 0; x < 2; ++x) {
            ch->set_block(x, 66, z, s_crp);
        }
    }
    // Single lava source at (8, 64, 8)
    ch->set_block(8, 64, 8, s_lav);

    ChunkGridSnapshot snap;
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks.emplace(ChunkPos{0, 0}, ch);

    MeshOptions mopts{};
    mopts.face_culling = true;
    mopts.cull_caves = false;
    mopts.center_xz_origin = false;

    auto slab_mesh = mesh_snapshot_box(snap, models, textures, biomes, {0, 64, 0}, {3, 64, 3}, mopts);
    REQUIRE(slab_mesh.ok());
    // 16 bottom slabs: 16 up + 16 down + 16 perimeter = 48 faces (48 internal faces culled!)
    CHECK(slab_mesh.value().stats.faces_emitted == 48);
    CHECK(slab_mesh.value().stats.faces_culled == 48);

    // Verify bottom slab next to top slab keeps its +X face (6 faces on top slab, 48 on grid -> total 54)
    auto mixed_mesh = mesh_snapshot_box(snap, models, textures, biomes, {0, 64, 0}, {4, 64, 3}, mopts);
    REQUIRE(mixed_mesh.ok());
    CHECK(mixed_mesh.value().stats.faces_emitted == 54);

    // 2x2 carpets: 4 up + 4 down + 8 outer sides = 16 faces (8 internal sides culled!)
    auto crp_mesh = mesh_snapshot_box(snap, models, textures, biomes, {0, 66, 6}, {1, 66, 7}, mopts);
    REQUIRE(crp_mesh.ok());
    CHECK(crp_mesh.value().stats.faces_emitted == 16);
    CHECK(crp_mesh.value().stats.faces_culled == 8);

    // Lava must carry emissive == 15 and pack into GPU normal length > 2.5
    auto lav_mesh = mesh_snapshot_box(snap, models, textures, biomes, {8, 64, 8}, {8, 64, 8}, mopts);
    REQUIRE(lav_mesh.ok());
    REQUIRE_FALSE(lav_mesh.value().batches.empty());
    bool found_emissive = false;
    for (const auto& b : lav_mesh.value().batches) {
        for (const auto& v : b.vertices) {
            if (v.emissive == 15) found_emissive = true;
        }
    }
    CHECK(found_emissive);
    auto packed = pack_mesh_for_gpu(lav_mesh.value(), textures, 1);
    REQUIRE(packed.ok());
    REQUIRE_FALSE(packed.value().opaque.vertices.empty());
    const auto& gv0 = packed.value().opaque.vertices.front();
    const float nlen = std::sqrt(gv0.normal[0] * gv0.normal[0] + gv0.normal[1] * gv0.normal[1] + gv0.normal[2] * gv0.normal[2]);
    CHECK(nlen > 2.8f);
}

TEST_CASE("Step 6: Banner tilt, Bed 64x64 V orientation, Sign 1.21.5+ SNBT Cyrillic, PlayerHead 1.21.9+ texture", "[mesher][step6]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::nbt;

    auto make_png = [](int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i + 0] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = a;
        }
        std::vector<std::uint8_t> out;
        auto cb = [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
            const auto* p = static_cast<const std::uint8_t*>(data);
            v->insert(v->end(), p, p + size);
        };
        REQUIRE(stbi_write_png_to_func(cb, &out, w, h, 4, px.data(), w * 4) != 0);
        return out;
    };

    const auto tex64 = make_png(64, 64, 200, 50, 50, 255);
    const auto sign64x32 = make_png(64, 32, 160, 120, 70, 255);
    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/bed/red.png", tex64},
        {"assets/minecraft/textures/entity/banner_base.png", tex64},
        {"assets/minecraft/textures/entity/banner/base.png", tex64},
        {"assets/minecraft/textures/entity/signs/oak.png", sign64x32},
        {"assets/mypack/textures/entity/custom_knight.png", tex64},
    });
    REQUIRE(zip.ok());
    TempHardeningDir tmp("mesher_entities_step6");
    const auto jar = tmp.dir / "assets.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(jar, zip.value()).ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"v", "v", SourceLayer::VanillaBase, jar, true, 0}).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    auto ch = std::make_shared<ChunkData>();
    ch->pos = {0, 0};

    // 1. Bed head & foot facing north
    ch->set_block(1, 64, 1, b_int.intern(BlockState{"minecraft:red_bed", {{"facing", "north"}, {"part", "head"}}, {}}));
    ch->set_block(1, 64, 2, b_int.intern(BlockState{"minecraft:red_bed", {{"facing", "north"}, {"part", "foot"}}, {}}));

    // 2. Wall banner facing north (should tilt cloth outward so bottom Z < top Z)
    ch->set_block(5, 65, 5, b_int.intern(BlockState{"minecraft:white_wall_banner", {{"facing", "north"}}, {}}));

    // 3. Standing oak_sign with 1.21.5+ direct NBT compound message containing Cyrillic + glowing
    ch->set_block(8, 64, 2, b_int.intern(BlockState{"minecraft:oak_sign", {{"rotation", "0"}}, {}}));
    {
        NbtCompound msg0;
        msg0.set("text", NbtTag(std::string("Привет!")));
        msg0.set("color", NbtTag(std::string("white")));
        NbtList msgs;
        msgs.element_type = TagType::Compound;
        msgs.items.push_back(NbtTag(std::move(msg0)));
        NbtCompound front;
        front.set("color", NbtTag(std::string("yellow")));
        front.set("has_glowing_text", NbtTag(std::int8_t{1}));
        front.set("messages", NbtTag(std::move(msgs)));
        NbtCompound sroot;
        sroot.set("id", NbtTag(std::string("minecraft:sign")));
        sroot.set("front_text", NbtTag(std::move(front)));
        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(sroot))});
        REQUIRE(raw.ok());
        ch->block_entities.push_back(RawBlockEntity{{8, 64, 2}, "minecraft:sign", std::move(raw.value())});
    }

    // 4. Player head with 1.21.9+ profile.texture direct VFS reference
    ch->set_block(10, 64, 2, b_int.intern(BlockState{"minecraft:player_head", {{"rotation", "0"}}, {}}));
    {
        NbtCompound prof;
        prof.set("texture", NbtTag(std::string("mypack:entity/custom_knight")));
        NbtCompound hroot;
        hroot.set("id", NbtTag(std::string("minecraft:skull")));
        hroot.set("profile", NbtTag(std::move(prof)));
        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(hroot))});
        REQUIRE(raw.ok());
        ch->block_entities.push_back(RawBlockEntity{{10, 64, 2}, "minecraft:skull", std::move(raw.value())});
    }

    ChunkGridSnapshot snap;
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks.emplace(ChunkPos{0, 0}, ch);
    MeshOptions mopts{};
    mopts.cull_caves = false;
    mopts.center_xz_origin = false;

    // Verify bed headboard North face has inverted V (top hi.y -> v=6/64, bottom lo.y -> v=0)
    auto bed_m = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 1}, {1, 64, 2}, mopts);
    REQUIRE(bed_m.ok());
    bool checked_head_north = false;
    bool checked_foot_south = false;
    for (const auto& b : bed_m.value().batches) {
        for (std::size_t i = 0; i + 3 < b.vertices.size(); i += 4) {
            const auto& v0 = b.vertices[i + 0];
            const auto& v1 = b.vertices[i + 1];
            // North face of headboard mattress at y=[3/16..9/16]
            if (v0.normal[2] < -0.9f && std::fabs(v0.pos[1] - 9.0f / 16.0f) < 1e-3f &&
                std::fabs(v1.pos[1] - 3.0f / 16.0f) < 1e-3f) {
                CHECK(v0.uv[1] > v1.uv[1]); // Top (pillow) has v=6/64 > bottom (wood) v=0
                checked_head_north = true;
            }
            // South face of footboard mattress at y=[3/16..9/16]
            if (v0.normal[2] > 0.9f && std::fabs(v0.pos[1] - 9.0f / 16.0f) < 1e-3f &&
                std::fabs(v1.pos[1] - 3.0f / 16.0f) < 1e-3f) {
                CHECK(v0.uv[1] > v1.uv[1]); // Top (blanket) has v=28/64 > bottom (wood) v=22/64
                checked_foot_south = true;
            }
        }
    }
    CHECK(checked_head_north);
    CHECK(checked_foot_south);

    // Verify wall banner cloth is tilted outward (bottom Z < top Z for facing=north)
    auto ban_m = mesh_snapshot_box(snap, models, textures, biomes, {5, 65, 5}, {5, 65, 5}, mopts);
    REQUIRE(ban_m.ok());
    float top_cloth_z = 0.0f, bot_cloth_z = 0.0f;
    bool found_cloth = false;
    for (const auto& b : ban_m.value().batches) {
        if (ban_m.value().texture_ids[b.texture_index].starts_with("mmep:banner/")) {
            for (const auto& v : b.vertices) {
                if (v.pos[1] > 0.9f) { top_cloth_z = v.pos[2]; found_cloth = true; }
                if (v.pos[1] < -0.5f) { bot_cloth_z = v.pos[2]; }
            }
        }
    }
    REQUIRE(found_cloth);
    CHECK(bot_cloth_z < top_cloth_z - 0.01f);

    // Verify sign emitted procedural Cutout text overlay with emissive==15 and non-empty pixels
    auto sign_m = mesh_snapshot_box(snap, models, textures, biomes, {8, 64, 2}, {8, 64, 2}, mopts);
    REQUIRE(sign_m.ok());
    std::string sign_tex_id;
    bool sign_emissive = false;
    for (const auto& b : sign_m.value().batches) {
        const auto& tid = sign_m.value().texture_ids[b.texture_index];
        if (tid.starts_with("mmep:signtext/")) {
            sign_tex_id = tid;
            CHECK(b.bucket == AlphaClass::Cutout);
            for (const auto& v : b.vertices) {
                if (v.emissive == 15) sign_emissive = true;
            }
        }
    }
    REQUIRE_FALSE(sign_tex_id.empty());
    CHECK(sign_emissive);
    auto stex = textures.find_cached_texture(sign_tex_id);
    REQUIRE(stex != nullptr);
    int non_zero_px = 0;
    for (std::size_t i = 3; i < stex->rgba_first_frame.size(); i += 4) {
        if (stex->rgba_first_frame[i] >= 128) ++non_zero_px;
    }
    CHECK(non_zero_px > 40);

    // Verify player_head resolved 1.21.9+ profile.texture directly from VFS
    auto head_m = mesh_snapshot_box(snap, models, textures, biomes, {10, 64, 2}, {10, 64, 2}, mopts);
    REQUIRE(head_m.ok());
    bool used_custom_head = false;
    for (const auto& tid : head_m.value().texture_ids) {
        if (tid == "mypack:entity/custom_knight") used_custom_head = true;
    }
    CHECK(used_custom_head);
}

TEST_CASE("Step 6: Pre-1.13 iron_door lower/upper sync and iron_door[half=upper] Cutout top texture", "[world][assets][step6]") {
    using namespace mmep::world;
    using namespace mmep::nbt;
    using namespace mmep::assets;

    // 1. Build a pre-1.13 chunk with iron_door (id=71) lower (meta=2 -> west, closed) at y=64 and upper (meta=9 -> hinge=right) at y=65
    std::vector<std::int8_t> blocks(4096, 0);
    std::vector<std::int8_t> data(2048, 0);
    auto put_legacy = [&](int lx, int ly, int lz, std::uint8_t bid, std::uint8_t meta) {
        const std::size_t idx = static_cast<std::size_t>((ly * 16 + lz) * 16 + lx);
        blocks[idx] = static_cast<std::int8_t>(bid);
        const std::size_t bi = idx >> 1U;
        if (idx & 1U) {
            data[bi] = static_cast<std::int8_t>((static_cast<std::uint8_t>(data[bi]) & 0x0FU) | ((meta & 0x0FU) << 4U));
        } else {
            data[bi] = static_cast<std::int8_t>((static_cast<std::uint8_t>(data[bi]) & 0xF0U) | (meta & 0x0FU));
        }
    };
    put_legacy(3, 0, 3, 71, 2); // y=64 (sec 4, ly=0): lower, facing=west, open=false
    put_legacy(3, 1, 3, 71, 9); // y=65 (sec 4, ly=1): upper, hinge=right

    NbtCompound sec;
    sec.set("Y", NbtTag(std::int8_t{4}));
    sec.set("Blocks", NbtTag(std::move(blocks)));
    sec.set("Data", NbtTag(std::move(data)));
    NbtList secs;
    secs.element_type = TagType::Compound;
    secs.items.push_back(NbtTag(std::move(sec)));
    NbtCompound level;
    level.set("xPos", NbtTag(std::int32_t{0}));
    level.set("zPos", NbtTag(std::int32_t{0}));
    level.set("Sections", NbtTag(std::move(secs)));
    NbtCompound root;
    root.set("DataVersion", NbtTag(std::int32_t{1343})); // 1.12.2
    root.set("Level", NbtTag(std::move(level)));

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    auto dec = decode_chunk_nbt(NamedTag{"", NbtTag(std::move(root))}, b_int, bm_int);
    REQUIRE(dec.ok());

    const auto& lo = b_int.get(dec.value().get_block(3, 64, 3));
    const auto& hi = b_int.get(dec.value().get_block(3, 65, 3));
    REQUIRE(lo.id == "minecraft:iron_door");
    REQUIRE(hi.id == "minecraft:iron_door");
    CHECK(lo.properties.at("half") == "lower");
    CHECK(lo.properties.at("facing") == "west");
    CHECK(lo.properties.at("hinge") == "right");
    CHECK(hi.properties.at("half") == "upper");
    CHECK(hi.properties.at("facing") == "west");
    CHECK(hi.properties.at("open") == "false");
    CHECK(hi.properties.at("hinge") == "right");

    // 2. Verify ModelResolver maps iron_door[half=upper] to iron_door_top (Cutout), NOT iron_door_bottom
    auto make_window_png = [](bool has_window) {
        std::vector<std::uint8_t> px(16 * 16 * 4, 255);
        if (has_window) {
            for (int y = 3; y < 7; ++y) {
                for (int x = 4; x < 12; ++x) {
                    px[(static_cast<std::size_t>(y) * 16 + static_cast<std::size_t>(x)) * 4 + 3] = 0;
                }
            }
        }
        std::vector<std::uint8_t> out;
        auto cb = [](void* ctx, void* d, int sz) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
            const auto* p = static_cast<const std::uint8_t*>(d);
            v->insert(v->end(), p, p + sz);
        };
        REQUIRE(stbi_write_png_to_func(cb, &out, 16, 16, 4, px.data(), 64) != 0);
        return out;
    };
    auto str_b = [](std::string_view s) { return std::vector<std::uint8_t>(s.begin(), s.end()); };
    const std::string door_bs = R"({"variants":{
        "facing=west,half=lower,hinge=right,open=false":{"model":"minecraft:block/iron_door_bottom"},
        "facing=west,half=upper,hinge=right,open=false":{"model":"minecraft:block/iron_door_top"}
    }})";
    const std::string door_bot_m = R"({"elements":[{"from":[0,0,0],"to":[3,16,16],"faces":{"east":{"texture":"#bottom"}}}],"textures":{"bottom":"minecraft:block/iron_door_bottom"}})";
    const std::string door_top_m = R"({"elements":[{"from":[0,0,0],"to":[3,16,16],"faces":{"east":{"texture":"#top"}}}],"textures":{"top":"minecraft:block/iron_door_top"}})";
    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/iron_door_bottom.png", make_window_png(false)},
        {"assets/minecraft/textures/block/iron_door_top.png", make_window_png(true)},
        {"assets/minecraft/blockstates/iron_door.json", str_b(door_bs)},
        {"assets/minecraft/models/block/iron_door_bottom.json", str_b(door_bot_m)},
        {"assets/minecraft/models/block/iron_door_top.json", str_b(door_top_m)},
    });
    REQUIRE(zip.ok());
    TempHardeningDir tmp("iron_door_upper");
    const auto jar = tmp.dir / "door.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(jar, zip.value()).ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"v", "v", SourceLayer::VanillaBase, jar, true, 0}).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);

    const auto app = models.resolve(hi.id, hi.properties, 0);
    REQUIRE_FALSE(app.is_missing_fallback);
    REQUIRE_FALSE(app.parts.empty());
    REQUIRE_FALSE(app.parts.front().model->elements.empty());
    const auto& east_face = app.parts.front().model->elements.front().faces[static_cast<std::size_t>(Direction::East)];
    REQUIRE(east_face.has_value());
    CHECK(east_face->texture == "minecraft:block/iron_door_top");
    auto top_tex = textures.load_texture(east_face->texture);
    REQUIRE(top_tex.ok());
    CHECK(top_tex.value()->alpha_class == AlphaClass::Cutout);
}

TEST_CASE("Batch 10: 32x32 aligned 8px-gutter atlas keeps 0% neighbor bleed through mip level 4", "[atlas][batch10]") {
    using namespace mmep::assets;
    using namespace mmep::render;

    auto make_solid_png = [](std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        std::vector<std::uint8_t> px(16ULL * 16ULL * 4ULL);
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i + 0] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = 255;
        }
        std::vector<std::uint8_t> out;
        auto cb = [](void* ctx, void* d, int sz) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
            const auto* p = static_cast<const std::uint8_t*>(d);
            v->insert(v->end(), p, p + sz);
        };
        REQUIRE(stbi_write_png_to_func(cb, &out, 16, 16, 4, px.data(), 64) != 0);
        return out;
    };

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/red_tile.png", make_solid_png(240, 10, 10)},
        {"assets/minecraft/textures/block/green_tile.png", make_solid_png(10, 220, 20)},
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "v", SourceLayer::VanillaBase, {}, true, 0}, zip.value()).ok());
    TextureRegistry textures(vfs);

    DynamicTextureAtlas atlas(512, 512, 8);
    const auto uv_red = atlas.ensure_texture("minecraft:block/red_tile", textures);
    const auto uv_green = atlas.ensure_texture("minecraft:block/green_tile", textures);
    const auto dirty = atlas.take_dirty_rows();
    CHECK((dirty.y_start % 16) == 0);
    CHECK((dirty.y_height % 16) == 0);

    const int red_y = static_cast<int>(std::lround(uv_red.v0 * 512.0f));
    const int green_x = static_cast<int>(std::lround(uv_green.u0 * 512.0f));
    const int green_y = static_cast<int>(std::lround(uv_green.v0 * 512.0f));
    CHECK(red_y >= 64);
    CHECK(((green_x - 8) % 32) == 0);
    CHECK(((green_y - 8) % 32) == 0);

    // Downsample all 4 times to Mip 4 (32x32) where each 32x32 cell is exactly 2x2 texels
    const auto m1 = downsample_atlas_mip_rgba(atlas.rgba().data(), 512, 512, 4);
    const auto m2 = downsample_atlas_mip_rgba(m1.data(), 256, 256, 4);
    const auto m3 = downsample_atlas_mip_rgba(m2.data(), 128, 128, 4);
    const auto m4 = downsample_atlas_mip_rgba(m3.data(), 64, 64, 2);

    const int cell_x4 = (green_x - 8) / 16;
    const int cell_y4 = (green_y - 8) / 16;
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const std::size_t off = (static_cast<std::size_t>(cell_y4 + dy) * 32ULL +
                                     static_cast<std::size_t>(cell_x4 + dx)) * 4ULL;
            CHECK(m4[off + 0] == 10);
            CHECK(m4[off + 1] == 220);
            CHECK(m4[off + 2] == 20);
            CHECK(m4[off + 3] == 255);
        }
    }
}

TEST_CASE("Batch 10: void-bottom culling, redstone overlay offset, and Piglin/Dragon 3D heads", "[mesher][batch10]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    auto make_png = [](int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i + 0] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = a;
        }
        std::vector<std::uint8_t> out;
        auto cb = [](void* ctx, void* d, int sz) {
            auto* v = static_cast<std::vector<std::uint8_t>*>(ctx);
            const auto* p = static_cast<const std::uint8_t*>(d);
            v->insert(v->end(), p, p + sz);
        };
        REQUIRE(stbi_write_png_to_func(cb, &out, w, h, 4, px.data(), w * 4) != 0);
        return out;
    };
    auto str_b = [](std::string_view s) { return std::vector<std::uint8_t>(s.begin(), s.end()); };

    const std::string cube_bs = R"({"variants":{"":{"model":"minecraft:block/bedrock"}}})";
    const std::string cube_m = R"({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
        "down":{"texture":"#all","cullface":"down"},"up":{"texture":"#all","cullface":"up"},
        "north":{"texture":"#all","cullface":"north"},"south":{"texture":"#all","cullface":"south"},
        "west":{"texture":"#all","cullface":"west"},"east":{"texture":"#all","cullface":"east"}
    }}],"textures":{"all":"minecraft:block/bedrock"}})";
    const std::string rs_bs = R"({"variants":{"":{"model":"minecraft:block/redstone_dust_dot"}}})";
    const std::string rs_m = R"({"elements":[
        {"from":[0,0.25,0],"to":[16,0.25,16],"faces":{"up":{"texture":"#line","tintindex":0}}},
        {"from":[0,0.25,0],"to":[16,0.25,16],"faces":{"up":{"texture":"#overlay"}}}
    ],"textures":{"line":"minecraft:block/redstone_dust_dot","overlay":"minecraft:block/redstone_dust_overlay"}})";

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/bedrock.png", make_png(16, 16, 80, 80, 80, 255)},
        {"assets/minecraft/textures/block/redstone_dust_dot.png", make_png(16, 16, 200, 20, 20, 255)},
        {"assets/minecraft/textures/block/redstone_dust_overlay.png", make_png(16, 16, 255, 255, 255, 255)},
        {"assets/minecraft/textures/entity/piglin/piglin.png", make_png(64, 64, 210, 150, 120, 255)},
        {"assets/minecraft/textures/entity/enderdragon/dragon.png", make_png(256, 256, 30, 30, 35, 255)},
        {"assets/minecraft/blockstates/bedrock.json", str_b(cube_bs)},
        {"assets/minecraft/models/block/bedrock.json", str_b(cube_m)},
        {"assets/minecraft/blockstates/redstone_wire.json", str_b(rs_bs)},
        {"assets/minecraft/models/block/redstone_dust_dot.json", str_b(rs_m)},
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "v", SourceLayer::VanillaBase, {}, true, 0}, zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    // 1. Void-bottom culling drops downward faces at Y=-64
    {
        BlockStateInterner bi;
        BiomeInterner bmi;
        auto chunk = std::make_shared<ChunkData>();
        chunk->pos = {0, 0};
        chunk->y_pos = -4;
        chunk->set_block(2, -64, 2, bi.intern_simple("minecraft:bedrock"));
        ChunkGridSnapshot snap;
        snap.block_interner = &bi;
        snap.biome_interner = &bmi;
        snap.chunks.emplace(ChunkPos{0, 0}, chunk);

        MeshOptions opt_no_cull{};
        opt_no_cull.cull_void_bottom = false;
        auto r0 = mesh_snapshot_box(snap, models, textures, biomes, {2, -64, 2}, {2, -64, 2}, opt_no_cull);
        REQUIRE(r0.ok());
        CHECK(r0.value().stats.total_triangles == 12);

        MeshOptions opt_cull{};
        opt_cull.cull_void_bottom = true;
        opt_cull.world_min_y = -64;
        auto r1 = mesh_snapshot_box(snap, models, textures, biomes, {2, -64, 2}, {2, -64, 2}, opt_cull);
        REQUIRE(r1.ok());
        CHECK(r1.value().stats.total_triangles == 10);
    }

    // 2. Redstone dust overlay pushed strictly above coplanar redstone dust base (zero Cycles black dots)
    {
        BlockStateInterner bi;
        BiomeInterner bmi;
        auto chunk = std::make_shared<ChunkData>();
        chunk->pos = {0, 0};
        chunk->set_block(1, 10, 1, bi.intern_simple("minecraft:redstone_wire"));
        ChunkGridSnapshot snap;
        snap.block_interner = &bi;
        snap.biome_interner = &bmi;
        snap.chunks.emplace(ChunkPos{0, 0}, chunk);

        auto r = mesh_snapshot_box(snap, models, textures, biomes, {1, 10, 1}, {1, 10, 1}, MeshOptions{});
        REQUIRE(r.ok());
        float dot_y = -1.0f;
        float ov_y = -1.0f;
        for (const auto& b : r.value().batches) {
            const auto& tid = r.value().texture_ids[b.texture_index];
            if (tid == "minecraft:block/redstone_dust_dot" && !b.vertices.empty()) dot_y = b.vertices[0].pos[1];
            if (tid == "minecraft:block/redstone_dust_overlay" && !b.vertices.empty()) ov_y = b.vertices[0].pos[1];
        }
        REQUIRE(dot_y >= 0.0f);
        REQUIRE(ov_y >= 0.0f);
        CHECK(ov_y > dot_y + 0.0005f);
    }

    // 3. Piglin head (cranium + snout + 2 tusks + 2 tilted ears = 6 boxes = 72 tris)
    //    and Dragon head (cranium + snout + hinged jaw + 2 horns + 2 nostrils = 7 boxes = 84 tris; jaw opens when powered)
    {
        BlockStateInterner bi;
        BiomeInterner bmi;
        auto chunk = std::make_shared<ChunkData>();
        chunk->pos = {0, 0};
        chunk->set_block(0, 10, 0, bi.intern(BlockState{"minecraft:piglin_head", {{"rotation", "0"}, {"powered", "false"}}, std::nullopt, false}));
        chunk->set_block(2, 10, 0, bi.intern(BlockState{"minecraft:dragon_head", {{"rotation", "0"}, {"powered", "false"}}, std::nullopt, false}));
        chunk->set_block(4, 10, 0, bi.intern(BlockState{"minecraft:dragon_head", {{"rotation", "0"}, {"powered", "true"}}, std::nullopt, false}));
        ChunkGridSnapshot snap;
        snap.block_interner = &bi;
        snap.biome_interner = &bmi;
        snap.chunks.emplace(ChunkPos{0, 0}, chunk);

        auto rp = mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {0, 10, 0}, MeshOptions{});
        REQUIRE(rp.ok());
        CHECK(rp.value().stats.total_triangles == 72); // 6 boxes * 12 tris

        auto rd0 = mesh_snapshot_box(snap, models, textures, biomes, {2, 10, 0}, {2, 10, 0}, MeshOptions{});
        auto rd1 = mesh_snapshot_box(snap, models, textures, biomes, {4, 10, 0}, {4, 10, 0}, MeshOptions{});
        REQUIRE(rd0.ok());
        REQUIRE(rd1.ok());
        CHECK(rd0.value().stats.total_triangles == 84); // 7 boxes * 12 tris
        CHECK(rd1.value().stats.total_triangles == 84);
        auto min_y_of = [](const MeshResult& mr) {
            float lo = 1e9f;
            for (const auto& b : mr.batches) {
                for (const auto& v : b.vertices) lo = std::min(lo, v.pos[1]);
            }
            return lo;
        };
        // Powered dragon head opens lower jaw noticeably downward
        CHECK(min_y_of(rd1.value()) < min_y_of(rd0.value()) - 0.08f);
    }
}

TEST_CASE("Batch 10: skinrestorer offline UUID v4/v3 lookup and standalone clipboard temp world", "[world][clipboard][batch10]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    TempHardeningDir tmp("batch10_sr_struct");

    // 1. skinrestorer/*.json signed profileId -> profileName lookup (does NOT mislabel filename UUID wearing another skin)
    {
        const auto wdir = tmp.dir / "srv_world";
        std::filesystem::create_directories(wdir / "playerdata");
        std::filesystem::create_directories(wdir / "skinrestorer");

        auto write_player_dat = [&](const std::string& uuid_name) {
            NbtCompound root;
            NbtList pos;
            pos.element_type = TagType::Double;
            pos.items = {NbtTag(10.0), NbtTag(64.0), NbtTag(20.0)};
            root.set("Pos", NbtTag(std::move(pos)));
            root.set("Dimension", NbtTag(std::string("minecraft:overworld")));
            auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(root))});
            REQUIRE(wire.ok());
            auto gz = mmep::io::gzip_compress(wire.value());
            REQUIRE(gz.ok());
            REQUIRE(mmep::io::write_file_atomic_durable(wdir / "playerdata" / (uuid_name + ".dat"), gz.value()).ok());
        };

        // Base64 of {"profileId":"11112222333344448888aaaabbbbcccc","profileName":"TestBuilder"}
        const std::string sr_json = R"({
            "provider": "mojang",
            "argument": "TestBuilder",
            "value": {
                "name": "textures",
                "value": "eyJwcm9maWxlSWQiOiIxMTExMjIyMjMzMzM0NDQ0ODg4OGFhYWFiYmJiY2NjYyIsInByb2ZpbGVOYW1lIjoiVGVzdEJ1aWxkZXIifQ=="
            }
        })";
        REQUIRE(mmep::io::write_file_atomic_durable(
            wdir / "skinrestorer" / "00000000-0000-3000-8000-000000000001.json",
            std::vector<std::uint8_t>(sr_json.begin(), sr_json.end())).ok());

        write_player_dat("11112222-3333-4444-8888-aaaabbbbcccc");
        write_player_dat("00000000-0000-3000-8000-000000000001");

        const auto players = scan_world_players(wdir);
        REQUIRE(players.size() == 2);
        bool found_v4 = false;
        bool other_not_mislabeled = false;
        for (const auto& p : players) {
            if (p.uuid == "11112222-3333-4444-8888-aaaabbbbcccc") {
                found_v4 = true;
                CHECK(p.name == "TestBuilder");
                CHECK(p.name_resolved);
                CHECK(p.uuid_version == 4);
            } else if (p.uuid == "00000000-0000-3000-8000-000000000001") {
                other_not_mislabeled = (p.name != "TestBuilder");
            }
        }
        CHECK(found_v4);
        CHECK(other_not_mislabeled);
    }

    // 2. Standalone structure temp world materialization via write_clipboard_as_temp_world
    {
        VoxelClipboard clip;
        clip.name = "MiniTower";
        clip.width = 4;
        clip.height = 4;
        clip.length = 4;
        clip.palette = {
            BlockState{"minecraft:air", {}, std::nullopt, false},
            BlockState{"minecraft:stone_bricks", {}, std::nullopt, false},
            BlockState{"minecraft:chest", {{"facing", "north"}}, std::nullopt, false},
        };
        clip.blocks.assign(clip.volume(), 0U);
        clip.blocks[clip.index(0, 0, 0)] = 1U;
        clip.blocks[clip.index(2, 1, 2)] = 2U;
        ClipboardBlockEntity be;
        be.local_pos = {2, 1, 2};
        be.id = "minecraft:chest";
        clip.block_entities.push_back(std::move(be));

        const auto sw_dir = tmp.dir / "struct_world";
        auto wr = write_clipboard_as_temp_world(clip, sw_dir, {0, 0, 0});
        REQUIRE(wr.ok());
        CHECK(wr.value() == 1);

        auto sess_res = WorldSession::open(sw_dir, "minecraft:overworld", WorldSessionOptions{.read_only = true});
        REQUIRE(sess_res.ok());
        auto& sess = *sess_res.value();
        auto b0 = sess.get_block({0, 0, 0});
        auto b1 = sess.get_block({2, 1, 2});
        REQUIRE(b0.ok());
        REQUIRE(b1.ok());
        CHECK(sess.block_interner().get(b0.value()).id == "minecraft:stone_bricks");
        CHECK(sess.block_interner().get(b1.value()).id == "minecraft:chest");
        auto ch = sess.get_chunk_shared({0, 0});
        REQUIRE(ch.ok());
        REQUIRE(ch.value() != nullptr);
        CHECK(ch.value()->block_entities.size() == 1);
    }
}
