// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/export/structure_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/net/http_client.hpp"
#include "mmep/net/modrinth_client.hpp"
#include "mmep/net/mojang_versions.hpp"
#include "mmep/world/brush_ops.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/session_lock.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_session.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace mmep;

namespace {

struct ScopedTempDir {
    std::filesystem::path dir;
    explicit ScopedTempDir(std::string_view tag) {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() /
              ("mmep_egm_p0_" + std::string(tag) + "_" + std::to_string(ts));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("EGM P0 #28: xxhash32 has zero UB on empty and short spans", "[egm][p0][io]") {
    const std::span<const std::uint8_t> empty_span{};
    const std::uint32_t h0 = io::xxhash32(empty_span, 0);
    REQUIRE(h0 == 0x02CC5D05U); // Official xxHash32("", seed=0) test vector

    for (std::size_t len = 1; len <= 33; ++len) {
        std::vector<std::uint8_t> buf(len, static_cast<std::uint8_t>(len));
        const std::uint32_t h = io::xxhash32(buf, 42);
        REQUIRE(h == io::xxhash32(buf, 42));
    }
}

TEST_CASE("EGM P0 #26: SessionLock::is_locked preserves active own lock", "[egm][p0][world]") {
    ScopedTempDir tmp("lock");
    auto lock_res = world::SessionLock::acquire(tmp.dir);
    REQUIRE(lock_res.ok());

    // Calling is_locked() while holding our own lock MUST report true and MUST NOT drop our lock!
    REQUIRE(world::SessionLock::is_locked(tmp.dir));
    REQUIRE(lock_res.value().verify_still_owned().ok());

    lock_res.value().release();
    REQUIRE_FALSE(world::SessionLock::is_locked(tmp.dir));
}

TEST_CASE("EGM P0 #22: WorldSession::save_dirty_chunks enforces session.lock after safe_copy_mode toggle",
          "[egm][p0][world]") {
    ScopedTempDir tmp("safelock");
    world::BenchWorldOptions cfg{};
    cfg.output_dir = tmp.dir;
    cfg.preset = "standard";
    cfg.chunks = 9;
    REQUIRE(world::generate_bench_world(cfg).ok());

    world::WorldSessionOptions opts{};
    opts.safe_copy_mode = true; // Does not acquire session.lock on open
    auto ws_res = world::WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    REQUIRE(ws.set_block({1, 64, 1}, gold).ok());

    // Simulate disabling safe_copy_mode after opening without session_lock_
    ws.set_safe_copy_mode(false);

    // Acquire an external SessionLock (simulating a running Minecraft instance)
    auto ext_lock = world::SessionLock::acquire(tmp.dir);
    REQUIRE(ext_lock.ok());

    // Direct save MUST be rejected because external session.lock is held!
    auto blocked = ws.save_dirty_chunks(false);
    REQUIRE_FALSE(blocked.ok());

    // Once external lock is released, save_dirty_chunks acquires a temporary lock and succeeds.
    ext_lock.value().release();
    auto saved = ws.save_dirty_chunks(false);
    REQUIRE(saved.ok());
    REQUIRE(saved.value().chunks_written == 1);
}

TEST_CASE("EGM P0 #23: Anvil113To115 single-entry uniform section encodes 256-long BlockStates",
          "[egm][p0][world]") {
    world::BlockStateInterner b_int;
    world::BiomeInterner bm_int;
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto plains = bm_int.intern("minecraft:plains");

    world::ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 1976; // Minecraft 1.14.4
    ch.storage_format = world::ChunkStorageFormat::Anvil113To115;
    ch.dirty = true;

    auto sec = std::make_shared<world::ChunkSection>();
    sec->fill_blocks(stone);
    sec->fill_biomes(plains, world::BiomeResolution::Grid4x4x4);
    ch.sections.emplace(std::int8_t{4}, std::move(sec));

    auto encoded = world::encode_chunk_nbt(ch, b_int, bm_int);
    REQUIRE(encoded.ok());

    const auto* root = encoded.value().tag.as_compound();
    REQUIRE(root != nullptr);
    const auto* level = root->get_compound("Level");
    REQUIRE(level != nullptr);
    const auto* secs = level->get_list("Sections");
    REQUIRE(secs != nullptr);
    REQUIRE(secs->size() == 1);
    const auto* s0 = secs->items[0].as_compound();
    REQUIRE(s0 != nullptr);
    const auto* bs = s0->get("BlockStates");
    REQUIRE(bs != nullptr);
    const auto* longs = bs->as_long_array();
    REQUIRE(longs != nullptr);
    REQUIRE(longs->size() == 256); // Must NOT be 0!

    auto decoded = world::decode_chunk_nbt(encoded.value(), b_int, bm_int);
    REQUIRE(decoded.ok());
    REQUIRE(decoded.value().get_block(7, 64, 7) == stone);
}

TEST_CASE("EGM P0 #24: replace_local_box preserves untouched BlockEntities and scheduled ticks",
          "[egm][p0][world]") {
    world::BlockStateInterner b_int;
    const auto dirt = b_int.intern_simple("minecraft:dirt");
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto chest = b_int.intern_simple("minecraft:chest");

    world::ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 4189;
    ch.storage_format = world::ChunkStorageFormat::Modern118Plus;

    // Fill section Y=4 (world Y=64..79) with dirt, put one existing chest at (2,64,2) and one stone at (5,64,5)
    auto sec = std::make_shared<world::ChunkSection>();
    sec->fill_blocks(dirt);
    sec->set_block(2, 0, 2, chest);
    ch.sections.emplace(std::int8_t{4}, std::move(sec));

    // Attach BlockEntity to the pre-existing chest at (2,64,2) and scheduled ticks at (2,64,2) and (3,64,3)
    nbt::NbtCompound be_c;
    be_c.set("id", nbt::NbtTag(std::string("minecraft:chest")));
    be_c.set("x", nbt::NbtTag(std::int32_t{2}));
    be_c.set("y", nbt::NbtTag(std::int32_t{64}));
    be_c.set("z", nbt::NbtTag(std::int32_t{2}));
    auto be_wire = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(be_c)});
    REQUIRE(be_wire.ok());
    ch.block_entities.push_back(world::RawBlockEntity{{2, 64, 2}, "minecraft:chest", be_wire.value()});

