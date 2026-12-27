// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/render/voxel_raycast.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/edit_layers.hpp"
#include "mmep/world/legacy_flattening.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace mmep;

namespace {

struct ScopedTempDirP1 {
    std::filesystem::path dir;
    explicit ScopedTempDirP1(std::string_view tag) {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() /
              ("mmep_egm_p1_" + std::string(tag) + "_" + std::to_string(ts));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~ScopedTempDirP1() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("EGM P1 #35 & #36: Pre-1.13 red sandstone, metadata roundtrip, lossless biomes & 4x4 biome box",
          "[egm][p1][world]") {
    // 1. Red sandstone 179:1 / 179:2 and quartz pillar axis roundtrip
    for (const auto& [id, meta] : std::vector<std::pair<std::uint16_t, std::uint8_t>>{
             {179, 0}, {179, 1}, {179, 2},
             {155, 2}, {155, 3}, {155, 4},
             {66, 7}, {27, 10}, {28, 9}, {157, 11},
             {69, 11}, {77, 12}, {143, 3},
             {75, 2}, {76, 4}, {93, 13}, {94, 6}, {149, 5}, {150, 14}}) {
        const auto modern = world::legacy_block_to_modern(id, meta);
        const auto back = world::modern_block_to_legacy(modern);
        REQUIRE(back.has_value());
        CHECK(back->id == id);
        CHECK(back->meta == meta);
    }

    // 2. fill_biome_local_box hits ALL edge 4x4x4 cells when box spans [2..5]
    world::BiomeInterner bm;
    const auto plains = bm.intern("minecraft:plains");
    const auto desert = bm.intern("minecraft:desert");

    world::ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 4189;
    auto sec = std::make_shared<world::ChunkSection>();
    sec->fill_blocks(world::kAirStateId);
    sec->fill_biomes(plains, world::BiomeResolution::Grid4x4x4);
    ch.sections.emplace(std::int8_t{4}, std::move(sec));

    const std::size_t changed = ch.fill_biome_local_box(2, 5, 66, 69, 2, 5, desert);
    REQUIRE(changed > 0);
    // Both cell 0 (coords 0..3) and cell 1 (coords 4..7) across X, Y, Z must now be desert!
    CHECK(ch.get_biome(2, 66, 2) == desert);
    CHECK(ch.get_biome(5, 66, 2) == desert);
    CHECK(ch.get_biome(2, 69, 5) == desert);
    CHECK(ch.get_biome(5, 69, 5) == desert);
    CHECK(ch.get_biome(8, 66, 8) == plains);
}

TEST_CASE("EGM P1 #37: EditLayerStack preserves true world base_state across delete_layer and move_layer",
          "[egm][p1][world]") {
    ScopedTempDirP1 tmp("layers");
    world::BenchWorldOptions cfg{};
    cfg.output_dir = tmp.dir;
    cfg.preset = "standard";
    cfg.chunks = 4;
    REQUIRE(world::generate_bench_world(cfg).ok());

    world::WorldSessionOptions opts{};
    opts.safe_copy_mode = true;
    auto ws_res = world::WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const world::BlockPos p{2, 64, 2};
    const auto orig = ws.get_block(p).value();
    const auto dirt = ws.block_interner().intern_simple("minecraft:dirt");
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");

    world::EditLayerStack stack;
    const auto l1 = stack.create_layer("L1");
    stack.set_active_layer(l1);
    REQUIRE(ws.set_block(p, dirt).ok());
    stack.record_active_edit(p, orig, dirt);

    const auto l2 = stack.create_layer("L2");
    stack.set_active_layer(l2);
    REQUIRE(ws.set_block(p, gold).ok());
    stack.record_active_edit(p, dirt, gold);

    // Swap L1 and L2, then hide both -> world MUST restore `orig` (not intermediate `dirt`!)
    REQUIRE(stack.move_layer(ws, l1, +1).ok());
    REQUIRE(stack.set_layer_visible(ws, l1, false).ok());
    REQUIRE(stack.set_layer_visible(ws, l2, false).ok());
    CHECK(ws.get_block(p).value() == orig);

    // Unhide L2, delete L1, then hide L2 -> world MUST STILL restore `orig`!
    REQUIRE(stack.set_layer_visible(ws, l2, true).ok());
    REQUIRE(stack.delete_layer(ws, l1).ok());
    REQUIRE(stack.set_layer_visible(ws, l2, false).ok());
    CHECK(ws.get_block(p).value() == orig);
}

TEST_CASE("EGM P1 #43, #44, #45: ZipArchive concurrent reads, NBT zero-limits & compound accounting, LZ4 truncation",
          "[egm][p1][io][nbt]") {
    // 1. ZipArchive concurrent const reads across threads (mutex-protected FILE*/mz_zip_archive)
    ScopedTempDirP1 tmp("zip");
    const std::string payload(4096, 'A');
    std::vector<std::uint8_t> pbytes(payload.begin(), payload.end());
    auto zip_bytes = io::create_zip_in_memory({{"a.txt", pbytes}, {"b.txt", pbytes}});
    REQUIRE(zip_bytes.ok());
    const auto zpath = tmp.dir / "t.zip";
    REQUIRE(io::write_file_atomic_durable(zpath, zip_bytes.value()).ok());

    auto za = io::ZipArchive::open_file(zpath);
    REQUIRE(za.ok());
    std::vector<std::thread> readers;
    std::atomic<int> ok_reads{0};
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&]() {
            for (int k = 0; k < 25; ++k) {
                auto r = za.value().read_entry_string((k & 1) ? "a.txt" : "b.txt");
                if (r.ok() && r.value().size() == 4096) {
                    ok_reads.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& th : readers) th.join();
    REQUIRE(ok_reads.load() == 100);

    // 2. NBT ParseOptions with max_total_tags = 0 / max_total_alloc_bytes = 0 (unlimited) MUST accept TAG_List
    {
        nbt::NbtCompound root;
        nbt::NbtList lst;
        lst.element_type = nbt::TagType::Int;
        lst.items = {nbt::NbtTag(std::int32_t{1}), nbt::NbtTag(std::int32_t{2})};
        root.set("nums", nbt::NbtTag(std::move(lst)));
        auto wire = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
        REQUIRE(wire.ok());

        nbt::ParseOptions unlim{};
        unlim.max_total_tags = 0;
        unlim.max_total_alloc_bytes = 0;
        auto parsed = nbt::parse_nbt_raw(wire.value(), unlim);
        REQUIRE(parsed.ok());

        // Tight alloc budget MUST catch compound key overhead
        nbt::ParseOptions tight{};
        tight.max_total_alloc_bytes = 16;
        auto rejected = nbt::parse_nbt_raw(wire.value(), tight);
        REQUIRE_FALSE(rejected.ok());
    }

    // 3. lz4_java_decompress MUST reject a truncated stream missing the end-of-stream terminator block
    {
        const std::vector<std::uint8_t> src = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'};
        auto comp = io::lz4_java_compress(src);
        REQUIRE(comp.ok());
        REQUIRE(comp.value().size() > 21);
        // Strip the trailing 21-byte LZ4Block terminator header
        std::span<const std::uint8_t> truncated(comp.value().data(), comp.value().size() - 21);
        auto dec = io::lz4_java_decompress(truncated);
        REQUIRE_FALSE(dec.ok());
    }
}

TEST_CASE("EGM P1 #46: write_world_border rejects NaN and handles trailing slash world_dir",
          "[egm][p1][world]") {
    ScopedTempDirP1 tmp("border");
    world::BenchWorldOptions cfg{};
    cfg.output_dir = tmp.dir;
    cfg.preset = "standard";
    cfg.chunks = 4;
    REQUIRE(world::generate_bench_world(cfg).ok());

    world::WorldBorderInfo bad{};
    bad.center_x = std::numeric_limits<double>::quiet_NaN();
    bad.size = 100.0;
    REQUIRE_FALSE(world::write_world_border(tmp.dir, bad).ok());

    // Trailing slash on world_dir must normalize cleanly
    const std::filesystem::path with_slash = tmp.dir / "";
    world::WorldBorderInfo good{};
    good.center_x = 12.0;
    good.center_z = -34.0;
    good.size = 500.0;
    REQUIRE(world::write_world_border(with_slash, good).ok());
    const auto read_back = world::read_world_border(with_slash);
    CHECK(read_back.center_x == 12.0);
    CHECK(read_back.center_z == -34.0);
    CHECK(read_back.size == 500.0);
}

TEST_CASE("EGM P1 #48, #52, #55: PNG decompression bomb guard, per-mod VFS isolation & multi-root adapter merge",
          "[egm][p1][assets]") {
    // 1. Minimal synthetic PNG header claiming 65536x65536 (would OOM 16 GiB if decoded blindly!)
    const std::vector<std::uint8_t> bomb_png = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, // PNG sig
        0x00, 0x00, 0x00, 0x0D,                         // IHDR length = 13
        'I', 'H', 'D', 'R',
        0x00, 0x01, 0x00, 0x00,                         // width = 65536
        0x00, 0x01, 0x00, 0x00,                         // height = 65536
        0x08, 0x06, 0x00, 0x00, 0x00,                   // 8-bit RGBA
        0x00, 0x00, 0x00, 0x00                          // dummy CRC
    };
    auto png_res = assets::decode_png_texture("test:bomb", bomb_png);
    REQUIRE_FALSE(png_res.ok());

    // 2. Per-mod failure isolation in apply_profile_to_vfs()
    ScopedTempDirP1 tmp("vfs_iso");
    const auto good_dir = tmp.dir / "good_mod";
    std::filesystem::create_directories(good_dir / "assets" / "good" / "models" / "block");
    const std::string dummy = "{}";
    REQUIRE(io::write_file_atomic_durable(
                good_dir / "assets" / "good" / "models" / "block" / "ok.json",
                std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(dummy.data()), dummy.size()))
                .ok());

    assets::AssetProfile prof{};
    prof.mods.push_back({"broken", "Broken", assets::SourceLayer::Mod, tmp.dir / "missing.jar", true, 0});
    prof.mods.push_back({"good", "Good", assets::SourceLayer::Mod, good_dir, true, 1});
    assets::AssetVfs vfs;
    auto mounted = assets::apply_profile_to_vfs(prof, vfs);
    REQUIRE(mounted.ok());
    REQUIRE(mounted.value() == 1);
    REQUIRE(vfs.exists("assets/good/models/block/ok.json"));

    // 3. Multi-root mmep_adapter.json merging in layer priority order + schema_version check
    assets::AssetVfs avfs;
    const std::string mod_ad = R"({"schema_version": 1, "hidden_technical_blocks": ["mod:tech_a"], "block_tints": {"mod:leaf": "#112233"}})";
    const std::string rp_ad  = R"({"schema_version": 1, "hidden_technical_blocks": ["mod:tech_b"], "block_tints": {"mod:leaf": "#445566"}})";
    auto z1 = io::create_zip_in_memory({{"mmep_adapter.json", {mod_ad.begin(), mod_ad.end()}}});
    auto z2 = io::create_zip_in_memory({{"mmep_adapter.json", {rp_ad.begin(), rp_ad.end()}}});
    REQUIRE(z1.ok());
    REQUIRE(z2.ok());
    REQUIRE(avfs.add_memory_zip_source({"m1", "Mod", assets::SourceLayer::Mod, {}, true, 0}, z1.value()).ok());
    REQUIRE(avfs.add_memory_zip_source({"rp1", "RP", assets::SourceLayer::ResourcePack, {}, true, 0}, z2.value()).ok());

    assets::ModAdapterRegistry reg;
    REQUIRE(reg.load_from_vfs(avfs) >= 4);
    CHECK(reg.is_hidden_technical_block("mod:tech_a"));
    CHECK(reg.is_hidden_technical_block("mod:tech_b"));
    const auto* tint = reg.find_block_tint("mod:leaf");
    REQUIRE(tint != nullptr);
    CHECK(tint->fixed_rgba[0] == 0x44); // ResourcePack overrode Mod!
    REQUIRE_FALSE(reg.load_from_json(R"({"schema_version": 99})", "bad_ver").ok());
}

TEST_CASE("EGM P1 #7, #12, #17, #18: Display Passenger Pos, glTF RFC3986 URI, Nether skipped sections & NaN raycast",
          "[egm][p1][export][render]") {
    // 1. Display Entity Passenger MUST inherit host_parent Pos instead of stale [0,0,0]
    {
        nbt::NbtCompound pass;
        pass.set("id", nbt::NbtTag(std::string("minecraft:block_display")));
        nbt::NbtList ppos;
        ppos.element_type = nbt::TagType::Double;
        ppos.items = {nbt::NbtTag(0.0), nbt::NbtTag(0.0), nbt::NbtTag(0.0)};
        pass.set("Pos", nbt::NbtTag(std::move(ppos)));

        nbt::NbtList passengers;
        passengers.element_type = nbt::TagType::Compound;
        passengers.items.push_back(nbt::NbtTag(std::move(pass)));

        nbt::NbtCompound host;
        host.set("id", nbt::NbtTag(std::string("minecraft:marker")));
        nbt::NbtList hpos;
        hpos.element_type = nbt::TagType::Double;
        hpos.items = {nbt::NbtTag(100.5), nbt::NbtTag(72.0), nbt::NbtTag(-45.25)};
        host.set("Pos", nbt::NbtTag(std::move(hpos)));
        host.set("Passengers", nbt::NbtTag(std::move(passengers)));

        nbt::NbtList ents;
        ents.element_type = nbt::TagType::Compound;
        ents.items.push_back(nbt::NbtTag(std::move(host)));

        const auto parsed = world::parse_entities_nbt_list(ents, 4189);
        bool found_pass = false;
        for (const auto& e : parsed) {
            if (e.id == "minecraft:block_display") {
                found_pass = true;
                CHECK(e.x == 100.5);
                CHECK(e.y == 72.0);
                CHECK(e.z == -45.25);
            }
        }
        REQUIRE(found_pass);
    }

    // 2. glTF 2.0 RFC 3986 escaping on spaces/#/% in image.uri and valid empty non-embedded GLB
    {
        ScopedTempDirP1 tmp("gltf_uri");
        assets::AssetVfs vfs;
        assets::TextureRegistry textures(vfs);
        mesher::MeshResult empty_mesh{};
        exporter::GlbExportOptions gopts{};
        gopts.embed_textures = false;
        const auto out_glb = tmp.dir / "my world #1 %.glb";
        auto res = exporter::export_mesh_to_glb(empty_mesh, textures, out_glb, gopts);
        REQUIRE(res.ok());
        // Read JSON chunk from GLB header (12-byte header + 8-byte chunk header)
        std::ifstream in(out_glb, std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        REQUIRE(bytes.size() > 20);
        std::uint32_t jlen = 0;
        std::memcpy(&jlen, bytes.data() + 12, 4);
        REQUIRE(20 + jlen <= bytes.size());
        const std::string jstr(reinterpret_cast<const char*>(bytes.data() + 20), jlen);
        const auto j = nlohmann::json::parse(jstr);
        REQUIRE(j.contains("images"));
        const std::string uri = j["images"][0]["uri"].get<std::string>();
        CHECK(uri.find(' ') == std::string::npos);
        CHECK(uri.find('#') == std::string::npos);
        CHECK(uri.find("%20") != std::string::npos);
        CHECK(uri.find("%23") != std::string::npos);
        CHECK(uri.find("%25") != std::string::npos);
        // Must NOT emit invalid empty buffer with byteLength == 0
        if (j.contains("buffers")) {
            for (const auto& b : j["buffers"]) {
                CHECK(b["byteLength"].get<std::size_t>() > 0);
            }
        }
    }

    // 3. Raycast NaN safety (#18)
    {
        render::Ray64 bad_ray{};
        bad_ray.origin = glm::dvec3(std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0);
        bad_ray.direction = glm::dvec3(0.0, -1.0, 0.0);
        auto hit = render::raycast_voxels_dda(
            bad_ray, {0, 0, 0}, {16, 16, 16},
            [](world::BlockPos) -> std::optional<world::RuntimeStateId> { return 1; });
        REQUIRE_FALSE(hit.has_value());
    }
}
