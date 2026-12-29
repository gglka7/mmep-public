// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_check_mods.hpp"
#include "cmd_export.hpp"
#include "cmd_inspect_world.hpp"

#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> bytes_of(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

std::vector<std::uint8_t> make_solid_png(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> px = {
        r, g, b, a,   r, g, b, a,
        r, g, b, a,   r, g, b, a,
    };
    auto res = mmep::exporter::encode_rgba_to_png(2, 2, px);
    REQUIRE(res.ok());
    return res.value();
}

std::uint32_t read_le32_u(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

struct TempCliDir {
    std::filesystem::path dir;
    explicit TempCliDir(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_cli_test_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempCliDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

struct CoutCapture {
    std::ostringstream buf;
    std::streambuf* old = nullptr;
    CoutCapture() : old(std::cout.rdbuf(buf.rdbuf())) {}
    ~CoutCapture() { std::cout.rdbuf(old); }
};

int invoke_cli(int (*fn)(int, char**), std::vector<std::string> args, std::string& out_stdout) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);
    CoutCapture cap;
    const int rc = fn(static_cast<int>(args.size()), argv.data());
    out_stdout = cap.buf.str();
    return rc;
}

void write_single_chunk_region(
    const std::filesystem::path& mca_path,
    const mmep::world::ChunkData& chunk,
    const mmep::world::BlockStateInterner& bi,
    const mmep::world::BiomeInterner& bmi) {
    std::error_code ec;
    std::filesystem::create_directories(mca_path.parent_path(), ec);
    auto nbt = mmep::world::encode_chunk_nbt(chunk, bi, bmi);
    REQUIRE(nbt.ok());
    auto wire = mmep::nbt::serialize_nbt(nbt.value());
    REQUIRE(wire.ok());
    std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
    updates[{0, 0}] = mmep::world::RawChunkPayload{mmep::world::kChunkCompZlib, 1000, std::move(wire.value())};
    REQUIRE(mmep::world::write_region_chunks_atomic(mca_path, mmep::world::RegionPos{0, 0}, updates).ok());
}

void write_player_dat(
    const std::filesystem::path& dat_path,
    double x, double y, double z,
    std::string_view dimension) {
    std::error_code ec;
    std::filesystem::create_directories(dat_path.parent_path(), ec);
    mmep::nbt::NbtCompound root;
    mmep::nbt::NbtList pos;
    pos.element_type = mmep::nbt::TagType::Double;
    pos.items.emplace_back(x);
    pos.items.emplace_back(y);
    pos.items.emplace_back(z);
    root.set("Pos", mmep::nbt::NbtTag(std::move(pos)));
    root.set("Dimension", mmep::nbt::NbtTag(std::string(dimension)));
    root.set("playerGameType", mmep::nbt::NbtTag(static_cast<std::int32_t>(1)));

    mmep::nbt::WriteOptions wopt;
    wopt.compression = mmep::nbt::CompressionKind::Gzip;
    auto wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, wopt);
    REQUIRE(wire.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(dat_path, wire.value()).ok());
}

std::string dashed_uuid(std::string_view hex32) {
    REQUIRE(hex32.size() == 32);
    return std::string(hex32.substr(0, 8)) + "-" +
           std::string(hex32.substr(8, 4)) + "-" +
           std::string(hex32.substr(12, 4)) + "-" +
           std::string(hex32.substr(16, 4)) + "-" +
           std::string(hex32.substr(20, 12));
}

} // namespace