    auto make_tick = [](std::int32_t x, std::int32_t y, std::int32_t z) {
        nbt::NbtCompound tc;
        tc.set("x", nbt::NbtTag(x));
        tc.set("y", nbt::NbtTag(y));
        tc.set("z", nbt::NbtTag(z));
        return nbt::NbtTag(std::move(tc));
    };
    nbt::NbtList ticks;
    ticks.element_type = nbt::TagType::Compound;
    ticks.items.push_back(make_tick(2, 64, 2)); // on untouched chest
    ticks.items.push_back(make_tick(3, 64, 3)); // on dirt (will be replaced)
    ch.passthrough_root.set("block_ticks", nbt::NbtTag(std::move(ticks)));

    // Full-section all_match branch: replace dirt -> chest across entire section!
    // Pre-existing chest at (2,64,2) did NOT change, so its BlockEntity and tick MUST survive!
    auto r1 = ch.replace_local_box(
        0, 15, 64, 79, 0, 15,
        [dirt](world::RuntimeStateId sid) { return sid == dirt; },
        chest);
    REQUIRE(r1.blocks_changed == 4095);
    REQUIRE(r1.block_entities_removed == 0);
    REQUIRE(ch.block_entities.size() == 1);
    REQUIRE(ch.block_entities[0].pos == world::BlockPos{2, 64, 2});

    const auto* remaining_ticks = ch.passthrough_root.get_list("block_ticks");
    REQUIRE(remaining_ticks != nullptr);
    REQUIRE(remaining_ticks->size() == 1);
    REQUIRE(remaining_ticks->items[0].as_compound()->get_int("x") == 2);

