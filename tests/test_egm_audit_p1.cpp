// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/obj_loader.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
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
#include <clocale>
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

// ============================================================================
// EGM Audit Pass #2 P1 Regression Tests
// ============================================================================

TEST_CASE("EGM Pass2 P1-01: Legacy Level.Biomes lossless round-trip (1.12.2 ByteArray & 1.16 IntArray)",
          "[egm][p1][pass2][world]") {
    world::BlockStateInterner blocks;
    world::BiomeInterner biomes;

    // 1. Pre-flattening 1.12.2 chunk (DataVersion 1343) with ByteArray(256) Biomes
    {
        nbt::NbtCompound root_c;
        root_c.set("DataVersion", nbt::NbtTag(std::int32_t{1343}));
        nbt::NbtCompound level;
        level.set("xPos", nbt::NbtTag(std::int32_t{0}));
        level.set("zPos", nbt::NbtTag(std::int32_t{0}));

        std::vector<std::int8_t> raw_biomes(256, std::int8_t{2}); // desert
        raw_biomes[0] = std::int8_t{21};                           // jungle
        raw_biomes[255] = static_cast<std::int8_t>(129);           // sunflower_plains
        level.set("Biomes", nbt::NbtTag(raw_biomes));

        nbt::NbtCompound sec;
        sec.set("Y", nbt::NbtTag(std::int8_t{0}));
        std::vector<std::int8_t> sec_blocks(4096, std::int8_t{1}); // stone
        std::vector<std::int8_t> sec_data(2048, std::int8_t{0});
        sec.set("Blocks", nbt::NbtTag(std::move(sec_blocks)));
        sec.set("Data", nbt::NbtTag(std::move(sec_data)));

        nbt::NbtList sections;
        sections.element_type = nbt::TagType::Compound;
        sections.items.push_back(nbt::NbtTag(std::move(sec)));
        level.set("Sections", nbt::NbtTag(std::move(sections)));
        root_c.set("Level", nbt::NbtTag(std::move(level)));

        nbt::NamedTag named{"", nbt::NbtTag(std::move(root_c))};
        auto dec = world::decode_chunk_nbt(named, blocks, biomes);
        REQUIRE(dec.ok());
        auto chunk = std::move(dec.value());
        CHECK(chunk.storage_format == world::ChunkStorageFormat::AnvilPreFlattening);
        CHECK_FALSE(chunk.biomes_modified);

        // Mutate a block only (biomes untouched) -> Biomes MUST survive losslessly!
        const auto dirt_id = blocks.intern(world::BlockState{"minecraft:dirt", {}, {}});
        chunk.set_block(1, 1, 1, dirt_id);
        CHECK_FALSE(chunk.biomes_modified);

        auto enc = world::encode_chunk_nbt(chunk, blocks, biomes);
        REQUIRE(enc.ok());
        const auto* enc_level = enc.value().tag.as_compound()->get_compound("Level");
        REQUIRE(enc_level != nullptr);
        const auto* enc_biomes = enc_level->get("Biomes");
        REQUIRE(enc_biomes != nullptr);
        REQUIRE(enc_biomes->as_byte_array() != nullptr);
        const auto& ba = *enc_biomes->as_byte_array();
        REQUIRE(ba.size() == 256);
        CHECK(ba[0] == std::int8_t{21});
        CHECK(ba[10] == std::int8_t{2});
        CHECK(ba[255] == static_cast<std::int8_t>(129));
    }

    // 2. 1.16.5 chunk (DataVersion 2586) with IntArray(1024) 3D Biomes
    {
        nbt::NbtCompound root_c;
        root_c.set("DataVersion", nbt::NbtTag(std::int32_t{2586}));
        nbt::NbtCompound level;
        level.set("xPos", nbt::NbtTag(std::int32_t{1}));
        level.set("zPos", nbt::NbtTag(std::int32_t{2}));
        level.set("Status", nbt::NbtTag(std::string("full")));

        std::vector<std::int32_t> raw_biomes(1024, 3); // mountains
        raw_biomes[0] = 168;                           // bamboo_jungle
        raw_biomes[1023] = 21;                         // jungle
        level.set("Biomes", nbt::NbtTag(raw_biomes));

        nbt::NbtList sections;
        sections.element_type = nbt::TagType::Compound;
        level.set("Sections", nbt::NbtTag(std::move(sections)));
        root_c.set("Level", nbt::NbtTag(std::move(level)));

        nbt::NamedTag named{"", nbt::NbtTag(std::move(root_c))};
        auto dec = world::decode_chunk_nbt(named, blocks, biomes);
        REQUIRE(dec.ok());
        auto chunk = std::move(dec.value());
        CHECK(chunk.storage_format == world::ChunkStorageFormat::Anvil116To117);
        CHECK(chunk.legacy_biomes_3d);

        // Mutate block only -> 3D IntArray Biomes MUST be preserved byte-for-byte
        chunk.set_block(0, 64, 0, blocks.intern(world::BlockState{"minecraft:stone", {}, {}}));
        auto enc = world::encode_chunk_nbt(chunk, blocks, biomes);
        REQUIRE(enc.ok());
        const auto* enc_level = enc.value().tag.as_compound()->get_compound("Level");
        REQUIRE(enc_level != nullptr);
        const auto* enc_biomes = enc_level->get("Biomes");
        REQUIRE(enc_biomes != nullptr);
        REQUIRE(enc_biomes->as_int_array() != nullptr);
        const auto& ia = *enc_biomes->as_int_array();
        REQUIRE(ia.size() == 1024);
        CHECK(ia[0] == 168);
        CHECK(ia[500] == 3);
        CHECK(ia[1023] == 21);

        // Explicit biome edit marks biomes_modified and writes the edited biome
        const auto desert_id = biomes.intern("minecraft:desert");
        chunk.set_biome(0, 0, 0, desert_id);
        CHECK(chunk.biomes_modified);
        auto enc2 = world::encode_chunk_nbt(chunk, blocks, biomes);
        REQUIRE(enc2.ok());
        const auto* enc2_biomes = enc2.value().tag.as_compound()->get_compound("Level")->get("Biomes");
        REQUIRE(enc2_biomes != nullptr);
        REQUIRE(enc2_biomes->as_int_array() != nullptr);
        CHECK((*enc2_biomes->as_int_array())[0] == 2); // desert numeric ID
    }
}