TEST_CASE("mmep-cli inspect-world reports dimensions, deduplicated players, World Border, and declared mods", "[cli][inspect-world]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    TempCliDir tmp("inspect_world");
    const auto world_dir = tmp.dir / "my_world";
    std::filesystem::create_directories(world_dir / "region");

    // 1. Build level.dat with World Border, ServerBrands, Version, and declared DataPacks mods
    NbtCompound data;
    data.set("LevelName", NbtTag(std::string("CliInspectWorld")));
    data.set("DataVersion", NbtTag(static_cast<std::int32_t>(3955)));
    data.set("GameType", NbtTag(static_cast<std::int32_t>(1)));
    data.set("hardcore", NbtTag(static_cast<std::int8_t>(0)));
    data.set("allowCommands", NbtTag(static_cast<std::int8_t>(1)));
    data.set("BorderCenterX", NbtTag(128.5));
    data.set("BorderCenterZ", NbtTag(-64.0));
    data.set("BorderSize", NbtTag(2048.0));

    NbtCompound ver;
    ver.set("Name", NbtTag(std::string("1.21.1")));
    data.set("Version", NbtTag(std::move(ver)));

    NbtList brands;
    brands.element_type = TagType::String;
    brands.items.emplace_back(std::string("paper"));
    data.set("ServerBrands", NbtTag(std::move(brands)));

    NbtList enabled_dp;
    enabled_dp.element_type = TagType::String;
    enabled_dp.items.emplace_back(std::string("vanilla"));
    enabled_dp.items.emplace_back(std::string("mod:create"));
    enabled_dp.items.emplace_back(std::string("mod:yuushya"));
    enabled_dp.items.emplace_back(std::string("fabric/biomesoplenty"));
    NbtCompound dp;
    dp.set("Enabled", NbtTag(std::move(enabled_dp)));
    data.set("DataPacks", NbtTag(std::move(dp)));

    NbtCompound root;
    root.set("Data", NbtTag(std::move(data)));
    WriteOptions wopt;
    wopt.compression = CompressionKind::Gzip;
    auto lvl_wire = serialize_nbt(NamedTag{"", NbtTag(std::move(root))}, wopt);
    REQUIRE(lvl_wire.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "level.dat", lvl_wire.value()).ok());

    // 2. Seed 4 dimensions: Overworld, Nether, End, and a custom modded dimension
    BlockStateInterner bi;
    BiomeInterner bmi;
    ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 3955;
    ch.set_block(0, 64, 0, bi.intern_simple("minecraft:stone"));
    write_single_chunk_region(world_dir / "region" / "r.0.0.mca", ch, bi, bmi);
    write_single_chunk_region(world_dir / "DIM-1" / "region" / "r.0.0.mca", ch, bi, bmi);
    write_single_chunk_region(world_dir / "DIM1" / "region" / "r.0.0.mca", ch, bi, bmi);
    write_single_chunk_region(world_dir / "dimensions" / "twilightforest" / "twilight_forest" / "region" / "r.0.0.mca", ch, bi, bmi);

    // 3. Seed server playerdata with offline (UUID v3) + online (UUID v4) duplicate for "SteveBuilder" and a second player "AlexMiner"
    const std::string steve_v3 = dashed_uuid(compute_offline_player_uuid_v3_nodash("SteveBuilder"));
    const std::string steve_v4 = "11111111-2222-4333-8444-555555555555";
    const std::string alex_v4  = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

    write_player_dat(world_dir / "playerdata" / (steve_v3 + ".dat"), 10.0, 65.0, 20.0, "minecraft:overworld");
    write_player_dat(world_dir / "playerdata" / (steve_v4 + ".dat"), 100.0, 70.0, 200.0, "minecraft:the_nether");
    write_player_dat(world_dir / "playerdata" / (alex_v4 + ".dat"), -50.0, 80.0, 42.0, "minecraft:overworld");

    const nlohmann::json ucache = nlohmann::json::array({
        {{"uuid", steve_v3}, {"name", "SteveBuilder"}},
        {{"uuid", steve_v4}, {"name", "SteveBuilder"}},
        {{"uuid", alex_v4},  {"name", "AlexMiner"}}
    });
    const std::string ucache_txt = ucache.dump(2);
    REQUIRE(mmep::io::write_file_atomic_durable(tmp.dir / "usercache.json", bytes_of(ucache_txt)).ok());

    // 4. Run cmd_inspect_world and inspect JSON
    std::string stdout_str;
    {
        CoutCapture cap;
        const int rc = mmep::cli::cmd_inspect_world(world_dir);
        REQUIRE(rc == 0);
        stdout_str = cap.buf.str();
    }
    const auto j = nlohmann::json::parse(stdout_str);
    CHECK(j["level_name"] == "CliInspectWorld");
    CHECK(j["DataVersion"] == 3955);
    CHECK(j["version_name"] == "1.21.1");
    CHECK(j["is_server_world"] == true);
    CHECK(j["overworld_region_files"] == 1);

    // Dimensions list
    REQUIRE(j["dimensions"].is_array());
    REQUIRE(j["dimensions"].size() == 4);
    std::vector<std::string> dim_ids;
    for (const auto& d : j["dimensions"]) {
        dim_ids.push_back(d["id"].get<std::string>());
        CHECK(d["region_files"].get<std::size_t>() == 1);
    }
    CHECK(std::find(dim_ids.begin(), dim_ids.end(), "minecraft:overworld") != dim_ids.end());
    CHECK(std::find(dim_ids.begin(), dim_ids.end(), "minecraft:the_nether") != dim_ids.end());
    CHECK(std::find(dim_ids.begin(), dim_ids.end(), "minecraft:the_end") != dim_ids.end());
    CHECK(std::find(dim_ids.begin(), dim_ids.end(), "twilightforest:twilight_forest") != dim_ids.end());

    // World Border
    REQUIRE(j["world_border"].is_object());
    CHECK(j["world_border"]["present_in_level_dat"] == true);
    CHECK(j["world_border"]["center_x"] == 128.5);
    CHECK(j["world_border"]["center_z"] == -64.0);
    CHECK(j["world_border"]["size"] == 2048.0);
    CHECK(j["world_border"]["min_x"] == -895.5);
    CHECK(j["world_border"]["max_x"] == 1152.5);

    // Declared mods
    REQUIRE(j["declared_mods"].is_array());
    const auto dmods = j["declared_mods"].get<std::vector<std::string>>();
    CHECK(std::find(dmods.begin(), dmods.end(), "create") != dmods.end());
    CHECK(std::find(dmods.begin(), dmods.end(), "yuushya") != dmods.end());
    CHECK(std::find(dmods.begin(), dmods.end(), "biomesoplenty") != dmods.end());

    // Deduplicated players (3 .dat files on disk -> 2 deduplicated players!)
    CHECK(j["playerdata_files_count"] == 3);
    CHECK(j["players_count"] == 2);
    REQUIRE(j["players"].size() == 2);
    std::vector<std::string> pnames;
    for (const auto& p : j["players"]) {
        pnames.push_back(p["name"].get<std::string>());
    }
    CHECK(std::count(pnames.begin(), pnames.end(), "SteveBuilder") == 1);
    CHECK(std::count(pnames.begin(), pnames.end(), "AlexMiner") == 1);
}