    // Partial-box branch: set (5,64,5) to stone with a tick, then replace chest -> dirt in [4..6, 64..64, 4..6]
    ch.set_block(5, 64, 5, stone);
    ch.passthrough_root.get("block_ticks")->as_list()->items.push_back(make_tick(5, 64, 5));
    auto r2 = ch.replace_local_box(
        4, 6, 64, 64, 4, 6,
        [chest](world::RuntimeStateId sid) { return sid == chest; },
        dirt);
    REQUIRE(r2.blocks_changed == 8);
    // Stone tick at (5,64,5) was NOT replaced so it must survive!
    const auto* ticks_after = ch.passthrough_root.get_list("block_ticks");
    REQUIRE(ticks_after != nullptr);
    REQUIRE(ticks_after->size() == 2);
}

TEST_CASE("EGM P0 #8 & #25: WorldSession concurrent readers + bulk edit with duplicate filter & atomic undo counters",
          "[egm][p0][world]") {
    ScopedTempDir tmp("concurrent");
    world::BenchWorldOptions cfg{};
    cfg.output_dir = tmp.dir;
    cfg.preset = "standard";
    cfg.chunks = 9;
    REQUIRE(world::generate_bench_world(cfg).ok());

    world::WorldSessionOptions opts{};
    opts.safe_copy_mode = true;
    auto ws_res = world::WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    // Preload existing chunks and duplicate them in filter to exercise deduplication
    std::vector<world::ChunkPos> existing;
    std::vector<world::ChunkPos> dup_filter;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            if (ws.get_chunk_shared({cx, cz}).ok()) {
                existing.push_back({cx, cz});
                dup_filter.push_back({cx, cz});
                dup_filter.push_back({cx, cz});
            }
        }
    }
    REQUIRE_FALSE(existing.empty());

    const auto stone = ws.block_interner().intern_simple("minecraft:stone");
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");

    std::atomic<bool> stop_reader{false};
    std::thread reader([&]() {
        while (!stop_reader.load(std::memory_order_relaxed)) {
        for (const auto& cp : existing) {
            auto ch = ws.find_loaded_chunk_shared(cp);
            if (ch) {
                (void)ch->get_block(0, 64, 0);
                (void)ch->block_entities.size();
            }
        }
            (void)ws.undo_count();
            (void)ws.redo_count();
            (void)ws.edit_revision();
        }
    });

    world::BulkEditOptions bopt{};
    bopt.thread_count = 4;
    bopt.record_undo = true;
    bopt.existing_chunks_filter = &dup_filter;

    auto r1 = ws.fill_box_parallel({-16, 64, -16}, {31, 68, 31}, gold, bopt);
    REQUIRE(r1.ok());
    REQUIRE(r1.value().blocks_changed > 0);
    REQUIRE(ws.undo_count() == 1);

    auto r2 = ws.fill_box_parallel({-16, 64, -16}, {31, 68, 31}, stone, bopt);
    REQUIRE(r2.ok());
    REQUIRE(ws.undo_count() == 2);

    REQUIRE(ws.undo().ok());
    REQUIRE(ws.undo_count() == 1);
    REQUIRE(ws.redo_count() == 1);
    REQUIRE(ws.redo().ok());
    REQUIRE(ws.undo_count() == 2);
    REQUIRE(ws.redo_count() == 0);

    stop_reader.store(true, std::memory_order_relaxed);
    reader.join();
}

TEST_CASE("EGM P0 #29: VoxelClipboard volume overflow and truncated storage safety", "[egm][p0][world]") {
    world::VoxelClipboard huge;
    huge.width = 5000000;
    huge.height = 5000000;
    huge.length = 5000000;
    huge.palette.push_back(world::BlockState{"minecraft:air", {}, std::nullopt, false});
    huge.blocks.push_back(0);
    REQUIRE(huge.volume() == 0);
    REQUIRE_FALSE(huge.has_valid_storage());
    REQUIRE(huge.empty());

    world::VoxelClipboard trunc;
    trunc.width = 4;
    trunc.height = 4;
    trunc.length = 4;
    trunc.palette.push_back(world::BlockState{"minecraft:air", {}, std::nullopt, false});
    trunc.blocks.resize(10, 0); // Too small (< 64)
    REQUIRE(trunc.volume() == 64);
    REQUIRE_FALSE(trunc.has_valid_storage());
    REQUIRE_FALSE(trunc.trim_empty_bounds());
    auto rot = trunc.rotated_y_90(1);
    REQUIRE(rot.blocks.size() == 10);
    auto flp = trunc.flipped(true, false);
    REQUIRE(flp.blocks.size() == 10);

    ScopedTempDir tmp("clip_trunc");
    REQUIRE_FALSE(world::write_clipboard_as_temp_world(trunc, tmp.dir / "w").ok());
}

