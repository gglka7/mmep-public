// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/obj_loader.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/chunk_section.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::atomic<std::uint64_t> g_p2_tmp_seq{1};

struct ScopedTempDir {
    std::filesystem::path path;
    ScopedTempDir() {
        const auto id = g_p2_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mmep_egm_p2_" + std::to_string(ts) + "_" + std::to_string(id));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("EGM P2 #9: clone_or_link_file validates src before touching dst", "[egm][p2][io]") {
    ScopedTempDir tmp;
    const auto dst = tmp.path / "important_target.dat";
    const auto missing_src = tmp.path / "does_not_exist.dat";

    const std::string payload = "keep-me-intact";
    auto wr = mmep::io::write_file_atomic_durable(
        dst,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    REQUIRE(wr.ok());
    REQUIRE(std::filesystem::is_regular_file(dst));

    auto cl = mmep::io::clone_or_link_file(missing_src, dst, false);
    REQUIRE_FALSE(cl.ok());
    // dst MUST still exist with intact content!
    REQUIRE(std::filesystem::is_regular_file(dst));
    std::ifstream in(dst, std::ios::binary);
    std::string readback((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(readback == payload);
}

TEST_CASE("EGM P2 #11: ChunkSection palette compaction & true COW set_block", "[egm][p2][world]") {
    mmep::world::ChunkSection sec;
    // Populate >256 distinct states, then overwrite everything with state 1
    for (int i = 0; i < 300; ++i) {
        sec.set_block(i & 15, (i >> 4) & 15, (i >> 8) & 15, static_cast<mmep::world::RuntimeStateId>(i + 1));
    }
    REQUIRE(sec.block_palette().size() > 256);

    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                sec.set_block(x, y, z, 42);
            }
        }
    }
    sec.compact_block_palette();
    REQUIRE(sec.is_uniform_blocks());
    REQUIRE(sec.block_palette().size() == 1);
    REQUIRE(sec.get_block(7, 7, 7) == 42);

    // True COW check: shared snapshot preserves original while unique ChunkData mutates in place
    mmep::world::ChunkData chunk;
    chunk.pos = {0, 0};
    chunk.set_block(0, 64, 0, 1);
    auto snap_sec = chunk.sections.at(4);
    REQUIRE(snap_sec.use_count() == 2);

    // First edit after snapshot MUST clone to protect snap_sec
    chunk.set_block(1, 64, 0, 2);
    REQUIRE(snap_sec->get_block(1, 0, 0) == mmep::world::kAirStateId);
    const auto* mutated_ptr = chunk.sections.at(4).get();
    REQUIRE(mutated_ptr != snap_sec.get());
    REQUIRE(chunk.sections.at(4).use_count() == 1);

    // Subsequent edit with use_count() == 1 MUST reuse section in place (no clone)
    chunk.set_block(2, 64, 0, 3);
    REQUIRE(chunk.sections.at(4).get() == mutated_ptr);
    REQUIRE(chunk.get_block(2, 64, 0) == 3);
}

TEST_CASE("EGM P2 #12: NBT serializer rejects non-empty TAG_List<TAG_End>", "[egm][p2][nbt]") {
    mmep::nbt::NbtList bad_list;
    bad_list.element_type = mmep::nbt::TagType::End;
    bad_list.items.push_back(mmep::nbt::NbtTag{}); // TAG_End element

    mmep::nbt::NbtCompound root;
    root.set("Bad", mmep::nbt::NbtTag(std::move(bad_list)));

    auto res = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
    REQUIRE_FALSE(res.ok());
}

TEST_CASE("EGM P2 #13: mods.toml parser preserves '#' inside quoted strings", "[egm][p2][io]") {
    const std::string toml =
        "modLoader=\"javafml\"\n"
        "[[mods]]\n"
        "modId=\"hashmod\" # trailing comment\n"
        "displayName=\"My #1 Mod #Awesome\" # real comment\n"
        "version=\"1.2.3#beta\"\n";
    std::vector<std::uint8_t> toml_bytes(toml.begin(), toml.end());
    auto zip_bytes = mmep::io::create_zip_in_memory({{"META-INF/mods.toml", toml_bytes}});
    REQUIRE(zip_bytes.ok());
    auto zip = mmep::io::ZipArchive::open_memory(zip_bytes.value());
    REQUIRE(zip.ok());

    const auto info = mmep::io::classify_archive(zip.value());
    REQUIRE(info.kind == mmep::io::JarKind::ModForge);
    REQUIRE(info.mod_id.has_value());
    REQUIRE(*info.mod_id == "hashmod");
    REQUIRE(info.display_name.has_value());
    REQUIRE(*info.display_name == "My #1 Mod #Awesome");
    REQUIRE(info.mod_version.has_value());
    REQUIRE(*info.mod_version == "1.2.3#beta");
}

TEST_CASE("EGM P2 #14: parse_wavefront_obj rejects NaN and Inf vertices", "[egm][p2][assets]") {
    const std::string bad_nan =
        "v 0 0 0\n"
        "v nan 1 0\n"
        "v 1 0 0\n"
        "f 1 2 3\n";
    REQUIRE_FALSE(mmep::assets::parse_wavefront_obj(bad_nan).ok());

    const std::string bad_inf =
        "v 0 0 0\n"
        "v inf 1 0\n"
        "v 1 0 0\n"
        "f 1 2 3\n";
    REQUIRE_FALSE(mmep::assets::parse_wavefront_obj(bad_inf).ok());
}

TEST_CASE("EGM P2 #6: Sponge v2 .schem exporter enforces volume cap and exports biomes atomically", "[egm][p2][export]") {
    ScopedTempDir tmp;
    const auto world_dir = tmp.path / "bench_world";
    mmep::world::BenchWorldOptions bopt;
    bopt.output_dir = world_dir;
    bopt.chunks = 4;
    auto gen = mmep::world::generate_bench_world(bopt);
    REQUIRE(gen.ok());

    mmep::world::WorldSessionOptions sopt;
    sopt.read_only = false;
    auto sess_res = mmep::world::WorldSession::open(world_dir, "minecraft:overworld", sopt);
    REQUIRE(sess_res.ok());
    auto& sess = *sess_res.value();

    // 1. Oversized volume (>64M blocks) must fail cleanly without attempting huge reserve()
    const auto huge_schem = tmp.path / "huge.schem";
    auto huge_res = mmep::exporter::export_world_box_to_schem_v2(
        sess,
        mmep::world::BlockPos{0, 0, 0},
        mmep::world::BlockPos{1000, 1000, 1000},
        huge_schem);
    REQUIRE_FALSE(huge_res.ok());
    REQUIRE_FALSE(std::filesystem::exists(huge_schem));

    // 2. Normal export includes biomes and round-trips through import_schem_file
    const auto desert_id = sess.biome_interner().intern("minecraft:desert");
    auto c0 = sess.get_chunk({0, 0});
    REQUIRE(c0.ok());
    REQUIRE(c0.value() != nullptr);
    c0.value()->fill_biome_local_box(0, 7, 0, 128, 0, 7, desert_id);

    const auto out_schem = tmp.path / "biomes_test.schem";
    auto exp = mmep::exporter::export_world_box_to_schem_v2(
        sess,
        mmep::world::BlockPos{0, 60, 0},
        mmep::world::BlockPos{3, 67, 3},
        out_schem);
    REQUIRE(exp.ok());
    REQUIRE(std::filesystem::is_regular_file(out_schem));

    auto imp = mmep::exporter::import_schem_file(out_schem);
    REQUIRE(imp.ok());
    REQUIRE_FALSE(imp.value().clipboard.biomes.empty());
    bool found_desert = false;
    for (const auto& b : imp.value().clipboard.biome_palette) {
        if (b == "minecraft:desert") found_desert = true;
    }
    REQUIRE(found_desert);
}

TEST_CASE("Batch 12: fast 2D map with dirty chunk overlay reflects unsaved edits", "[batch12][map2d]") {
    ScopedTempDir tmp;
    const auto world_dir = tmp.path / "map2d_world";
    mmep::world::BenchWorldOptions bopt;
    bopt.output_dir = world_dir;
    bopt.chunks = 4;
    auto gen = mmep::world::generate_bench_world(bopt);
    REQUIRE(gen.ok());

    mmep::world::WorldSessionOptions sopt;
    sopt.read_only = false;
    auto sess_res = mmep::world::WorldSession::open(world_dir, "minecraft:overworld", sopt);
    REQUIRE(sess_res.ok());
    auto& sess = *sess_res.value();

    // Mutate a single block in chunk (0,0) high above terrain so surface_y must jump to 120
    const auto gold_id = sess.block_interner().intern(mmep::world::BlockState{"minecraft:gold_block", {}, std::nullopt, false});
    REQUIRE(sess.set_block({2, 120, 2}, gold_id).ok());
    REQUIRE(sess.dirty_chunk_count() == 1);
    REQUIRE(sess.snapshot_dirty_chunks().size() == 1);

    mmep::assets::AssetVfs vfs;
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    const std::vector<mmep::world::ChunkPos> chunks = {{-1, -1}, {0, -1}, {-1, 0}, {0, 0}};
    mmep::render::Map2DBuildOptions mopt{};
    auto map_res = mmep::render::build_world_map_2d(sess, chunks, models, textures, biomes, mopt);
    REQUIRE(map_res.ok());
    REQUIRE(map_res.value().chunks_rendered == 4);
    auto sy = map_res.value().surface_y_at(2, 2);
    REQUIRE(sy.has_value());
    REQUIRE(*sy == 120);
}

TEST_CASE("Batch 12: Floodgate Bedrock UUID rejects synthetic legacy zero-prefixed UUIDs", "[batch12][players]") {
    ScopedTempDir tmp;
    const auto pdir = tmp.path / "playerdata";
    std::filesystem::create_directories(pdir);

    auto write_player = [&](const std::string& filename) {
        mmep::nbt::NbtCompound root;
        mmep::nbt::NbtList pos_list;
        pos_list.element_type = mmep::nbt::TagType::Double;
        pos_list.items.push_back(mmep::nbt::NbtTag(0.0));
        pos_list.items.push_back(mmep::nbt::NbtTag(64.0));
        pos_list.items.push_back(mmep::nbt::NbtTag(0.0));
        root.set("Pos", mmep::nbt::NbtTag(std::move(pos_list)));
        root.set("Dimension", mmep::nbt::NbtTag(std::string("minecraft:overworld")));
        mmep::nbt::WriteOptions wopt;
        wopt.compression = mmep::nbt::CompressionKind::Gzip;
        auto bytes = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, wopt);
        REQUIRE(bytes.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(pdir / filename, bytes.value()).ok());
    };

    // Synthetic/legacy low-integer zero-prefixed UUID -> must NOT be tagged Bedrock!
    write_player("00000000-0000-0000-0000-000000000001.dat");
    // Real Floodgate XUID (2535455123456789 = 0x000901f6...) -> MUST be tagged Bedrock!
    write_player("00000000-0000-0000-0009-01f612345678.dat");

    const auto players = mmep::world::scan_world_players(tmp.path);
    REQUIRE(players.size() == 2);
    bool saw_legacy_non_bedrock = false;
    bool saw_real_bedrock = false;
    for (const auto& p : players) {
        if (p.uuid == "00000000-0000-0000-0000-000000000001") {
            REQUIRE_FALSE(p.is_bedrock_floodgate());
            saw_legacy_non_bedrock = true;
        } else if (p.uuid == "00000000-0000-0000-0009-01f612345678") {
            REQUIRE(p.is_bedrock_floodgate());
            saw_real_bedrock = true;
        }
    }
    REQUIRE(saw_legacy_non_bedrock);
    REQUIRE(saw_real_bedrock);
}
