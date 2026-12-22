// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/chunk_section.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/palette_codec.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/session_lock.hpp"
#include "mmep/world/world_metadata.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct TempDirGuard {
    std::filesystem::path path;

    explicit TempDirGuard(std::string suffix) {
        path = std::filesystem::temp_directory_path() / ("mmep_test_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("Coordinate floor division handles negative coordinates", "[world][coords]") {
    using namespace mmep::world;
    REQUIRE(block_to_chunk(0) == 0);
    REQUIRE(block_to_chunk(15) == 0);
    REQUIRE(block_to_chunk(16) == 1);
    REQUIRE(block_to_chunk(-1) == -1);
    REQUIRE(block_to_chunk(-16) == -1);
    REQUIRE(block_to_chunk(-17) == -2);

    REQUIRE(block_local_in_section(-1) == 15);
    REQUIRE(block_local_in_section(-16) == 0);
    REQUIRE(chunk_to_region(-1) == -1);
    REQUIRE(chunk_to_region(-32) == -1);
    REQUIRE(chunk_to_region(-33) == -2);
    REQUIRE(chunk_local_in_region(-1) == 31);
}

TEST_CASE("Palette codec handles blocks, 4x4x4 and 26.4 16x16x16 biomes", "[world][palette]") {
    using namespace mmep::world;

    SECTION("Single-entry palette omits data") {
        std::vector<std::uint16_t> zeros(4096, 0);
        auto packed = pack_palette_indices(zeros, 1, 4);
        REQUIRE(packed.ok());
        REQUIRE(packed.value().empty());

        auto unpacked = unpack_palette_indices({}, 4096, 1, 4);
        REQUIRE(unpacked.ok());
        REQUIRE(unpacked.value().size() == 4096);
    }

    SECTION("5-bit block palette (17 entries -> 342 longs)") {
        std::vector<std::uint16_t> idx(4096);
        for (std::size_t i = 0; i < 4096; ++i) {
            idx[i] = static_cast<std::uint16_t>(i % 17);
        }
        auto packed = pack_palette_indices(idx, 17, 4);
        REQUIRE(packed.ok());
        REQUIRE(packed.value().size() == 342);

        auto unpacked = unpack_palette_indices(packed.value(), 4096, 17, 4);
        REQUIRE(unpacked.ok());
        REQUIRE(unpacked.value() == idx);
    }

    SECTION("1-bit 16x16x16 per-block biomes (64 longs)") {
        std::vector<std::uint16_t> bidx(4096);
        for (std::size_t i = 0; i < 4096; ++i) {
            bidx[i] = static_cast<std::uint16_t>(i & 1U);
        }
        auto packed = pack_palette_indices(bidx, 2, 1);
        REQUIRE(packed.ok());
        REQUIRE(packed.value().size() == 64);

        auto unpacked = unpack_palette_indices(packed.value(), 4096, 2, 1);
        REQUIRE(unpacked.ok());
        REQUIRE(unpacked.value() == bidx);
    }

    SECTION("Rejects out-of-range decoded index") {
        std::vector<std::int64_t> bad(256, 0);
        bad[0] = 7;
        REQUIRE_FALSE(unpack_palette_indices(bad, 4096, 3, 4).ok());
    }
}

TEST_CASE("ChunkSection COW isolation and uint8->uint16 promotion", "[world][section]") {
    using namespace mmep::world;

    BlockStateInterner interner;
    auto original = std::make_shared<ChunkSection>();
    REQUIRE(original->is_uniform_blocks());
    REQUIRE(original->approximate_memory_bytes() < 512);

    auto cloned = original->clone_mutable();
    for (int i = 0; i < 300; ++i) {
        const auto sid = interner.intern_simple("examplemod:tile_" + std::to_string(i));
        cloned->set_block(i & 15, (i >> 8) & 15, (i >> 4) & 15, sid);
    }

    REQUIRE(original->is_uniform_blocks());
    REQUIRE(original->get_block(0, 0, 0) == kAirStateId);
    REQUIRE(cloned->block_palette().size() == 301);

    for (int i = 0; i < 300; ++i) {
        const auto sid = cloned->get_block(i & 15, (i >> 8) & 15, (i >> 4) & 15);
        REQUIRE(interner.get(sid).id == "examplemod:tile_" + std::to_string(i));
    }
}

TEST_CASE("Chunk decode/encode handles 1.21 and 26.4 schemas losslessly", "[world][chunk]") {
    using namespace mmep::world;

    SECTION("1.21.4 dirty write drops Heightmaps, sets isLightOn=0, preserves BE") {
        BlockStateInterner b_int;
        BiomeInterner bm_int;

        ChunkData orig;
        orig.pos = ChunkPos{-3, 7};
        orig.data_version = 4189;
        orig.palette_schema = PaletteSchema::LegacyNameProperties;
        orig.default_biome_resolution = BiomeResolution::Grid4x4x4;
        orig.passthrough_root.set("Status", mmep::nbt::NbtTag(std::string("minecraft:full")));
        orig.passthrough_root.set("Heightmaps", mmep::nbt::NbtTag(mmep::nbt::NbtCompound{}));
        orig.passthrough_root.set("isLightOn", mmep::nbt::NbtTag(static_cast<std::int8_t>(1)));

        const auto stone = b_int.intern_simple("minecraft:stone");
        BlockState stairs;
        stairs.id = "minecraft:oak_stairs";
        stairs.properties = {{"facing", "north"}, {"half", "bottom"}, {"waterlogged", "true"}};
        const auto stairs_id = b_int.intern(stairs);

        orig.set_block(2, -60, 5, stone);
        orig.set_block(3, 64, 9, stairs_id);
        orig.set_biome(3, 64, 9, bm_int.intern("minecraft:taiga"));

        mmep::nbt::NbtCompound chest_nbt;
        chest_nbt.set("id", mmep::nbt::NbtTag(std::string("examplemod:iron_chest")));
        chest_nbt.set("x", mmep::nbt::NbtTag(static_cast<std::int32_t>(-46)));
        chest_nbt.set("y", mmep::nbt::NbtTag(static_cast<std::int32_t>(64)));
        chest_nbt.set("z", mmep::nbt::NbtTag(static_cast<std::int32_t>(117)));
        chest_nbt.set("CustomTag", mmep::nbt::NbtTag(std::string("preserve_me")));

        auto chest_wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(chest_nbt)});
        REQUIRE(chest_wire.ok());
        orig.block_entities.push_back(
            RawBlockEntity{BlockPos{-46, 64, 117}, "examplemod:iron_chest", chest_wire.value()});

        auto encoded = encode_chunk_nbt(orig, b_int, bm_int);
        REQUIRE(encoded.ok());
        const auto* enc_root = encoded.value().tag.as_compound();
        REQUIRE(enc_root != nullptr);
        REQUIRE_FALSE(enc_root->contains("Heightmaps"));
        REQUIRE(enc_root->get_byte("isLightOn") == static_cast<std::int8_t>(0));

        BlockStateInterner b_int2;
        BiomeInterner bm_int2;
        auto decoded = decode_chunk_nbt(encoded.value(), b_int2, bm_int2);
        REQUIRE(decoded.ok());

        const auto& c2 = decoded.value();
        REQUIRE(b_int2.get(c2.get_block(2, -60, 5)).id == "minecraft:stone");
        REQUIRE(b_int2.get(c2.get_block(3, 64, 9)).properties.at("waterlogged") == "true");
        REQUIRE(bm_int2.get(c2.get_biome(3, 64, 9)) == "minecraft:taiga");
        REQUIRE(c2.block_entities.size() == 1);
        REQUIRE(c2.block_entities[0].id == "examplemod:iron_chest");
    }

    SECTION("26.4 compact string palette and 1x1x1 per-block biomes") {
        mmep::nbt::NbtCompound root;
        root.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(5120)));
        root.set("xPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
        root.set("zPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
        root.set("yPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(-4)));

        mmep::nbt::NbtCompound sec;
        sec.set("Y", mmep::nbt::NbtTag(static_cast<std::int8_t>(0)));

        mmep::nbt::NbtCompound bs;
        mmep::nbt::NbtList bpal;
        bpal.element_type = mmep::nbt::TagType::String;
        bpal.items.push_back(mmep::nbt::NbtTag(std::string("minecraft:deepslate")));
        bs.set("palette", mmep::nbt::NbtTag(std::move(bpal)));
        sec.set("block_states", mmep::nbt::NbtTag(std::move(bs)));

        mmep::nbt::NbtCompound bm;
        mmep::nbt::NbtList bmpal;
        bmpal.element_type = mmep::nbt::TagType::String;
        bmpal.items.push_back(mmep::nbt::NbtTag(std::string("minecraft:plains")));
        bmpal.items.push_back(mmep::nbt::NbtTag(std::string("minecraft:ice_spikes")));
        bm.set("palette", mmep::nbt::NbtTag(std::move(bmpal)));

        std::vector<std::uint16_t> bidx(4096, 0);
        bidx[section_block_index(5, 7, 9)] = 1;
        auto bpacked = pack_palette_indices(bidx, 2, 1);
        REQUIRE(bpacked.ok());
        bm.set("data", mmep::nbt::NbtTag(std::move(bpacked.value())));
        sec.set("biomes", mmep::nbt::NbtTag(std::move(bm)));

        mmep::nbt::NbtList secs;
        secs.element_type = mmep::nbt::TagType::Compound;
        secs.items.push_back(mmep::nbt::NbtTag(std::move(sec)));
        root.set("sections", mmep::nbt::NbtTag(std::move(secs)));

        BlockStateInterner b_int;
        BiomeInterner bm_int;
        auto decoded = decode_chunk_nbt(
            mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, b_int, bm_int);
        REQUIRE(decoded.ok());

        const auto& c = decoded.value();
        REQUIRE(c.palette_schema == PaletteSchema::ModernIdProperties);
        REQUIRE(c.default_biome_resolution == BiomeResolution::PerBlock16x16x16);
        REQUIRE(bm_int.get(c.get_biome(5, 7, 9)) == "minecraft:ice_spikes");
        REQUIRE(bm_int.get(c.get_biome(6, 7, 9)) == "minecraft:plains");
    }
}

TEST_CASE("RegionFile atomic write, LZ4/Zlib, and external .mcc lifecycle", "[world][region]") {
    using namespace mmep::world;
    TempDirGuard tmp("region_lifecycle");

    const RegionPos rpos{-1, 0};
    const auto mca_path = tmp.path / "r.-1.0.mca";
    REQUIRE(parse_region_filename(mca_path) == rpos);

    const std::vector<std::uint8_t> zlib_payload = {'Z', 'L', 'I', 'B', '_', 'O', 'K'};
    const std::vector<std::uint8_t> lz4_payload  = {'L', 'Z', '4', '_', 'O', 'K'};

    std::vector<std::uint8_t> huge_payload(kMaxInlineChunkCompressedBytes + 8192);
    for (std::size_t i = 0; i < huge_payload.size(); ++i) {
        huge_payload[i] = static_cast<std::uint8_t>((i * 31U) & 0xFFU);
    }

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
    updates[{0, 0}]  = RawChunkPayload{kChunkCompZlib, 1000, zlib_payload};
    updates[{5, 12}] = RawChunkPayload{kChunkCompLz4,  2000, lz4_payload};
    updates[{31, 0}] = RawChunkPayload{kChunkCompUncompressed, 3000, huge_payload};

    REQUIRE(write_region_chunks_atomic(mca_path, rpos, updates).ok());

    const auto mcc_path = external_mcc_path(mca_path, rpos, 31, 0);
    REQUIRE(mcc_path.filename() == "c.-1.0.mcc");
    REQUIRE(std::filesystem::exists(mcc_path));

    auto r_lz4 = read_region_chunk(mca_path, rpos, 5, 12);
    REQUIRE(r_lz4.ok());
    REQUIRE(r_lz4.value()->compression_id == kChunkCompLz4);
    REQUIRE(r_lz4.value()->uncompressed_nbt == lz4_payload);

    auto r_mcc = read_region_chunk(mca_path, rpos, 31, 0);
    REQUIRE(r_mcc.ok());
    REQUIRE(r_mcc.value()->uncompressed_nbt == huge_payload);

    // Shrink chunk (31,0) back inline -> stale .mcc must be removed automatically
    std::map<RegionChunkKey, std::optional<RawChunkPayload>> shrink;
    shrink[{31, 0}] = RawChunkPayload{kChunkCompZlib, 4000, zlib_payload};
    REQUIRE(write_region_chunks_atomic(mca_path, rpos, shrink).ok());
    REQUIRE_FALSE(std::filesystem::exists(mcc_path));
}

TEST_CASE("SessionLock detects active lock and blocks concurrent writes", "[world][lock]") {
    using namespace mmep::world;
    TempDirGuard tmp("session_lock");

    REQUIRE_FALSE(SessionLock::is_locked(tmp.path));

    auto lock1 = SessionLock::acquire(tmp.path);
    REQUIRE(lock1.ok());
    REQUIRE(SessionLock::is_locked(tmp.path));
    REQUIRE_FALSE(SessionLock::acquire(tmp.path).ok());

    lock1.value().release();
    REQUIRE_FALSE(SessionLock::is_locked(tmp.path));
    REQUIRE(SessionLock::acquire(tmp.path).ok());
}

TEST_CASE("Chunk codec supports 26.3 mixed compound and empty-key wrapped palette", "[world][chunk]") {
    using namespace mmep::world;

    mmep::nbt::NbtCompound root;
    root.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(5023)));
    root.set("xPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
    root.set("zPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
    root.set("yPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(-4)));

    mmep::nbt::NbtCompound sec;
    sec.set("Y", mmep::nbt::NbtTag(static_cast<std::int8_t>(0)));

    mmep::nbt::NbtCompound bs;
    mmep::nbt::NbtList pal;
    pal.element_type = mmep::nbt::TagType::Compound;

    mmep::nbt::NbtCompound wrapped_stone;
    wrapped_stone.set("", mmep::nbt::NbtTag(std::string("minecraft:stone")));
    pal.items.push_back(mmep::nbt::NbtTag(std::move(wrapped_stone)));

    mmep::nbt::NbtCompound stairs;
    stairs.set("id", mmep::nbt::NbtTag(std::string("minecraft:oak_stairs")));
    mmep::nbt::NbtCompound props;
    props.set("facing", mmep::nbt::NbtTag(std::string("north")));
    stairs.set("properties", mmep::nbt::NbtTag(std::move(props)));
    pal.items.push_back(mmep::nbt::NbtTag(std::move(stairs)));

    bs.set("palette", mmep::nbt::NbtTag(std::move(pal)));
    std::vector<std::uint16_t> idx(4096, 0);
    idx[0] = 1;
    auto packed = pack_palette_indices(idx, 2, 4);
    REQUIRE(packed.ok());
    bs.set("data", mmep::nbt::NbtTag(std::move(packed.value())));
    sec.set("block_states", mmep::nbt::NbtTag(std::move(bs)));

    mmep::nbt::NbtList secs;
    secs.element_type = mmep::nbt::TagType::Compound;
    secs.items.push_back(mmep::nbt::NbtTag(std::move(sec)));
    root.set("sections", mmep::nbt::NbtTag(std::move(secs)));

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    auto decoded = decode_chunk_nbt(
        mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, b_int, bm_int);
    REQUIRE(decoded.ok());
    REQUIRE(decoded.value().palette_schema == PaletteSchema::ModernIdProperties);
    REQUIRE(b_int.get(decoded.value().get_block(0, 0, 0)).id == "minecraft:oak_stairs");
    REQUIRE(b_int.get(decoded.value().get_block(1, 0, 0)).id == "minecraft:stone");
}

TEST_CASE("inspect_world_summary extracts declared mod IDs from DataPacks and FML", "[world][metadata]") {
    using namespace mmep::world;
    TempDirGuard tmp("declared_mods");

    mmep::nbt::NbtCompound root;
    mmep::nbt::NbtCompound data;
    data.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(3465)));
    data.set("LevelName", mmep::nbt::NbtTag(std::string("ModdedWorld")));

    mmep::nbt::NbtCompound dp;
    mmep::nbt::NbtList enabled;
    enabled.element_type = mmep::nbt::TagType::String;
    enabled.items.push_back(mmep::nbt::NbtTag(std::string("vanilla")));
    enabled.items.push_back(mmep::nbt::NbtTag(std::string("mod:create")));
    enabled.items.push_back(mmep::nbt::NbtTag(std::string("fabric/sodium")));
    enabled.items.push_back(mmep::nbt::NbtTag(std::string("mod:fabric-api-base-v0")));
    enabled.items.push_back(mmep::nbt::NbtTag(std::string("file/custom_datapack.zip")));
    dp.set("Enabled", mmep::nbt::NbtTag(std::move(enabled)));
    data.set("DataPacks", mmep::nbt::NbtTag(std::move(dp)));
    root.set("Data", mmep::nbt::NbtTag(std::move(data)));

    mmep::nbt::NbtCompound fml;
    mmep::nbt::NbtList mlist;
    mlist.element_type = mmep::nbt::TagType::Compound;
    auto push_fml_mod = [&](const char* mod_id) {
        mmep::nbt::NbtCompound c;
        c.set("ModId", mmep::nbt::NbtTag(std::string(mod_id)));
        mlist.items.push_back(mmep::nbt::NbtTag(std::move(c)));
    };
    push_fml_mod("minecraft");
    push_fml_mod("forge");
    push_fml_mod("botania");
    push_fml_mod("Create");
    fml.set("ModList", mmep::nbt::NbtTag(std::move(mlist)));
    root.set("FML", mmep::nbt::NbtTag(std::move(fml)));

    auto raw_nbt = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
    REQUIRE(raw_nbt.ok());
    auto gz = mmep::io::gzip_compress(raw_nbt.value());
    REQUIRE(gz.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(tmp.path / "level.dat", gz.value()).ok());

    const auto summary = inspect_world_summary(tmp.path, "minecraft:overworld", 0);
    const auto& mods = summary.declared_mod_ids;
    auto has = [&](std::string_view id) {
        return std::find(mods.begin(), mods.end(), id) != mods.end();
    };
    REQUIRE(has("create"));
    REQUIRE(has("sodium"));
    REQUIRE(has("botania"));
    REQUIRE_FALSE(has("vanilla"));
    REQUIRE_FALSE(has("minecraft"));
    REQUIRE_FALSE(has("forge"));
    REQUIRE_FALSE(has("fabric-api-base-v0"));
    REQUIRE(mods.size() == 3);
}