TEST_CASE("EGM P0 #10: Schematic and structure importers reject signed integer overflow dimensions",
          "[egm][p0][export]") {
    // 1. Sponge .schem with 2,000,000^3 -> overflows int64_t if multiplied directly
    {
        nbt::NbtCompound root;
        root.set("Version", nbt::NbtTag(std::int32_t{2}));
        root.set("Width", nbt::NbtTag(std::int32_t{2000000}));
        root.set("Height", nbt::NbtTag(std::int32_t{2000000}));
        root.set("Length", nbt::NbtTag(std::int32_t{2000000}));
        auto raw = nbt::serialize_nbt(nbt::NamedTag{"Schematic", nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto res = exporter::import_schem_bytes(raw.value());
        REQUIRE_FALSE(res.ok());
    }
    // 2. Vanilla .nbt structure with 2,000,000^3
    {
        nbt::NbtCompound root;
        nbt::NbtList sz;
        sz.element_type = nbt::TagType::Int;
        sz.items = {
            nbt::NbtTag(std::int32_t{2000000}),
            nbt::NbtTag(std::int32_t{2000000}),
            nbt::NbtTag(std::int32_t{2000000}),
        };
        root.set("size", nbt::NbtTag(std::move(sz)));
        root.set("palette", nbt::NbtTag(nbt::NbtList{}));
        root.set("blocks", nbt::NbtTag(nbt::NbtList{}));
        auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto res = exporter::import_vanilla_nbt_structure_bytes(raw.value());
        REQUIRE_FALSE(res.ok());
    }
    // 3. Litematic with extreme Position + Size that would overflow int32_t
    {
        nbt::NbtCompound pos;
        pos.set("x", nbt::NbtTag(std::int32_t{2147483000}));
        pos.set("y", nbt::NbtTag(std::int32_t{0}));
        pos.set("z", nbt::NbtTag(std::int32_t{0}));
        nbt::NbtCompound sz;
        sz.set("x", nbt::NbtTag(std::int32_t{2000}));
        sz.set("y", nbt::NbtTag(std::int32_t{10}));
        sz.set("z", nbt::NbtTag(std::int32_t{10}));
        nbt::NbtCompound reg;
        reg.set("Position", nbt::NbtTag(std::move(pos)));
        reg.set("Size", nbt::NbtTag(std::move(sz)));
        nbt::NbtCompound regions;
        regions.set("R", nbt::NbtTag(std::move(reg)));
        nbt::NbtCompound root;
        root.set("Regions", nbt::NbtTag(std::move(regions)));
        auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto res = exporter::import_litematic_bytes(raw.value());
        REQUIRE_FALSE(res.ok());
    }
}

TEST_CASE("EGM P0 #31-#33: Network SSRF, HTTPS-only, hash enforcement and version traversal guards",
          "[egm][p0][net]") {
    REQUIRE(net::is_safe_https_url("https://cdn.modrinth.com/data/x/y.jar"));
    REQUIRE_FALSE(net::is_safe_https_url("http://cdn.modrinth.com/data/x/y.jar"));
    REQUIRE_FALSE(net::is_safe_https_url("https://127.0.0.1/secret"));
    REQUIRE_FALSE(net::is_safe_https_url("https://localhost/secret"));
    REQUIRE_FALSE(net::is_safe_https_url("https://169.254.169.254/latest/meta-data"));
    REQUIRE_FALSE(net::is_safe_https_url("https://[::1]/secret"));
    REQUIRE_FALSE(net::is_safe_https_url("https://0x7f000001/secret"));
    REQUIRE_FALSE(net::is_safe_https_url("https://cdn.modrinth.com@127.0.0.1/x.jar"));
    REQUIRE_FALSE(net::is_safe_https_url("file:///etc/passwd"));

    ScopedTempDir tmp("net_sec");

    // Empty hashes MUST be rejected by download_modrinth_file before any network call
    net::ModrinthVersionFile bad_hash_file{};
    bad_hash_file.filename = "mod.jar";
    bad_hash_file.url = "https://cdn.modrinth.com/data/abc/mod.jar";
    bad_hash_file.sha512 = "";
    bad_hash_file.sha1 = "";
    REQUIRE_FALSE(net::download_modrinth_file(bad_hash_file, tmp.dir).ok());

    // Untrusted host MUST be rejected even with valid hash syntax
    net::ModrinthVersionFile evil_host_file{};
    evil_host_file.filename = "mod.jar";
    evil_host_file.url = "https://evil.example.com/mod.jar";
    evil_host_file.sha1 = "0123456789abcdef0123456789abcdef01234567";
    REQUIRE_FALSE(net::download_modrinth_file(evil_host_file, tmp.dir).ok());

    // Path traversal version ID MUST be rejected by install_mojang_version
    net::MojangVersionEntry trav{};
    trav.id = "../../pwn";
    trav.url = "https://piston-meta.mojang.com/v1/packages/a/a.json";
    REQUIRE_FALSE(net::install_mojang_version(trav, tmp.dir).ok());

    // Prism Meta parser must URL-encode spaces and drop traversal IDs
    const std::string prism_json = R"({
        "versions": [
            {"version": "3D Shareware v1.34", "type": "snapshot", "releaseTime": "2019-04-01T00:00:00Z"},
            {"version": "../evil", "type": "release", "releaseTime": "2024-01-01T00:00:00Z"}
        ]
    })";
    auto parsed = net::parse_prism_meta_index(prism_json);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().size() == 1);
    REQUIRE(parsed.value()[0].id == "3D Shareware v1.34");
    REQUIRE(parsed.value()[0].url.find("3D%20Shareware%20v1.34.json") != std::string::npos);
}