TEST_CASE("EGM Pass2 P1-13, P1-17, P1-21: WebP RGBA decode, locale-safe OBJ floats, and ModAdapter overrides",
          "[egm][p1][pass2][assets]") {
    // 1. P1-13: Native WebP lossless RGBA decode via decode_png_texture
    {
        // Valid 2x2 lossless VP8L WebP with solid RGBA (0x12, 0x34, 0x56, 0x78)
        const std::vector<std::uint8_t> webp_2x2 = {
            82, 73, 70, 70, 30, 0, 0, 0, 87, 69, 66, 80, 86, 80, 56, 76,
            17, 0, 0, 0, 47, 1, 64, 0, 16, 7, 80, 154, 74, 212, 170, 120,
            129, 136, 232, 127, 0, 0
        };
        auto dec = assets::decode_png_texture("modrinth:icon", webp_2x2);
        REQUIRE(dec.ok());
        CHECK(dec.value().frame_width == 2);
        CHECK(dec.value().frame_height == 2);
        REQUIRE(dec.value().rgba_first_frame.size() == 16);
        CHECK(dec.value().rgba_first_frame[0] == 0x12);
        CHECK(dec.value().rgba_first_frame[1] == 0x34);
        CHECK(dec.value().rgba_first_frame[2] == 0x56);
        CHECK(dec.value().rgba_first_frame[3] == 0x78);
        CHECK(dec.value().alpha_class == assets::AlphaClass::Translucent);
    }

    // 2. P1-17: Locale-independent Wavefront OBJ float parsing
    {
        constexpr std::string_view kObj =
            "usemtl mat_test\n"
            "v 1.5 -2.25 0.125\n"
            "v 2.5 -2.25 0.125\n"
            "v 2.5 -1.25 0.125\n"
            "v 1.5 -1.25 0.125\n"
            "vt 0.25 0.75\n"
            "vt 0.5 0.75\n"
            "vt 0.5 1.0\n"
            "vt 0.25 1.0\n"
            "vn 0.0 0.0 1.0\n"
            "f -4/-4/-1 -3/-3/-1 -2/-2/-1 -1/-1/-1\n";

        auto parsed = assets::parse_wavefront_obj(kObj);
        REQUIRE(parsed.ok());
        REQUIRE(parsed.value().size() == 2); // quad -> 2 triangles
        CHECK(std::abs(parsed.value()[0].pos[0][0] - 1.5f) < 1e-5f);
        CHECK(std::abs(parsed.value()[0].pos[0][1] - (-2.25f)) < 1e-5f);
        CHECK(std::abs(parsed.value()[0].pos[0][2] - 0.125f) < 1e-5f);
        CHECK(parsed.value()[0].material == "mat_test");

        // If the host has a comma-decimal locale installed, verify OBJ parsing is immune to LC_NUMERIC!
        const char* prev_loc_ptr = std::setlocale(LC_NUMERIC, nullptr);
        const std::string prev_loc = prev_loc_ptr ? std::string(prev_loc_ptr) : "C";
        const char* comma_locales[] = {"ru_RU.UTF-8", "de_DE.UTF-8", "fr_FR.UTF-8"};
        for (const char* loc : comma_locales) {
            if (std::setlocale(LC_NUMERIC, loc) != nullptr) {
                auto parsed_loc = assets::parse_wavefront_obj(kObj);
                std::setlocale(LC_NUMERIC, prev_loc.c_str());
                REQUIRE(parsed_loc.ok());
                REQUIRE(parsed_loc.value().size() == 2);
                CHECK(std::abs(parsed_loc.value()[0].pos[0][0] - 1.5f) < 1e-5f);
                CHECK(std::abs(parsed_loc.value()[0].pos[0][1] - (-2.25f)) < 1e-5f);
                break;
            }
        }
        std::setlocale(LC_NUMERIC, prev_loc.c_str());
    }

    // 3. P1-21: ModAdapterRegistry per-source layering + "none" tint + unhide via alias
    {
        assets::ModAdapterRegistry reg;
        REQUIRE(reg.load_from_json(R"({
            "schema_version": 1,
            "hidden_technical_blocks": ["mod:hidden_gate"],
            "block_tints": {"mod:custom_leaf": "grass"}
        })", "base_mod").ok());
        CHECK(reg.is_hidden_technical_block("mod:hidden_gate"));
        REQUIRE(reg.find_block_tint("mod:custom_leaf") != nullptr);
        CHECK(reg.find_block_tint("mod:custom_leaf")->kind == assets::AdapterTintKind::Grass);

        // Higher-priority pack overrides tint to "none" and unhides via explicit block_alias
        REQUIRE(reg.load_from_json(R"({
            "schema_version": 1,
            "block_aliases": {"mod:hidden_gate": "minecraft:stone"},
            "block_tints": {"mod:custom_leaf": "none"}
        })", "override_rp").ok());
        CHECK_FALSE(reg.is_hidden_technical_block("mod:hidden_gate"));
        REQUIRE(reg.find_block_tint("mod:custom_leaf") != nullptr);
        CHECK(reg.find_block_tint("mod:custom_leaf")->kind == assets::AdapterTintKind::None);
    }
}