TEST_CASE("mmep-cli check-mods reports missing mods, incomplete mods, server-only mods, and missing blocks", "[cli][check-mods]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    TempCliDir tmp("check_mods");
    const auto world_dir = tmp.dir / "modded_world";
    const auto mods_dir = tmp.dir / "mods";
    std::filesystem::create_directories(world_dir / "region");
    std::filesystem::create_directories(mods_dir);

    // 1. level.dat declaring presentmod, missingmod, and serveronlymod
    NbtCompound data;
    data.set("LevelName", NbtTag(std::string("ModCheckWorld")));
    data.set("DataVersion", NbtTag(static_cast<std::int32_t>(3465)));
    NbtList enabled_dp;
    enabled_dp.element_type = TagType::String;
    enabled_dp.items.emplace_back(std::string("vanilla"));
    enabled_dp.items.emplace_back(std::string("mod:presentmod"));
    enabled_dp.items.emplace_back(std::string("mod:missingmod"));
    enabled_dp.items.emplace_back(std::string("mod:serveronlymod"));
    NbtCompound dp;
    dp.set("Enabled", NbtTag(std::move(enabled_dp)));
    data.set("DataPacks", NbtTag(std::move(dp)));
    NbtCompound root;
    root.set("Data", NbtTag(std::move(data)));
    WriteOptions wopt;
    wopt.compression = CompressionKind::Gzip;
    auto lvl_wire = serialize_nbt(NamedTag{"", NbtTag(std::move(root))}, wopt);
    REQUIRE(lvl_wire.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "level.dat", lvl_wire.value()).ok());

    // 2. Chunk with vanilla stone, resolved mod block, missing mod block from mounted mod, missing mod, and built-in Create codec block
    BlockStateInterner bi;
    BiomeInterner bmi;
    ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 3465;
    ch.set_block(1, 64, 1, bi.intern_simple("minecraft:stone"));
    ch.set_block(2, 64, 1, bi.intern_simple("presentmod:fancy_brick"));
    ch.set_block(3, 64, 1, bi.intern_simple("presentmod:missing_variant"));
    ch.set_block(4, 64, 1, bi.intern_simple("missingmod:magic_ore"));
    ch.set_block(5, 64, 1, bi.intern_simple("create:cogwheel"));
    write_single_chunk_region(world_dir / "region" / "r.0.0.mca", ch, bi, bmi);

    // 3. Create synthetic client.jar and mods/presentmod.jar
    auto vanilla_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_solid_png(128, 128, 128, 255)},
        {"assets/minecraft/models/block/cube_all.json", bytes_of(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {"up": {"texture": "#all"}, "down": {"texture": "#all"}, "north": {"texture": "#all"},
                          "south": {"texture": "#all"}, "west": {"texture": "#all"}, "east": {"texture": "#all"}}
            }]
        })")},
        {"assets/minecraft/models/block/stone.json", bytes_of(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/blockstates/stone.json", bytes_of(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")}
    });
    REQUIRE(vanilla_zip.ok());
    const auto client_jar = tmp.dir / "client.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(client_jar, vanilla_zip.value()).ok());

    auto mod_zip = mmep::io::create_zip_in_memory({
        {"assets/presentmod/textures/block/fancy_brick.png", make_solid_png(200, 110, 90, 255)},
        {"assets/presentmod/models/block/fancy_brick.json", bytes_of(R"({"parent":"minecraft:block/cube_all","textures":{"all":"presentmod:block/fancy_brick"}})")},
        {"assets/presentmod/blockstates/fancy_brick.json", bytes_of(R"({"variants":{"":{"model":"presentmod:block/fancy_brick"}}})")}
    });
    REQUIRE(mod_zip.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(mods_dir / "presentmod.jar", mod_zip.value()).ok());

    // 4. Test WITH --mods-dir AND --jar
    {
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_check_mods,
            {"mmep-cli", "check-mods", mmep::io::path_to_utf8(world_dir),
             "--mods-dir", mmep::io::path_to_utf8(mods_dir),
             "--jar", mmep::io::path_to_utf8(client_jar)},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["vanilla_jar_mounted"] == true);
        CHECK(j["mounted_mod_jars"] == 1);
        CHECK(j["chunks_scanned"] == 1);
        CHECK(j["missing_vanilla_blocks_count"] == 0);
        CHECK(j["missing_blocks_count"] == 2); // missingmod:magic_ore + presentmod:missing_variant
        // missingmod + presentmod (incomplete) + create (geometry via CreateCodec, JAR still missing for textures!)
        CHECK(j["missing_mods_count"] == 3);

        std::vector<std::string> missing_ids;
        for (const auto& mb : j["missing_blocks"]) {
            missing_ids.push_back(mb["block_id"].get<std::string>());
        }
        CHECK(std::find(missing_ids.begin(), missing_ids.end(), "missingmod:magic_ore") != missing_ids.end());
        CHECK(std::find(missing_ids.begin(), missing_ids.end(), "presentmod:missing_variant") != missing_ids.end());
        CHECK(std::find(missing_ids.begin(), missing_ids.end(), "presentmod:fancy_brick") == missing_ids.end());
        CHECK(std::find(missing_ids.begin(), missing_ids.end(), "minecraft:stone") == missing_ids.end());
        CHECK(std::find(missing_ids.begin(), missing_ids.end(), "create:cogwheel") == missing_ids.end());

        std::map<std::string, std::string> mod_statuses;
        std::map<std::string, std::size_t> mod_missing_blocks;
        for (const auto& mm : j["missing_mods"]) {
            const std::string ns = mm["namespace"].get<std::string>();
            mod_statuses[ns] = mm["status"].get<std::string>();
            mod_missing_blocks[ns] = mm["missing_block_ids"].get<std::size_t>();
        }
        CHECK(mod_statuses["missingmod"] == "missing_mod");
        CHECK(mod_statuses["presentmod"] == "incomplete_assets");
        CHECK(mod_statuses["create"] == "missing_mod");
        CHECK(mod_missing_blocks["create"] == 0); // Built-in CreateCodec handles cogwheel geometry!
        CHECK(mod_statuses["serveronlymod"] == "datapack_or_server_only");
    }

    // 5. Test WITHOUT --jar (only --mods-dir): zero false vanilla flood, presentmod:fancy_brick still resolves!
    {
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_check_mods,
            {"mmep-cli", "check-mods", mmep::io::path_to_utf8(world_dir),
             "--mods-dir", mmep::io::path_to_utf8(mods_dir)},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["vanilla_jar_mounted"] == false);
        CHECK(j["missing_vanilla_blocks_count"] == 0);
        CHECK(j["missing_blocks_count"] == 2);
    }
}

