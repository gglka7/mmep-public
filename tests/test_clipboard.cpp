// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>

namespace {

struct TempClipboardWorld {
    std::filesystem::path dir;

    explicit TempClipboardWorld(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_clip_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "region", ec);
    }

    ~TempClipboardWorld() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void seed_empty_chunk_grid(const std::filesystem::path& world_dir, int cx_max, int cz_max) {
    using namespace mmep::world;
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    const auto stone = b_int.intern_simple("minecraft:stone");

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
    for (int cz = 0; cz <= cz_max; ++cz) {
        for (int cx = 0; cx <= cx_max; ++cx) {
            ChunkData c;
            c.pos = ChunkPos{cx, cz};
            c.data_version = 4189;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    c.set_block(x, 63, z, stone);
                }
            }
            auto nbt_res = encode_chunk_nbt(c, b_int, bm_int);
            REQUIRE(nbt_res.ok());
            auto wire = mmep::nbt::serialize_nbt(nbt_res.value());
            REQUIRE(wire.ok());
            updates[{cx, cz}] = RawChunkPayload{kChunkCompZlib, 1000, std::move(wire.value())};
        }
    }
    REQUIRE(write_region_chunks_atomic(world_dir / "region" / "r.0.0.mca", RegionPos{0, 0}, updates).ok());
}

} // namespace

TEST_CASE("BlockState parser, 90-degree Y rotation, and X/Z flip transform directional properties", "[world][clipboard]") {
    using namespace mmep::world;

    // Parser
    auto st_res = parse_blockstate_string("oak_stairs[facing=north, half=bottom, shape=inner_left]");
    REQUIRE(st_res.ok());
    REQUIRE(st_res.value().id == "minecraft:oak_stairs");
    REQUIRE(st_res.value().properties.at("facing") == "north");
    REQUIRE(st_res.value().properties.at("half") == "bottom");
    REQUIRE(st_res.value().properties.at("shape") == "inner_left");
    REQUIRE_FALSE(parse_blockstate_string("minecraft:stone[broken").ok());

    // 90 deg CW rotation: facing north -> east -> south -> west -> north
    const auto r1 = transform_block_state_rotate_y_90(st_res.value(), 1);
    REQUIRE(r1.properties.at("facing") == "east");
    const auto r2 = transform_block_state_rotate_y_90(st_res.value(), 2);
    REQUIRE(r2.properties.at("facing") == "south");
    const auto r3 = transform_block_state_rotate_y_90(st_res.value(), 3);
    REQUIRE(r3.properties.at("facing") == "west");
    const auto r4 = transform_block_state_rotate_y_90(st_res.value(), 4);
    REQUIRE(r4.properties == st_res.value().properties);

    // Axis & sign rotation & 4-way fence properties
    auto log_st = parse_blockstate_string("minecraft:oak_log[axis=x]").value();
    REQUIRE(transform_block_state_rotate_y_90(log_st, 1).properties.at("axis") == "z");
    REQUIRE(transform_block_state_rotate_y_90(log_st, 2).properties.at("axis") == "x");

    auto sign_st = parse_blockstate_string("minecraft:oak_sign[rotation=2]").value();
    REQUIRE(transform_block_state_rotate_y_90(sign_st, 1).properties.at("rotation") == "6");
    REQUIRE(transform_block_state_rotate_y_90(sign_st, 3).properties.at("rotation") == "14");

    auto fence_st = parse_blockstate_string("minecraft:oak_fence[north=true,east=false,south=false,west=false]").value();
    const auto fence_rot = transform_block_state_rotate_y_90(fence_st, 1);
    REQUIRE(fence_rot.properties.at("east") == "true");
    REQUIRE(fence_rot.properties.at("north") == "false");

    // Flip X and Flip Z
    auto door_st = parse_blockstate_string("minecraft:oak_door[facing=east,hinge=left]").value();
    const auto door_fx = transform_block_state_flip(door_st, true, false);
    REQUIRE(door_fx.properties.at("facing") == "west");
    REQUIRE(door_fx.properties.at("hinge") == "right");
    REQUIRE(transform_block_state_flip(door_fx, true, false).properties == door_st.properties);

    const auto stair_fz = transform_block_state_flip(st_res.value(), false, true);
    REQUIRE(stair_fz.properties.at("facing") == "south");
    REQUIRE(stair_fz.properties.at("shape") == "inner_right");

    const auto rail_st = parse_blockstate_string("minecraft:rail[shape=north_east]").value();
    REQUIRE(transform_block_state_rotate_y_90(rail_st, 1).properties.at("shape") == "south_east");
    REQUIRE(transform_block_state_flip(rail_st, true, false).properties.at("shape") == "north_west");
    REQUIRE(transform_block_state_flip(rail_st, false, true).properties.at("shape") == "south_east");
}