TEST_CASE("EGM Pass2 P1-29, P1-30, P1-34, P1-36: Cutaway caves, FaceMask256 animatable, pre-1.13 chests/redstone, seam entities",
          "[egm][p1][pass2][mesher]") {
    assets::AssetVfs vfs;
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    // 1. P1-29: cull_caves + treat_outside_bounds_as_air preserves all 6 outer cutaway walls
    {
        world::BlockStateInterner binterner;
        world::BiomeInterner bio_interner;
        auto chunk = std::make_shared<world::ChunkData>();
        chunk->pos = {0, 0};
        const auto stone = binterner.intern(world::BlockState{"minecraft:stone", {}, {}});
        // Solid stone everywhere in [0..15, 0..31, 0..15] (completely underground, no sky above cutaway box)
        chunk->fill_local_box(0, 15, 0, 31, 0, 15, stone);

        mesher::ChunkGridSnapshot snap;
        snap.block_interner = &binterner;
        snap.biome_interner = &bio_interner;
        snap.chunks[{0, 0}] = chunk;

        mesher::MeshOptions opts{};
        opts.face_culling = true;
        opts.cull_caves = true;
        opts.treat_outside_bounds_as_air = true;
        opts.emit_missing_cubes = true;

        auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 10, 4}, {8, 14, 8}, opts);
        REQUIRE(mesh.ok());
        // A 5x5x5 cutaway cube has 6 faces * 25 = 150 block faces = 300 triangles!
        CHECK(mesh.value().stats.total_triangles == 300);
    }

    // 2. P1-30: FaceMask256 & fallback emitter must NOT cull separated animatable blocks or hide stone behind them
    {
        world::BlockStateInterner binterner;
        world::BiomeInterner bio_interner;
        auto chunk = std::make_shared<world::ChunkData>();
        chunk->pos = {0, 0};
        const auto stone = binterner.intern(world::BlockState{"minecraft:stone", {}, {}});
        const auto piston = binterner.intern(world::BlockState{
            "minecraft:piston", {{"facing", "north"}, {"extended", "false"}}, {}});
        chunk->set_block(4, 64, 4, piston);
        chunk->set_block(5, 64, 4, stone);

        mesher::ChunkGridSnapshot snap;
        snap.block_interner = &binterner;
        snap.biome_interner = &bio_interner;
        snap.chunks[{0, 0}] = chunk;

        mesher::MeshOptions opts{};
        opts.face_culling = true;
        opts.emit_missing_cubes = true;
        opts.animatable_split.enabled = true;
        opts.animatable_split.pistons = true;

        // 2a. Missing-fallback path
        auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 4}, {5, 64, 4}, opts);
        REQUIRE(mesh.ok());
        REQUIRE(mesh.value().separated_objects.size() == 1);
        std::size_t sep_tris = 0;
        for (const auto& b : mesh.value().separated_objects[0].batches) {
            sep_tris += b.indices.size() / 3;
        }
        CHECK(sep_tris >= 12);
        std::size_t main_tris = 0;
        for (const auto& b : mesh.value().batches) {
            main_tris += b.indices.size() / 3;
        }
        CHECK(main_tris >= 12);

        // 2b. Real JSON block model + FaceMask256 path
        const std::string bs_stone = R"({"variants": {"": {"model": "minecraft:block/test_cube"}}})";
        const std::string bs_piston = R"({"variants": {"": {"model": "minecraft:block/test_cube"}}})";
        const std::string mdl_cube = R"({
            "textures": {"all": "minecraft:block/stone"},
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {
                    "down": {"texture": "#all"},
                    "up": {"texture": "#all"},
                    "north": {"texture": "#all"},
                    "south": {"texture": "#all"},
                    "west": {"texture": "#all"},
                    "east": {"texture": "#all"}
                }
            }]
        })";
        auto z = io::create_zip_in_memory({
            {"assets/minecraft/blockstates/stone.json", {bs_stone.begin(), bs_stone.end()}},
            {"assets/minecraft/blockstates/piston.json", {bs_piston.begin(), bs_piston.end()}},
            {"assets/minecraft/models/block/test_cube.json", {mdl_cube.begin(), mdl_cube.end()}},
        });
        REQUIRE(z.ok());
        assets::AssetVfs mvfs;
        REQUIRE(mvfs.add_memory_zip_source({"v", "Vanilla", assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
        assets::TextureRegistry mtex(mvfs);
        assets::BiomeColorRegistry mbio(mvfs);
        assets::ModelResolver mmod(mvfs);

        auto mesh_json = mesher::mesh_snapshot_box(snap, mmod, mtex, mbio, {4, 64, 4}, {5, 64, 4}, opts);
        REQUIRE(mesh_json.ok());
        REQUIRE(mesh_json.value().separated_objects.size() == 1);
        std::size_t sep_tris_j = 0;
        for (const auto& b : mesh_json.value().separated_objects[0].batches) {
            sep_tris_j += b.indices.size() / 3;
        }
        // Full 6-sided cube = 12 triangles (FaceMask256 must NOT cull faces of separated animatable blocks!)
        CHECK(sep_tris_j == 12);
        std::size_t main_tris_j = 0;
        for (const auto& b : mesh_json.value().batches) {
            main_tris_j += b.indices.size() / 3;
        }
        CHECK(main_tris_j == 12);
    }

    // 3. P1-34: Pre-1.13 chests (no `type` prop) coalesce into a single double chest + redstone_wire synthesizes
    {
        world::BlockStateInterner binterner;
        world::BiomeInterner bio_interner;
        auto chunk = std::make_shared<world::ChunkData>();
        chunk->pos = {0, 0};
        // Pre-1.13 flattened chests lack the `type` property (single/left/right)
        const auto chest = binterner.intern(world::BlockState{
            "minecraft:chest", {{"facing", "north"}}, {}});
        const auto wire = binterner.intern(world::BlockState{
            "minecraft:redstone_wire", {{"power", "7"}}, {}});
        chunk->set_block(4, 64, 4, chest);
        chunk->set_block(5, 64, 4, chest);
        chunk->set_block(4, 64, 8, wire);
        chunk->set_block(5, 64, 8, wire);

        mesher::ChunkGridSnapshot snap;
        snap.block_interner = &binterner;
        snap.biome_interner = &bio_interner;
        snap.chunks[{0, 0}] = chunk;

        mesher::MeshOptions opts{};
        opts.animatable_split.enabled = true;
        opts.animatable_split.chests = true;
        opts.emit_missing_cubes = true;

        auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {3, 64, 3}, {6, 65, 9}, opts);
        REQUIRE(mesh.ok());
        // Adjacent pre-1.13 chests MUST merge into 1 double-chest separated object instead of 2 singles!
        CHECK(mesh.value().separated_objects.size() == 1);
    }

    // 4. P1-36: Strict half-open [x0, x1+1) entity bounds prevent tile-seam duplication
    {
        world::BlockStateInterner binterner;
        world::BiomeInterner bio_interner;
        auto chunk = std::make_shared<world::ChunkData>();
        chunk->pos = {0, 0};

        auto make_stand = [](double x, double y, double z) {
            world::WorldEntity e{};
            e.id = "minecraft:armor_stand";
            e.x = x;
            e.y = y;
            e.z = z;
            return e;
        };
        chunk->entities.push_back(make_stand(7.75, 64.0, 4.5));
        chunk->entities.push_back(make_stand(8.00, 64.0, 4.5)); // exact tile seam!
        chunk->entities.push_back(make_stand(8.25, 64.0, 4.5));

        mesher::ChunkGridSnapshot snap;
        snap.block_interner = &binterner;
        snap.biome_interner = &bio_interner;
        snap.chunks[{0, 0}] = chunk;

        mesher::MeshOptions opts{};
        opts.include_entities = true;

        auto left = mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 60, 0}, {7, 70, 15}, opts);
        auto right = mesher::mesh_snapshot_box(snap, models, textures, biomes, {8, 60, 0}, {15, 70, 15}, opts);
        REQUIRE(left.ok());
        REQUIRE(right.ok());
        CHECK(left.value().stats.entities_emitted == 1);
        CHECK(right.value().stats.entities_emitted == 2);
        CHECK(left.value().stats.entities_emitted + right.value().stats.entities_emitted == 3);
    }
}

