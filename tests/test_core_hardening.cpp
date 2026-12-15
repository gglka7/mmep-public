// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/schem_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/brush_ops.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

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

    // Simulate an external Minecraft client taking over session.lock with a new timestamp
    {
        const auto lock_file = tmp.dir / "session.lock";
        std::error_code ec;
        std::filesystem::remove(lock_file, ec);
        std::ofstream out(lock_file, std::ios::binary | std::ios::trunc);
        const char fake_ts[8] = {0x00, 0x00, 0x01, 0x7F, 0x11, 0x22, 0x33, 0x44};
        out.write(fake_ts, 8);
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
