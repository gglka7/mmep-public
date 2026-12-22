// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/structure_importer.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/legacy_flattening.hpp"
#include "mmep/world/palette_codec.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

mmep::nbt::NbtCompound make_xyz(std::int32_t x, std::int32_t y, std::int32_t z) {
    mmep::nbt::NbtCompound c;
    c.set("x", mmep::nbt::NbtTag(x));
    c.set("y", mmep::nbt::NbtTag(y));
    c.set("z", mmep::nbt::NbtTag(z));
    return c;
}

mmep::nbt::NbtCompound make_pal_state(std::string name, std::vector<std::pair<std::string, std::string>> props = {}) {
    mmep::nbt::NbtCompound c;
    c.set("Name", mmep::nbt::NbtTag(std::move(name)));
    if (!props.empty()) {
        mmep::nbt::NbtCompound p;
        for (auto& [k, v] : props) {
            p.set(std::move(k), mmep::nbt::NbtTag(std::move(v)));
        }
        c.set("Properties", mmep::nbt::NbtTag(std::move(p)));
    }
    return c;
}

void set_nibble(mmep::nbt::ByteArray& arr, std::size_t idx, std::uint8_t val) {
    auto& b = reinterpret_cast<std::uint8_t&>(arr[idx >> 1U]);
    if (idx & 1U) {
        b = static_cast<std::uint8_t>((b & 0x0FU) | ((val & 0x0FU) << 4U));
    } else {
        b = static_cast<std::uint8_t>((b & 0xF0U) | (val & 0x0FU));
    }
}

} // namespace

TEST_CASE("Spanning bit-packing handles 2-bit Litematica and 5-bit/9-bit cross-long boundaries", "[world][codec]") {
    using namespace mmep::world;

    for (const std::pair<std::size_t, int>& cfg : std::vector<std::pair<std::size_t, int>>{
             {3, 2}, {17, 4}, {25, 4}, {100, 4}, {300, 4}}) {
        const std::size_t pal_size = cfg.first;
        const int min_bits = cfg.second;
        const std::size_t count = 4096;

        std::vector<std::uint16_t> orig(count);
        for (std::size_t i = 0; i < count; ++i) {
            orig[i] = static_cast<std::uint16_t>((i * 37U + 13U) % pal_size);
        }

        auto packed = pack_palette_indices_spanning(orig, pal_size, min_bits);
        REQUIRE(packed.ok());
        const int bits = compute_palette_bits(pal_size, min_bits);
        REQUIRE(packed.value().size() == compute_spanning_long_count(count, bits));

        auto unpacked = unpack_palette_indices_spanning(packed.value(), count, pal_size, min_bits);
        REQUIRE(unpacked.ok());
        REQUIRE(unpacked.value() == orig);
    }

    // Truncated array and out-of-range index must fail gracefully
    std::vector<std::int64_t> short_arr(2, 0);
    REQUIRE_FALSE(unpack_palette_indices_spanning(short_arr, 4096, 20, 4).ok());

    std::vector<std::uint16_t> bad_idx = {0, 5};
    REQUIRE_FALSE(pack_palette_indices_spanning(bad_idx, 4, 2).ok());
}