TEST_CASE("EGM P0 #35 & P1 #47: ModelResolver handles bad JSON types, cyclic composite and deep multipart safely",
          "[egm][p0][assets]") {
    ScopedTempDir tmp("models");
    const auto rp = tmp.dir / "badpack";
    std::filesystem::create_directories(rp / "assets" / "testmod" / "models" / "block");
    std::filesystem::create_directories(rp / "assets" / "testmod" / "blockstates");

    // 1. Model with wrong JSON field types (nulls/strings where numbers/bools expected)
    const std::string bad_types_model = R"({
        "elements": [{
            "from": [null, "oops", true],
            "to": [16, 16, 16],
            "shade": "not_a_bool",
            "light_emission": "bright",
            "faces": {
                "up": { "texture": 12345, "rotation": "ninety", "tintindex": null }
            }
        }]
    })";
    REQUIRE(io::write_file_atomic_durable(
                rp / "assets" / "testmod" / "models" / "block" / "bad_types.json",
                std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(bad_types_model.data()),
                    bad_types_model.size()))
                .ok());

    // 2. Cyclic neoforge:composite referencing itself via 2 children (would be 2^32 exponential DoS!)
    const std::string cyclic_comp = R"({
        "loader": "neoforge:composite",
        "children": {
            "a": { "model": "testmod:block/cyclic_comp" },
            "b": { "model": "testmod:block/cyclic_comp" }
        }
    })";
    REQUIRE(io::write_file_atomic_durable(
                rp / "assets" / "testmod" / "models" / "block" / "cyclic_comp.json",
                std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(cyclic_comp.data()),
                    cyclic_comp.size()))
                .ok());

    // 3. Deeply nested multipart OR condition (50 levels)
    std::string deep_bs = R"({"multipart": [{"when": )";
    for (int i = 0; i < 50; ++i) deep_bs += R"({"OR": [)";
    deep_bs += R"({"north": "true"})";
    for (int i = 0; i < 50; ++i) deep_bs += "]}";
    deep_bs += R"(, "apply": {"model": "testmod:block/bad_types"}}]})";
    REQUIRE(io::write_file_atomic_durable(
                rp / "assets" / "testmod" / "blockstates" / "deep_block.json",
                std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(deep_bs.data()),
                    deep_bs.size()))
                .ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source(
                {"badpack", "badpack", assets::SourceLayer::ResourcePack, rp, true, 0})
                .ok());
    assets::ModelResolver resolver(vfs);

    // Must NOT throw or terminate on malformed types
    auto m1 = resolver.load_model("testmod:block/bad_types");
    REQUIRE(m1.ok());

    // Cyclic composite must finish instantly (microseconds, not 2^32)
    const auto t0 = std::chrono::steady_clock::now();
    auto m2 = resolver.load_model("testmod:block/cyclic_comp");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    REQUIRE(m2.ok());
    REQUIRE(ms < 500);

    // Deeply nested multipart must not stack-overflow
    auto resolved = resolver.resolve("testmod:deep_block", {{"north", "true"}}, 0);
    REQUIRE_FALSE(resolved.is_missing_fallback);
}