TEST_CASE("EGM Pass2 P1-32, P1-38, P1-51: Empty GLB spec validity, OBJ tint/material splitting, Camera NaN guard",
          "[egm][p1][pass2][export][render]") {
    ScopedTempDirP1 tmp("pass2_export");
    assets::AssetVfs vfs;
    assets::TextureRegistry textures(vfs);

    // 1. P1-32: Empty GLB must omit empty meshes/materials/buffers and omit empty BIN chunk
    {
        mesher::MeshResult empty_mesh{};
        exporter::GlbExportOptions gopts{};
        gopts.embed_textures = false;
        const auto out_glb = tmp.dir / "empty_scene.glb";
        auto res = exporter::export_mesh_to_glb(empty_mesh, textures, out_glb, gopts);
        REQUIRE(res.ok());

        std::ifstream in(out_glb, std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        REQUIRE(bytes.size() > 20);
        std::uint32_t total_len = 0;
        std::uint32_t json_len = 0;
        std::memcpy(&total_len, bytes.data() + 8, 4);
        std::memcpy(&json_len, bytes.data() + 12, 4);
        CHECK(total_len == bytes.size());
        CHECK(total_len == 12U + 8U + json_len); // Zero empty BIN chunk!
        const std::string jstr(reinterpret_cast<const char*>(bytes.data() + 20), json_len);
        const auto j = nlohmann::json::parse(jstr);
        CHECK_FALSE(j.contains("meshes"));
        CHECK_FALSE(j.contains("materials"));
        CHECK_FALSE(j.contains("buffers"));
    }

    // 2. P1-38: OBJ material name collision disambiguation + per-face quantized tint splitting
    {
        mesher::MeshResult mesh{};
        mesh.texture_ids = {"mod:my-stone", "mod:my_stone", "mmep:solid_fallback"};

        auto add_quad = [](mesher::MeshBatch& b, float x0, std::array<std::uint8_t, 4> col) {
            const std::uint32_t base = static_cast<std::uint32_t>(b.vertices.size());
            mesher::MeshVertex v0{{x0, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, col, 0};
            mesher::MeshVertex v1{{x0 + 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, col, 0};
            mesher::MeshVertex v2{{x0 + 1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, col, 0};
            mesher::MeshVertex v3{{x0, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, col, 0};
            b.vertices.push_back(v0);
            b.vertices.push_back(v1);
            b.vertices.push_back(v2);
            b.vertices.push_back(v3);
            b.indices.insert(b.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        };

        mesher::MeshBatch b0{};
        b0.texture_index = 0;
        b0.bucket = assets::AlphaClass::Opaque;
        add_quad(b0, 0.0f, {255, 255, 255, 255});

        mesher::MeshBatch b1{};
        b1.texture_index = 1;
        b1.bucket = assets::AlphaClass::Opaque;
        add_quad(b1, 2.0f, {255, 255, 255, 255});

        mesher::MeshBatch b2{};
        b2.texture_index = 2;
        b2.bucket = assets::AlphaClass::Opaque;
        add_quad(b2, 4.0f, {255, 0, 0, 255}); // pure red
        add_quad(b2, 6.0f, {0, 0, 255, 255}); // pure blue

        mesh.batches = {std::move(b0), std::move(b1), std::move(b2)};

        const auto out_obj = tmp.dir / "collision_tint.obj";
        exporter::ObjExportOptions oopts{};
        oopts.export_textures = true;
        auto ores = exporter::export_mesh_to_obj(mesh, textures, out_obj, oopts);
        REQUIRE(ores.ok());
        // 2 colliding textures (disambiguated!) + 2 distinct tint buckets (red & blue) = 4 materials!
        CHECK(ores.value().materials_written == 4);

        const auto mtl_path = tmp.dir / "collision_tint.mtl";
        std::ifstream mtl_in(mtl_path);
        REQUIRE(mtl_in.is_open());
        const std::string mtl_text((std::istreambuf_iterator<char>(mtl_in)), std::istreambuf_iterator<char>());
        // When export_textures=true, distinct quantized tints bake into separate PNGs & distinct material names
        CHECK(mtl_text.find("_tff0000") != std::string::npos);
        CHECK(mtl_text.find("_t0000ff") != std::string::npos);

        // When export_textures=false, distinct quantized tints emit distinct Kd values (never averaged purple!)
        const auto out_obj_notex = tmp.dir / "collision_tint_notex.obj";
        exporter::ObjExportOptions oopts_notex{};
        oopts_notex.export_textures = false;
        auto ores2 = exporter::export_mesh_to_obj(mesh, textures, out_obj_notex, oopts_notex);
        REQUIRE(ores2.ok());
        CHECK(ores2.value().materials_written == 4);
        std::ifstream mtl_in2(tmp.dir / "collision_tint_notex.mtl");
        REQUIRE(mtl_in2.is_open());
        const std::string mtl_text2((std::istreambuf_iterator<char>(mtl_in2)), std::istreambuf_iterator<char>());
        CHECK(mtl_text2.find("Kd 1.0000 0.0000 0.0000") != std::string::npos);
        CHECK(mtl_text2.find("Kd 0.0000 0.0000 1.0000") != std::string::npos);
    }

    // 3. P1-51: Camera::set_position and set_iso_target reject NaN / Inf
    {
        render::Camera cam;
        cam.set_position({10.0, 20.0, 30.0});
        cam.set_iso_target({40.0, 50.0, 60.0});
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        cam.set_position({nan, 0.0, 0.0});
        cam.set_position({0.0, inf, 0.0});
        cam.set_iso_target({0.0, 0.0, -inf});
        cam.set_iso_target({nan, nan, nan});
        CHECK(cam.position().x == 10.0);
        CHECK(cam.position().y == 20.0);
        CHECK(cam.position().z == 30.0);
        CHECK(cam.iso_target().x == 40.0);
        CHECK(cam.iso_target().y == 50.0);
        CHECK(cam.iso_target().z == 60.0);
    }
}