TEST_CASE("Legacy 1.13-1.15.2 (spanning longs + 2D biomes) and 1.16-1.17.1 (padded + 3D biomes) round-trip cleanly", "[world][legacy]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    // 1. Minecraft 1.14.4 (DataVersion 1976): Level wrapper, 5-bit spanning BlockStates (320 longs), IntArray(256) biomes
    {
        NbtList pal;
        pal.element_type = TagType::Compound;
        pal.items.push_back(NbtTag(make_pal_state("minecraft:air")));
        for (int i = 0; i < 16; ++i) {
            pal.items.push_back(NbtTag(make_pal_state("minecraft:redstone_wire", {{"power", std::to_string(i)}})));
        }
        pal.items.push_back(NbtTag(make_pal_state("minecraft:stone")));
        // 18 entries -> 5 bits -> spanning = 4096*5/64 = 320 longs (padded would be 342)
        std::vector<std::uint16_t> indices(4096, 0);
        indices[0] = 17;                         // (0,0,0) = stone
        indices[3 * 256 + 4 * 16 + 5] = 1 + 15;  // (5,3,4) = redstone_wire[power=15]
        auto spanning_longs = pack_palette_indices_spanning(indices, pal.items.size(), 4);
        REQUIRE(spanning_longs.ok());
        REQUIRE(spanning_longs.value().size() == 320);

        NbtCompound sec;
        sec.set("Y", NbtTag(static_cast<std::int8_t>(4))); // Y = 64..79
        sec.set("Palette", NbtTag(std::move(pal)));
        sec.set("BlockStates", NbtTag(std::move(spanning_longs.value())));
        sec.set("SkyLight", NbtTag(ByteArray(2048, 15)));

        NbtList secs;
        secs.element_type = TagType::Compound;
        secs.items.push_back(NbtTag(std::move(sec)));

        NbtCompound level;
        level.set("xPos", NbtTag(static_cast<std::int32_t>(2)));
        level.set("zPos", NbtTag(static_cast<std::int32_t>(-3)));
        level.set("Status", NbtTag(std::string("full")));
        level.set("Sections", NbtTag(std::move(secs)));
        level.set("Biomes", NbtTag(IntArray(256, 4))); // 4 = minecraft:forest
        level.set("TileEntities", NbtTag(NbtList{TagType::End, {}}));

        NbtCompound root;
        root.set("DataVersion", NbtTag(static_cast<std::int32_t>(1976)));
        root.set("Level", NbtTag(std::move(level)));

        BlockStateInterner bi;
        BiomeInterner bmi;
        auto dec = decode_chunk_nbt(NamedTag{"", NbtTag(std::move(root))}, bi, bmi);
        REQUIRE(dec.ok());
        auto chunk = std::move(dec.value());
        REQUIRE(chunk.storage_format == ChunkStorageFormat::Anvil113To115);
        REQUIRE(chunk.pos == ChunkPos{2, -3});
        REQUIRE_FALSE(chunk.legacy_biomes_3d);
        REQUIRE(bi.get(chunk.get_block(0, 64, 0)).id == "minecraft:stone");
        REQUIRE(bi.get(chunk.get_block(5, 67, 4)).id == "minecraft:redstone_wire");
        REQUIRE(bi.get(chunk.get_block(5, 67, 4)).properties.at("power") == "15");
        REQUIRE(bmi.get(chunk.get_biome(0, 64, 0)) == "minecraft:forest");

        // Edit and re-encode -> verify Level wrapper, spanning BlockStates, IntArray(256), light stripped
        chunk.set_block(1, 64, 1, bi.intern_simple("minecraft:diamond_block"));
        auto enc = encode_chunk_nbt(chunk, bi, bmi);
        REQUIRE(enc.ok());
        const auto* enc_root = enc.value().tag.as_compound();
        REQUIRE(enc_root != nullptr);
        REQUIRE(enc_root->get_int("DataVersion") == 1976);
        const auto* enc_lvl = enc_root->get_compound("Level");
        REQUIRE(enc_lvl != nullptr);
        REQUIRE(enc_lvl->get_byte("isLightOn") == 0);
        const auto* enc_bm = enc_lvl->get("Biomes")->as_int_array();
        REQUIRE(enc_bm != nullptr);
        REQUIRE(enc_bm->size() == 256);
        REQUIRE((*enc_bm)[0] == 4);
        const auto* enc_sec = enc_lvl->get_list("Sections")->items[0].as_compound();
        REQUIRE(enc_sec->get("SkyLight") == nullptr);
        REQUIRE(enc_sec->get("BlockStates")->as_long_array()->size() == 320); // still spanning!

        // Re-decode round-trip
        auto dec2 = decode_chunk_nbt(enc.value(), bi, bmi);
        REQUIRE(dec2.ok());
        REQUIRE(bi.get(dec2.value().get_block(1, 64, 1)).id == "minecraft:diamond_block");
        REQUIRE(bi.get(dec2.value().get_block(5, 67, 4)).properties.at("power") == "15");
    }

    // 2. Minecraft 1.16.5 (DataVersion 2586): Level wrapper, padded longs, IntArray(1024) 3D biomes + geometry-only book-ban filter
    {
        NbtList pal;
        pal.element_type = TagType::Compound;
        pal.items.push_back(NbtTag(make_pal_state("minecraft:air")));
        pal.items.push_back(NbtTag(make_pal_state("minecraft:crimson_nylium")));
        std::vector<std::uint16_t> idx(4096, 0);
        idx[0] = 1;
        auto padded = pack_palette_indices(idx, 2, 4);
        REQUIRE(padded.ok());

        NbtCompound sec0;
        sec0.set("Y", NbtTag(static_cast<std::int8_t>(0)));
        sec0.set("Palette", NbtTag(pal));
        sec0.set("BlockStates", NbtTag(padded.value()));

        NbtCompound sec4;
        sec4.set("Y", NbtTag(static_cast<std::int8_t>(4)));
        sec4.set("Palette", NbtTag(std::move(pal)));
        sec4.set("BlockStates", NbtTag(std::move(padded.value())));

        NbtList secs;
        secs.element_type = TagType::Compound;
        secs.items.push_back(NbtTag(std::move(sec0)));
        secs.items.push_back(NbtTag(std::move(sec4)));

        IntArray b1024(1024, 171); // 171 = crimson_forest
        for (int by = 16; by < 32; ++by) {
            for (int i = 0; i < 16; ++i) b1024[static_cast<std::size_t>(by * 16 + i)] = 173; // 173 = basalt_deltas at Y=64..127
        }

        // Attach a heavy TileEntities entry to verify chunk_geometry_only skips inside Level
        NbtCompound fake_be;
        fake_be.set("id", NbtTag(std::string("minecraft:chest")));
        fake_be.set("x", NbtTag(0));
        fake_be.set("y", NbtTag(0));
        fake_be.set("z", NbtTag(0));
        fake_be.set("payload", NbtTag(std::string(2048, 'X')));
        NbtList tes;
        tes.element_type = TagType::Compound;
        tes.items.push_back(NbtTag(std::move(fake_be)));

        NbtCompound level;
        level.set("xPos", NbtTag(0));
        level.set("zPos", NbtTag(0));
        level.set("Status", NbtTag(std::string("full")));
        level.set("Sections", NbtTag(std::move(secs)));
        level.set("Biomes", NbtTag(std::move(b1024)));
        level.set("TileEntities", NbtTag(std::move(tes)));

        NbtCompound root;
        root.set("DataVersion", NbtTag(static_cast<std::int32_t>(2586)));
        root.set("Level", NbtTag(std::move(level)));

        auto raw = serialize_nbt(NamedTag{"", NbtTag(root)});
        REQUIRE(raw.ok());

        // Geometry-only parse must skip TileEntities inside Level!
        ParseOptions geom_opts;
        geom_opts.chunk_geometry_only = true;
        auto geom_parsed = parse_nbt_raw(raw.value(), geom_opts);
        REQUIRE(geom_parsed.ok());
        const auto* g_lvl = geom_parsed.value().tag.as_compound()->get_compound("Level");
        REQUIRE(g_lvl != nullptr);
        REQUIRE(g_lvl->get("TileEntities") == nullptr);

        BlockStateInterner bi;
        BiomeInterner bmi;
        auto dec = decode_chunk_nbt(NamedTag{"", NbtTag(std::move(root))}, bi, bmi);
        REQUIRE(dec.ok());
        REQUIRE(dec.value().storage_format == ChunkStorageFormat::Anvil116To117);
        REQUIRE(dec.value().legacy_biomes_3d);
        REQUIRE(bi.get(dec.value().get_block(0, 0, 0)).id == "minecraft:crimson_nylium");
        REQUIRE(bmi.get(dec.value().get_biome(0, 0, 0)) == "minecraft:crimson_forest");
        REQUIRE(bmi.get(dec.value().get_biome(0, 64, 0)) == "minecraft:basalt_deltas");
        REQUIRE(dec.value().block_entities.size() == 1);
    }
}