TEST_CASE("EGM P0 #11: Bitset cave culling preserves surface and hides sealed underground caves",
          "[egm][p0][mesher]") {
    world::BlockStateInterner b_int;
    world::BiomeInterner bm_int;
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto gold = b_int.intern_simple("minecraft:gold_block");

    auto ch = std::make_shared<world::ChunkData>();
    ch->pos = {0, 0};
    ch->data_version = 4189;
    // Solid cube [0..7, 0..7, 0..7] with sealed interior cave at (3,3,3) lined with gold at (3,2,3)
    for (int y = 0; y < 8; ++y) {
        for (int z = 0; z < 8; ++z) {
            for (int x = 0; x < 8; ++x) {
                ch->set_block(x, y, z, stone);
            }
        }
    }
    ch->set_block(3, 3, 3, world::kAirStateId);
    ch->set_block(3, 2, 3, gold);

    mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks.emplace(world::ChunkPos{0, 0}, ch);

    assets::AssetVfs vfs;
    assets::ModelResolver models(vfs);
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);

    mesher::MeshOptions m_no_cull{};
    m_no_cull.cull_caves = false;
    m_no_cull.colorize_missing_blocks = true;
    auto res_all = mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 0, 0}, {7, 8, 7}, m_no_cull);
    REQUIRE(res_all.ok());

    mesher::MeshOptions m_cull = m_no_cull;
    m_cull.cull_caves = true;
    auto res_cull = mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 0, 0}, {7, 8, 7}, m_cull);
    REQUIRE(res_cull.ok());
    REQUIRE(res_cull.value().stats.faces_emitted > 0);
    // Sealed interior cave faces (6 faces around (3,3,3)) must be culled!
    REQUIRE(res_cull.value().stats.faces_emitted < res_all.value().stats.faces_emitted);
}