TEST_CASE("mmep-cli export supports full Mineways flags, mesher parity, tiled export, and error handling", "[cli][export]") {
    using namespace mmep::world;

    TempCliDir tmp("cli_export");
    const auto world_dir = tmp.dir / "exp_world";
    const auto out_dir = tmp.dir / "out";
    std::filesystem::create_directories(world_dir / "region");
    std::filesystem::create_directories(out_dir);

    BlockStateInterner bi;
    BiomeInterner bmi;
    ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 3465;
    ch.set_block(1, 64, 1, bi.intern_simple("minecraft:stone"));
    ch.set_block(2, 64, 1, bi.intern_simple("minecraft:grass_block"));
    ch.set_block(3, 64, 1, bi.intern_simple("minecraft:oak_leaves"));
    ch.set_block(4, 64, 1, bi.intern(BlockState{"minecraft:oak_door", {{"facing", "north"}, {"half", "lower"}, {"hinge", "left"}, {"open", "false"}}, std::nullopt, false}));
    ch.set_block(4, 65, 1, bi.intern(BlockState{"minecraft:oak_door", {{"facing", "north"}, {"half", "upper"}, {"hinge", "left"}, {"open", "false"}}, std::nullopt, false}));
    ch.set_block(5, 64, 1, bi.intern_simple("unknownmod:mystery_block"));
    write_single_chunk_region(world_dir / "region" / "r.0.0.mca", ch, bi, bmi);

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_solid_png(128, 128, 128, 255)},
        {"assets/minecraft/textures/block/dirt.png", make_solid_png(134, 96, 67, 255)},
        {"assets/minecraft/textures/block/grass_block_top.png", make_solid_png(180, 180, 180, 255)},
        {"assets/minecraft/textures/block/oak_leaves.png", make_solid_png(40, 200, 40, 255)},
        {"assets/minecraft/textures/block/oak_door_bottom.png", make_solid_png(160, 120, 70, 255)},
        {"assets/minecraft/models/block/cube_all.json", bytes_of(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {"up": {"texture": "#all"}, "down": {"texture": "#all"}, "north": {"texture": "#all"},
                          "south": {"texture": "#all"}, "west": {"texture": "#all"}, "east": {"texture": "#all"}}
            }]
        })")},
        {"assets/minecraft/models/block/stone.json", bytes_of(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/models/block/oak_leaves.json", bytes_of(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/oak_leaves"}})")},
        {"assets/minecraft/models/block/oak_door.json", bytes_of(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/oak_door_bottom"}})")},
        {"assets/minecraft/models/block/grass_block.json", bytes_of(R"({
            "textures": {"top":"minecraft:block/grass_block_top","bottom":"minecraft:block/dirt"},
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {"up": {"texture": "#top", "tintindex": 0}, "down": {"texture": "#bottom"},
                          "north": {"texture": "#bottom"}, "south": {"texture": "#bottom"},
                          "west": {"texture": "#bottom"}, "east": {"texture": "#bottom"}}
            }]
        })")},
        {"assets/minecraft/blockstates/stone.json", bytes_of(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/grass_block.json", bytes_of(R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})")},
        {"assets/minecraft/blockstates/oak_leaves.json", bytes_of(R"({"variants":{"":{"model":"minecraft:block/oak_leaves"}}})")},
        {"assets/minecraft/blockstates/oak_door.json", bytes_of(R"({"variants":{"":{"model":"minecraft:block/oak_door"}}})")}
    });
    REQUIRE(pack_zip.ok());
    const auto client_jar = tmp.dir / "client.jar";
    REQUIRE(mmep::io::write_file_atomic_durable(client_jar, pack_zip.value()).ok());

    const std::string wdir_s = mmep::io::path_to_utf8(world_dir);
    const std::string jar_s = mmep::io::path_to_utf8(client_jar);

    // 1. GLB: --split block --up-axis z --rotate 90 --textures atlas --missing-blocks separate --animatable doors
    {
        const auto glb_out = out_dir / "split_block_zup.glb";
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(glb_out),
             "--jar", jar_s,
             "--min", "1", "64", "1", "--max", "5", "65", "1",
             "--split", "block", "--up-axis", "z", "--rotate", "90",
             "--textures", "atlas", "--gutter", "2", "--center",
             "--missing-blocks", "separate", "--animatable", "doors"},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["format"] == "glb");
        CHECK(j["split_mode"] == "block_type");
        CHECK(j["up_axis"] == "Z");
        CHECK(j["rotate_y_deg"] == 90);
        CHECK(j["texture_mode"] == "atlas");
        CHECK(j["separated_objects"] == 2); // 1 Door + 1 MMEP_Missing_Blocks
        REQUIRE(std::filesystem::exists(glb_out));

        auto bytes = mmep::io::read_file_bytes(glb_out);
        REQUIRE(bytes.ok());
        const std::uint32_t jlen = read_le32_u(bytes.value().data() + 12);
        const auto gltf = nlohmann::json::parse(
            std::string(reinterpret_cast<const char*>(bytes.value().data() + 20), jlen));
        CHECK(gltf["asset"]["extras"]["up_axis"] == "Z");
        CHECK(gltf["asset"]["extras"]["rotate_y_deg"] == 90);
        CHECK(gltf["asset"]["extras"]["split_mode"] == "block_type");
        bool has_stone_node = false;
        bool has_missing_node = false;
        bool has_door_node = false;
        for (const auto& n : gltf["nodes"]) {
            const std::string nm = n.value("name", "");
            if (nm == "MMEP_Block_minecraft_stone") has_stone_node = true;
            if (nm == "MMEP_Missing_Blocks") has_missing_node = true;
            if (nm.starts_with("MMEP_Anim_Door_")) has_door_node = true;
        }
        CHECK(has_stone_node);
        CHECK(has_missing_node);
        CHECK(has_door_node);
    }

    // 2. GLB: --split material --textures individual --external-textures --rotate 180
    {
        const auto ext_dir = out_dir / "glb_indiv";
        const auto glb_out = ext_dir / "scene.glb";
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(glb_out),
             "--jar", jar_s,
             "--min", "1", "64", "1", "--max", "3", "64", "1",
             "--split", "material", "--textures", "individual", "--external-textures", "--rotate", "180"},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["split_mode"] == "material");
        CHECK(j["texture_mode"] == "individual");
        CHECK(j["rotate_y_deg"] == 180);
        CHECK(std::filesystem::exists(ext_dir / "textures" / "minecraft_block_stone.png"));
    }

    // 3. GLB: --textures solid --z-up --rotate 270 --hide-plants --missing-blocks exclude
    {
        const auto glb_out = out_dir / "solid_filtered.glb";
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(glb_out),
             "--jar", jar_s,
             "--min", "1", "64", "1", "--max", "5", "65", "1",
             "--textures", "solid", "--z-up", "--rotate", "270",
             "--hide-plants", "--missing-blocks", "exclude"},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["up_axis"] == "Z");
        CHECK(j["rotate_y_deg"] == 270);
        CHECK(j["texture_mode"] == "solid");
        CHECK(j["textures_packed"] == 0);
        CHECK(j["separated_objects"] == 0);
    }

    // 4. OBJ: --split block --up-axis z --rotate 90 --textures atlas + tiled GLB
    {
        const auto obj_out = out_dir / "cli_obj_atlas.obj";
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(obj_out),
             "--jar", jar_s,
             "--min", "1", "64", "1", "--max", "3", "64", "1",
             "--split", "block", "--up-axis", "z", "--rotate", "90", "--textures", "atlas"},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["format"] == "obj");
        CHECK(j["split_mode"] == "block_type");
        CHECK(j["texture_mode"] == "atlas");
        CHECK(j["objects"] == 3);
        CHECK(std::filesystem::exists(out_dir / "cli_obj_atlas_atlas.png"));

        const auto tiled_base = out_dir / "tiled_scene.glb";
        std::string out_tiled;
        const int rc_t = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(tiled_base),
             "--jar", jar_s,
             "--min", "1", "64", "1", "--max", "3", "64", "1",
             "--tile-chunks", "4", "--split", "block", "--up-axis", "z"},
            out_tiled);
        REQUIRE(rc_t == 0);
        const auto jt = nlohmann::json::parse(out_tiled);
        CHECK(jt["tiled"] == true);
        CHECK(jt["tiles"].size() == 1);
        CHECK(std::filesystem::exists(out_dir / "tiled_scene_x0_z0.glb"));
    }

    // 5. Schem v2 parity flags & invalid argument validation
    {
        const auto schem_out = out_dir / "cli_out.schem";
        std::string out;
        const int rc = invoke_cli(
            mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s,
             "--out", mmep::io::path_to_utf8(schem_out),
             "--min", "1", "64", "1", "--max", "5", "64", "1",
             "--vanilla-only", "--no-block-entities", "--schem-name", "CliSchem"},
            out);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(out);
        CHECK(j["format"] == "sponge_schem_v2");
        CHECK(j["skipped_modded_blocks"] == 1);
        CHECK(j["block_entities"] == 0);

        std::string err_out;
        CHECK(invoke_cli(mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "bad.glb"),
             "--min", "0", "0", "0", "--max", "1", "1", "1", "--rotate", "45"}, err_out) != 0);
        CHECK(invoke_cli(mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "bad.glb"),
             "--min", "0", "0", "0", "--max", "1", "1", "1", "--split", "bogus"}, err_out) != 0);
        CHECK(invoke_cli(mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "bad.glb"),
             "--min", "0", "0", "0", "--max", "1", "1", "1", "--textures", "bogus"}, err_out) != 0);
        CHECK(invoke_cli(mmep::cli::cmd_export,
            {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "bad.glb"),
             "--min", "0", "0", "0", "--max", "1", "1", "1", "--up-axis", "w"}, err_out) != 0);
    }
}