TEST_CASE("Legacy pre-flattening 1.2-1.12.2 (Blocks/Add/Data nibbles + ByteArray biomes) decodes and round-trips", "[world][legacy]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    ByteArray blocks(4096, 0);
    ByteArray data(2048, 0);
    ByteArray add(2048, 0);

    auto put = [&](int lx, int ly, int lz, std::uint16_t id, std::uint8_t meta) {
        const std::size_t i = static_cast<std::size_t>(ly * 256 + lz * 16 + lx);
        blocks[i] = static_cast<std::int8_t>(id & 0xFFU);
        if (id >= 256U) set_nibble(add, i, static_cast<std::uint8_t>((id >> 8U) & 0x0FU));
        if (meta != 0U) set_nibble(data, i, meta);
    };

    put(0, 0, 0, 1, 3);    // diorite
    put(1, 0, 0, 17, 5);   // spruce_log[axis=x]
    put(2, 0, 0, 35, 14);  // red_wool
    put(3, 0, 0, 53, 6);   // oak_stairs[facing=south,half=top]
    put(4, 0, 0, 55, 12);  // redstone_wire[power=12]
    put(5, 0, 0, 159, 11); // blue_terracotta
    put(6, 0, 0, 512, 7);  // modded 1.12.2 block via Add nibble -> legacy:block_512[meta=7]

    NbtCompound sec;
    sec.set("Y", NbtTag(static_cast<std::int8_t>(4))); // Y = 64..79
    sec.set("Blocks", NbtTag(std::move(blocks)));
    sec.set("Data", NbtTag(std::move(data)));
    sec.set("Add", NbtTag(std::move(add)));

    NbtList secs;
    secs.element_type = TagType::Compound;
    secs.items.push_back(NbtTag(std::move(sec)));

    NbtCompound level;
    level.set("xPos", NbtTag(0));
    level.set("zPos", NbtTag(0));
    level.set("TerrainPopulated", NbtTag(static_cast<std::int8_t>(1)));
    level.set("Sections", NbtTag(std::move(secs)));
    level.set("Biomes", NbtTag(ByteArray(256, 2))); // 2 = minecraft:desert
    level.set("TileEntities", NbtTag(NbtList{TagType::End, {}}));

    // Omit DataVersion entirely (like Minecraft 1.7.10 / 1.8.9!)
    NbtCompound root;
    root.set("Level", NbtTag(std::move(level)));

    BlockStateInterner bi;
    BiomeInterner bmi;
    auto dec = decode_chunk_nbt(NamedTag{"", NbtTag(std::move(root))}, bi, bmi);
    REQUIRE(dec.ok());
    auto chunk = std::move(dec.value());
    REQUIRE(chunk.storage_format == ChunkStorageFormat::AnvilPreFlattening);
    REQUIRE_FALSE(chunk.has_data_version);
    REQUIRE(bi.get(chunk.get_block(0, 64, 0)).id == "minecraft:diorite");
    REQUIRE(bi.get(chunk.get_block(1, 64, 0)).id == "minecraft:spruce_log");
    REQUIRE(bi.get(chunk.get_block(1, 64, 0)).properties.at("axis") == "x");
    REQUIRE(bi.get(chunk.get_block(2, 64, 0)).id == "minecraft:red_wool");
    REQUIRE(bi.get(chunk.get_block(3, 64, 0)).id == "minecraft:oak_stairs");
    REQUIRE(bi.get(chunk.get_block(3, 64, 0)).properties.at("facing") == "south");
    REQUIRE(bi.get(chunk.get_block(3, 64, 0)).properties.at("half") == "top");
    REQUIRE(bi.get(chunk.get_block(4, 64, 0)).id == "minecraft:redstone_wire");
    REQUIRE(bi.get(chunk.get_block(4, 64, 0)).properties.at("power") == "12");
    REQUIRE(bi.get(chunk.get_block(5, 64, 0)).id == "minecraft:blue_terracotta");
    REQUIRE(bi.get(chunk.get_block(6, 64, 0)).id == "legacy:block_512");
    REQUIRE(bi.get(chunk.get_block(6, 64, 0)).properties.at("meta") == "7");
    REQUIRE(bmi.get(chunk.get_biome(0, 64, 0)) == "minecraft:desert");

    // Edit & re-encode back to pre-flattening Anvil (also add block in a brand new section Y=9 / world Y=150)
    chunk.set_block(7, 64, 0, bi.intern_simple("minecraft:gold_block"));
    chunk.set_block(2, 150, 3, bi.intern_simple("minecraft:glowstone"));
    auto enc = encode_chunk_nbt(chunk, bi, bmi);
    REQUIRE(enc.ok());
    const auto* eroot = enc.value().tag.as_compound();
    REQUIRE(eroot->get("DataVersion") == nullptr); // preserved absence of DataVersion!
    const auto* elvl = eroot->get_compound("Level");
    REQUIRE(elvl != nullptr);
    REQUIRE(elvl->get_byte("LightPopulated") == 0);
    REQUIRE(elvl->get("Biomes")->as_byte_array()->size() == 256);

    // MC 1.12.2 AnvilChunkLoader strictly requires HeightMap[256] and BlockLight[2048]/SkyLight[2048] on every section!
    const auto* ehm = elvl->get("HeightMap");
    REQUIRE(ehm != nullptr);
    REQUIRE(ehm->as_int_array() != nullptr);
    REQUIRE(ehm->as_int_array()->size() == 256);
    REQUIRE((*ehm->as_int_array())[0] == 65);          // (0,0) highest non-air at Y=64 -> heightmap=65
    REQUIRE((*ehm->as_int_array())[3 * 16 + 2] == 151); // (2,3) highest non-air at Y=150 -> heightmap=151
    const auto* esecs = elvl->get_list("Sections");
    REQUIRE(esecs != nullptr);
    REQUIRE(esecs->items.size() == 2);
    for (const auto& s_item : esecs->items) {
        const auto* sc = s_item.as_compound();
        REQUIRE(sc != nullptr);
        REQUIRE(sc->get("BlockLight") != nullptr);
        REQUIRE(sc->get("BlockLight")->as_byte_array()->size() == 2048);
        REQUIRE(sc->get("SkyLight") != nullptr);
        REQUIRE(sc->get("SkyLight")->as_byte_array()->size() == 2048);
    }

    // Re-decode and verify 100% round-trip including modded ID 512 and new upper section!
    auto dec2 = decode_chunk_nbt(enc.value(), bi, bmi);
    REQUIRE(dec2.ok());
    REQUIRE(bi.get(dec2.value().get_block(0, 64, 0)).id == "minecraft:diorite");
    REQUIRE(bi.get(dec2.value().get_block(3, 64, 0)).properties.at("half") == "top");
    REQUIRE(bi.get(dec2.value().get_block(6, 64, 0)).id == "legacy:block_512");
    REQUIRE(bi.get(dec2.value().get_block(6, 64, 0)).properties.at("meta") == "7");
    REQUIRE(bi.get(dec2.value().get_block(7, 64, 0)).id == "minecraft:gold_block");
    REQUIRE(bi.get(dec2.value().get_block(2, 150, 3)).id == "minecraft:glowstone");

    // Check version labels
    REQUIRE(data_version_to_mc_label(1343) == "1.12.x");
    REQUIRE(data_version_to_mc_label(1976) == "1.14.x");
    REQUIRE(data_version_to_mc_label(2586) == "1.16.x");
}