TEST_CASE("EGM Pass 2 P0 regressions: brush COW, SessionLock re-acquire, port 443, DAG bomb, OOM structure guards",
          "[egm][p0][pass2]") {
    // 1. P0-07: Non-443 ports must be rejected by is_safe_https_url
    REQUIRE(net::is_safe_https_url("https://cdn.modrinth.com:443/data/x/y.jar"));
    REQUIRE_FALSE(net::is_safe_https_url("https://cdn.modrinth.com:8443/data/x/y.jar"));
    REQUIRE_FALSE(net::is_safe_https_url("https://cdn.modrinth.com:6379/x"));

    ScopedTempDir tmp("pass2_p0");

    // 2. P0-03: Re-acquiring SessionLock in the same process must fail WITHOUT dropping the held lock
    const auto lock_dir = tmp.dir / "lock_world";
    std::filesystem::create_directories(lock_dir);
    auto lock1 = world::SessionLock::acquire(lock_dir);
    REQUIRE(lock1.ok());
    REQUIRE(world::SessionLock::is_locked(lock_dir));
    auto lock2 = world::SessionLock::acquire(lock_dir);
    REQUIRE_FALSE(lock2.ok());
    REQUIRE(world::SessionLock::is_locked(lock_dir));
    REQUIRE(lock1.value().verify_still_owned().ok());

    // 3. P0-01: apply_shape_brush must COW-clone chunks so a reader holding shared_ptr<const ChunkData> is untouched
    const auto wdir = tmp.dir / "brush_world";
    world::BenchWorldOptions wg{};
    wg.output_dir = wdir;
    wg.preset = "standard";
    wg.chunks = 4;
    REQUIRE(world::generate_bench_world(wg).ok());
    {
        auto s_res = world::WorldSession::open(wdir, "minecraft:overworld", {});
        REQUIRE(s_res.ok());
        auto& sess = *s_res.value();
        auto snap_before = sess.get_chunk_shared({0, 0});
        REQUIRE(snap_before.ok());
        REQUIRE(snap_before.value() != nullptr);
        const auto orig_sid = snap_before.value()->get_block(4, 64, 4);
        const auto gold_sid = sess.block_interner().intern_simple("minecraft:gold_block");
        REQUIRE(orig_sid != gold_sid);

        auto br = world::apply_shape_brush(
            sess, {4, 64, 4}, world::BrushShape::Cube, 2, gold_sid, {});
        REQUIRE(br.ok());
        REQUIRE(br.value().stats.blocks_changed > 0);
        // Reader's pre-brush snapshot MUST remain untouched (proves COW isolation)
        REQUIRE(snap_before.value()->get_block(4, 64, 4) == orig_sid);
        auto after_sid = sess.get_block({4, 64, 4});
        REQUIRE(after_sid.ok());
        REQUIRE(after_sid.value() == gold_sid);
    }

    // 4. P0-10: Exponential 20-level binary composite DAG must be capped cleanly without OOM
    const auto dag_rp = tmp.dir / "dag_pack";
    std::filesystem::create_directories(dag_rp / "assets" / "dag" / "models" / "block");
    const std::string leaf = R"({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"minecraft:block/stone"}}}]})";
    REQUIRE(io::write_file_atomic_durable(
                dag_rp / "assets" / "dag" / "models" / "block" / "m20.json",
                std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(leaf.data()), leaf.size()))
                .ok());
    for (int i = 19; i >= 0; --i) {
        const std::string nxt = "dag:block/m" + std::to_string(i + 1);
        const std::string node =
            R"({"loader":"neoforge:composite","children":{"a":{"model":")" + nxt +
            R"("},"b":{"model":")" + nxt + R"("}}})";
        REQUIRE(io::write_file_atomic_durable(
                    dag_rp / "assets" / "dag" / "models" / "block" / ("m" + std::to_string(i) + ".json"),
                    std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(node.data()), node.size()))
                    .ok());
    }
    assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"dag", "dag", assets::SourceLayer::ResourcePack, dag_rp, true, 0}).ok());
    assets::ModelResolver resolver(vfs);
    auto m0 = resolver.load_model("dag:block/m0");
    REQUIRE(m0.ok());
    REQUIRE(m0.value()->elements.size() <= 8192);
    REQUIRE(m0.value()->elements.size() > 0);

    // 5. P0-13: Truncated 100-byte .schem declaring 1000x256x1000 must fail immediately without 1 GiB allocation
    {
        nbt::NbtCompound root;
        root.set("Version", nbt::NbtTag(std::int32_t{2}));
        root.set("Width", nbt::NbtTag(std::int16_t{1000}));
        root.set("Height", nbt::NbtTag(std::int16_t{256}));
        root.set("Length", nbt::NbtTag(std::int16_t{1000}));
        nbt::NbtCompound pal;
        pal.set("minecraft:stone", nbt::NbtTag(std::int32_t{0}));
        root.set("Palette", nbt::NbtTag(std::move(pal)));
        root.set("BlockData", nbt::NbtTag(nbt::ByteArray{0}));
        auto raw = nbt::serialize_nbt(nbt::NamedTag{"Schematic", nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto sr = exporter::import_schem_bytes(raw.value());
        REQUIRE_FALSE(sr.ok());
    }

    // 6. P0-13: Empty vanilla structure .nbt declaring 1000x256x1000 must fail without 1 GiB allocation
    {
        nbt::NbtCompound root;
        nbt::NbtList sz{nbt::TagType::Int, {nbt::NbtTag(std::int32_t{1000}), nbt::NbtTag(std::int32_t{256}), nbt::NbtTag(std::int32_t{1000})}};
        root.set("size", nbt::NbtTag(std::move(sz)));
        nbt::NbtList pal{nbt::TagType::Compound, {}};
        root.set("palette", nbt::NbtTag(std::move(pal)));
        nbt::NbtList blocks{nbt::TagType::Compound, {}};
        root.set("blocks", nbt::NbtTag(std::move(blocks)));
        auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto nr = exporter::import_vanilla_nbt_structure_bytes(raw.value());
        REQUIRE_FALSE(nr.ok());
    }
}