TEST_CASE("VoxelClipboard copy, rotate, flip, cut, paste with BlockEntities and Undo/Redo", "[world][clipboard]") {
    using namespace mmep::world;
    TempClipboardWorld tmp("full");
    seed_empty_chunk_grid(tmp.dir, 1, 1);

    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", WorldSessionOptions{});
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    // Build an asymmetric 3x2x2 L-structure at (2..4, 64..65, 2..3) with a directional stair and a chest BlockEntity
    const auto gold = ws.block_interner().intern_simple("minecraft:gold_block");
    const auto diamond = ws.block_interner().intern_simple("minecraft:diamond_block");
    const auto stair_n = ws.block_interner().intern(
        parse_blockstate_string("minecraft:oak_stairs[facing=north,half=bottom]").value());
    const auto chest_e = ws.block_interner().intern(
        parse_blockstate_string("minecraft:chest[facing=east]").value());

    REQUIRE(ws.set_block(BlockPos{2, 64, 2}, gold).ok());
    REQUIRE(ws.set_block(BlockPos{4, 64, 2}, stair_n).ok());
    REQUIRE(ws.set_block(BlockPos{2, 65, 3}, chest_e).ok());

    mmep::nbt::NbtCompound be;
    be.set("id", mmep::nbt::NbtTag(std::string("minecraft:chest")));
    be.set("x", mmep::nbt::NbtTag(2));
    be.set("y", mmep::nbt::NbtTag(65));
    be.set("z", mmep::nbt::NbtTag(3));
    be.set("CustomName", mmep::nbt::NbtTag(std::string("StampLoot")));
    auto be_wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
    REQUIRE(be_wire.ok());
    REQUIRE(ws.set_block_entity(RawBlockEntity{BlockPos{2, 65, 3}, "minecraft:chest", be_wire.value()}).ok());

    // 1. Copy 3x2x2 box
    auto clip_res = copy_box_from_session(ws, BlockPos{2, 64, 2}, BlockPos{4, 65, 3});
    REQUIRE(clip_res.ok());
    auto clip = std::move(clip_res.value());
    REQUIRE(clip.width == 3);
    REQUIRE(clip.height == 2);
    REQUIRE(clip.length == 2);
    REQUIRE(clip.non_air_count() == 3);
    REQUIRE(clip.block_entities.size() == 1);
    REQUIRE(clip.block_entities[0].local_pos == BlockPos{0, 1, 1});

    // 2. Rotate 90 deg CW: W=2, H=2, L=3; (x,z) -> ((L-1)-z, x)
    //   gold (0,0,0)  -> (1,0,0)
    //   stair (2,0,0) -> (1,0,2) with facing=east
    //   chest (0,1,1) -> (0,1,0) with facing=south
    auto rot_clip = clip.rotated_y_90(1);
    REQUIRE(rot_clip.width == 2);
    REQUIRE(rot_clip.height == 2);
    REQUIRE(rot_clip.length == 3);
    REQUIRE(rot_clip.block_at(1, 0, 0).id == "minecraft:gold_block");
    REQUIRE(rot_clip.block_at(1, 0, 2).id == "minecraft:oak_stairs");
    REQUIRE(rot_clip.block_at(1, 0, 2).properties.at("facing") == "east");
    REQUIRE(rot_clip.block_at(0, 1, 0).id == "minecraft:chest");
    REQUIRE(rot_clip.block_at(0, 1, 0).properties.at("facing") == "south");
    REQUIRE(rot_clip.block_entities.size() == 1);
    REQUIRE(rot_clip.block_entities[0].local_pos == BlockPos{0, 1, 0});

    // 3. Place a diamond_block at (10, 64, 10) where rotated clipboard has AIR -> skip_air must preserve it!
    REQUIRE(ws.set_block(BlockPos{10, 64, 10}, diamond).ok());

    PasteOptions p_opts{};
    p_opts.skip_air = true;
    p_opts.include_block_entities = true;
    auto paste_res = paste_clipboard_into_session(ws, rot_clip, BlockPos{10, 64, 10}, p_opts);
    REQUIRE(paste_res.ok());
    REQUIRE(paste_res.value().blocks_pasted == 3);
    REQUIRE(paste_res.value().block_entities_pasted == 1);

    REQUIRE(ws.get_block(BlockPos{10, 64, 10}).value() == diamond); // Air in clipboard was skipped!
    REQUIRE(ws.block_interner().get(ws.get_block(BlockPos{11, 64, 10}).value()).id == "minecraft:gold_block");
    const auto pasted_stair = ws.block_interner().get(ws.get_block(BlockPos{11, 64, 12}).value());
    REQUIRE(pasted_stair.id == "minecraft:oak_stairs");
    REQUIRE(pasted_stair.properties.at("facing") == "east");

    // Verify BlockEntity was pasted at world pos (10, 65, 10) with updated x/y/z & preserved CustomName
    auto* c00 = ws.get_chunk(ChunkPos{0, 0}).value();
    bool found_pasted_be = false;
    for (const auto& rbe : c00->block_entities) {
        if (rbe.pos == BlockPos{10, 65, 10}) {
            auto parsed = mmep::nbt::parse_nbt_raw(rbe.raw_nbt);
            REQUIRE(parsed.ok());
            const auto* comp = parsed.value().tag.as_compound();
            REQUIRE(comp != nullptr);
            REQUIRE(comp->get_int("x") == 10);
            REQUIRE(comp->get_int("y") == 65);
            REQUIRE(comp->get_int("z") == 10);
            REQUIRE(*comp->get_string("CustomName") == "StampLoot");
            found_pasted_be = true;
        }
    }
    REQUIRE(found_pasted_be);

    // 4. Single Undo must revert ALL pasted blocks AND pasted BlockEntity cleanly
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.get_block(BlockPos{11, 64, 10}).value() == kAirStateId);
    REQUIRE(ws.get_block(BlockPos{10, 65, 10}).value() == kAirStateId);
    for (const auto& rbe : c00->block_entities) {
        REQUIRE_FALSE(rbe.pos == BlockPos{10, 65, 10});
    }

    // 5. Cut removes original blocks cleanly (and Undo restores them)
    auto cut_res = cut_box_from_session(ws, BlockPos{2, 64, 2}, BlockPos{4, 65, 3});
    REQUIRE(cut_res.ok());
    REQUIRE(cut_res.value().non_air_count() == 3);
    REQUIRE(ws.get_block(BlockPos{2, 64, 2}).value() == kAirStateId);
    REQUIRE(ws.get_block(BlockPos{2, 65, 3}).value() == kAirStateId);
    REQUIRE(ws.undo().ok());
    REQUIRE(ws.block_interner().get(ws.get_block(BlockPos{2, 64, 2}).value()).id == "minecraft:gold_block");
}