TEST_CASE("Structure importer decodes multi-region Litematica (.litematic) with negative Size and Vanilla Structure (.nbt)", "[export][structures]") {
    using namespace mmep::exporter;
    using namespace mmep::world;
    using namespace mmep::nbt;

    // 1. Multi-region Litematica (.litematic) where region B has negative Size (-2, 2, -2)
    {
        // Region A: Position=(0,0,0), Size=(2,1,2) -> covers X:[0..1], Y:[0..0], Z:[0..1]
        NbtList pal_a;
        pal_a.element_type = TagType::Compound;
        pal_a.items.push_back(NbtTag(make_pal_state("minecraft:air")));
        pal_a.items.push_back(NbtTag(make_pal_state("minecraft:stone")));
        pal_a.items.push_back(NbtTag(make_pal_state("minecraft:chest", {{"facing", "north"}})));
        std::vector<std::uint16_t> idx_a = {1, 0, 0, 2}; // (0,0,0)=stone, (1,0,1)=chest
        auto bs_a = pack_palette_indices_spanning(idx_a, pal_a.items.size(), 2);
        REQUIRE(bs_a.ok());

        NbtCompound te_a;
        te_a.set("id", NbtTag(std::string("minecraft:chest")));
        te_a.set("x", NbtTag(1));
        te_a.set("y", NbtTag(0));
        te_a.set("z", NbtTag(1));
        te_a.set("CustomName", NbtTag(std::string("LiteChest")));
        NbtList tes_a;
        tes_a.element_type = TagType::Compound;
        tes_a.items.push_back(NbtTag(std::move(te_a)));

        NbtCompound reg_a;
        reg_a.set("Position", NbtTag(make_xyz(0, 0, 0)));
        reg_a.set("Size", NbtTag(make_xyz(2, 1, 2)));
        reg_a.set("BlockStatePalette", NbtTag(std::move(pal_a)));
        reg_a.set("BlockStates", NbtTag(std::move(bs_a.value())));
        reg_a.set("TileEntities", NbtTag(std::move(tes_a)));

        // Region B: Position=(3,0,2), Size=(-2,2,-2) -> real min=(2,0,1), max=(3,1,2) (2x2x2)
        NbtList pal_b;
        pal_b.element_type = TagType::Compound;
        pal_b.items.push_back(NbtTag(make_pal_state("minecraft:air")));
        pal_b.items.push_back(NbtTag(make_pal_state("minecraft:gold_block")));
        std::vector<std::uint16_t> idx_b(8, 0);
        idx_b[(1 * 2 + 1) * 2 + 1] = 1; // local (1,1,1) -> global (3,1,2)
        auto bs_b = pack_palette_indices_spanning(idx_b, pal_b.items.size(), 2);
        REQUIRE(bs_b.ok());

        NbtCompound reg_b;
        reg_b.set("Position", NbtTag(make_xyz(3, 0, 2)));
        reg_b.set("Size", NbtTag(make_xyz(-2, 2, -2)));
        reg_b.set("BlockStatePalette", NbtTag(std::move(pal_b)));
        reg_b.set("BlockStates", NbtTag(std::move(bs_b.value())));

        NbtCompound regions;
        regions.set("Base", NbtTag(std::move(reg_a)));
        regions.set("Wing", NbtTag(std::move(reg_b)));

        NbtCompound meta;
        meta.set("Name", NbtTag(std::string("Test Multi-Region")));
        meta.set("Author", NbtTag(std::string("Tester")));

        NbtCompound root;
        root.set("Version", NbtTag(static_cast<std::int32_t>(6)));
        root.set("MinecraftDataVersion", NbtTag(static_cast<std::int32_t>(3953)));
        root.set("Metadata", NbtTag(std::move(meta)));
        root.set("Regions", NbtTag(std::move(regions)));

        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());

        auto imp = import_any_structure_bytes(gz.value(), "fallback");
        REQUIRE(imp.ok());
        REQUIRE(imp.value().format == StructureFormat::Litematic);
        REQUIRE(imp.value().format_version == 6);
        REQUIRE(imp.value().region_count == 2);
        REQUIRE(imp.value().author == "Tester");

        const auto& clip = imp.value().clipboard;
        REQUIRE(clip.name == "Test Multi-Region");
        REQUIRE(clip.width == 4);  // X: 0..3
        REQUIRE(clip.height == 2); // Y: 0..1
        REQUIRE(clip.length == 3); // Z: 0..2
        REQUIRE(clip.non_air_count() == 3);
        REQUIRE(clip.palette[clip.blocks[clip.index(0, 0, 0)]].id == "minecraft:stone");
        REQUIRE(clip.palette[clip.blocks[clip.index(1, 0, 1)]].id == "minecraft:chest");
        REQUIRE(clip.palette[clip.blocks[clip.index(3, 1, 2)]].id == "minecraft:gold_block");
        REQUIRE(clip.block_entities.size() == 1);
        REQUIRE(clip.block_entities[0].local_pos == BlockPos{1, 0, 1});
        REQUIRE(clip.block_entities[0].id == "minecraft:chest");
    }

    // 2. Vanilla Structure Block (.nbt) with multi-variant "palettes", structure_void, and embedded block entity NBT
    {
        NbtList size_l;
        size_l.element_type = TagType::Int;
        size_l.items = {NbtTag(3), NbtTag(2), NbtTag(3)};

        NbtList pal0;
        pal0.element_type = TagType::Compound;
        pal0.items.push_back(NbtTag(make_pal_state("minecraft:structure_void")));
        pal0.items.push_back(NbtTag(make_pal_state("minecraft:oak_planks")));
        pal0.items.push_back(NbtTag(make_pal_state("minecraft:furnace", {{"facing", "east"}})));

        NbtList palettes;
        palettes.element_type = TagType::List;
        palettes.items.push_back(NbtTag(std::move(pal0)));

        auto make_blk = [](int x, int y, int z, int st, std::optional<NbtCompound> be = std::nullopt) {
            NbtCompound b;
            NbtList pos;
            pos.element_type = TagType::Int;
            pos.items = {NbtTag(x), NbtTag(y), NbtTag(z)};
            b.set("pos", NbtTag(std::move(pos)));
            b.set("state", NbtTag(st));
            if (be.has_value()) {
                b.set("nbt", NbtTag(std::move(*be)));
            }
            return b;
        };

        NbtCompound furn_nbt;
        furn_nbt.set("id", NbtTag(std::string("minecraft:furnace")));
        furn_nbt.set("BurnTime", NbtTag(static_cast<std::int16_t>(200)));

        NbtList blocks_l;
        blocks_l.element_type = TagType::Compound;
        blocks_l.items.push_back(NbtTag(make_blk(0, 0, 0, 0))); // structure_void -> air (skipped)
        blocks_l.items.push_back(NbtTag(make_blk(1, 0, 1, 1))); // oak_planks
        blocks_l.items.push_back(NbtTag(make_blk(2, 1, 2, 2, std::move(furn_nbt)))); // furnace + BE

        NbtCompound root;
        root.set("DataVersion", NbtTag(static_cast<std::int32_t>(4189)));
        root.set("author", NbtTag(std::string("Builder")));
        root.set("size", NbtTag(std::move(size_l)));
        root.set("palettes", NbtTag(std::move(palettes)));
        root.set("blocks", NbtTag(std::move(blocks_l)));

        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());

        auto imp = import_any_structure_bytes(gz.value(), "VillageHouse");
        REQUIRE(imp.ok());
        REQUIRE(imp.value().format == StructureFormat::VanillaNbt);
        REQUIRE(imp.value().author == "Builder");
        const auto& clip = imp.value().clipboard;
        REQUIRE(clip.name == "VillageHouse");
        REQUIRE(clip.width == 3);
        REQUIRE(clip.height == 2);
        REQUIRE(clip.length == 3);
        REQUIRE(clip.non_air_count() == 2); // structure_void mapped to air
        REQUIRE(clip.blocks[clip.index(0, 0, 0)] == 0U);
        REQUIRE(clip.palette[clip.blocks[clip.index(1, 0, 1)]].id == "minecraft:oak_planks");
        REQUIRE(clip.palette[clip.blocks[clip.index(2, 1, 2)]].id == "minecraft:furnace");
        REQUIRE(clip.block_entities.size() == 1);
        REQUIRE(clip.block_entities[0].id == "minecraft:furnace");
        REQUIRE(clip.block_entities[0].local_pos == BlockPos{2, 1, 2});
        REQUIRE(clip.block_entities[0].data.get_short("BurnTime") == 200);
    }
}
