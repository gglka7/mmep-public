// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_inspect_mod.hpp"
#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/lua_plugin_codec.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

std::vector<std::uint8_t> encode_rgba_png(int w, int h, const std::vector<std::uint8_t>& rgba) {
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* p = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), p, p + size);
    };
    stbi_write_png_to_func(cb, &out, w, h, 4, rgba.data(), w * 4);
    return out;
}

std::vector<std::uint8_t> make_solid_png(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) {
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < px.size(); i += 4) {
        px[i + 0] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = a;
    }
    return encode_rgba_png(w, h, px);
}

// Builds a (cols*tile_px) x (rows*tile_px) PNG where each tile (tx, ty) has unique color (tx*30, ty*30, 128, 255).
std::vector<std::uint8_t> make_indexed_sheet_png(int cols, int rows, int tile_px = 16) {
    const int w = cols * tile_px;
    const int h = rows * tile_px;
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL, 255);
    for (int ty = 0; ty < rows; ++ty) {
        for (int tx = 0; tx < cols; ++tx) {
            const std::uint8_t r = static_cast<std::uint8_t>(tx * 30);
            const std::uint8_t g = static_cast<std::uint8_t>(ty * 30);
            for (int y = 0; y < tile_px; ++y) {
                for (int x = 0; x < tile_px; ++x) {
                    const std::size_t off = (static_cast<std::size_t>(ty * tile_px + y) * static_cast<std::size_t>(w) +
                                             static_cast<std::size_t>(tx * tile_px + x)) * 4ULL;
                    px[off + 0] = r;
                    px[off + 1] = g;
                    px[off + 2] = 128;
                    px[off + 3] = 255;
                }
            }
        }
    }
    return encode_rgba_png(w, h, px);
}

void write_bytes(const std::filesystem::path& p, const std::vector<std::uint8_t>& data) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    REQUIRE(mmep::io::write_file_atomic_durable(p, data).ok());
}

void write_text(const std::filesystem::path& p, std::string_view text) {
    std::vector<std::uint8_t> data(text.begin(), text.end());
    write_bytes(p, data);
}

struct ScopedTempDir {
    std::filesystem::path path;
    explicit ScopedTempDir(std::string_view tag) {
        static std::atomic<std::uint64_t> seq{1};
        const auto id = seq.fetch_add(1, std::memory_order_relaxed);
        path = std::filesystem::temp_directory_path() /
               ("mmep_wave4_test_" + std::string(tag) + "_" + std::to_string(id));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct CollectingEmitter final : mmep::mod_codecs::ModQuadEmitter {
    std::vector<mmep::mod_codecs::ModQuad> quads;
    void emit_quad(const mmep::mod_codecs::ModQuad& q) override {
        quads.push_back(q);
    }
};

struct MiniWorld {
    mmep::world::BlockStateInterner interner;
    std::map<std::array<std::int32_t, 3>, mmep::world::RuntimeStateId> blocks;

    mmep::world::RuntimeStateId put(
        std::int32_t x, std::int32_t y, std::int32_t z,
        std::string id,
        std::map<std::string, std::string> props = {}) {
        mmep::world::BlockState st{};
        st.id = std::move(id);
        st.properties = std::move(props);
        const auto sid = interner.intern(st);
        blocks[{x, y, z}] = sid;
        return sid;
    }

    static mmep::world::RuntimeStateId get_cb(void* host, std::int32_t x, std::int32_t y, std::int32_t z) {
        auto* w = static_cast<MiniWorld*>(host);
        auto it = w->blocks.find({x, y, z});
        return (it != w->blocks.end()) ? it->second : mmep::world::kAirStateId;
    }

    static bool opaque_cb(void* /*host*/, mmep::world::RuntimeStateId /*sid*/) {
        return false;
    }
};

void assert_outward_ccw(const std::vector<mmep::mod_codecs::ModQuad>& quads) {
    REQUIRE(!quads.empty());
    for (const auto& q : quads) {
        const auto& c = q.corners;
        const float e1x = c[1][0] - c[0][0], e1y = c[1][1] - c[0][1], e1z = c[1][2] - c[0][2];
        const float e2x = c[2][0] - c[0][0], e2y = c[2][1] - c[0][1], e2z = c[2][2] - c[0][2];
        const float cx = e1y * e2z - e1z * e2y;
        const float cy = e1z * e2x - e1x * e2z;
        const float cz = e1x * e2y - e1y * e2x;
        const float area2 = cx * cx + cy * cy + cz * cz;
        REQUIRE(area2 > 1e-6f);
        const float dot = cx * q.normal[0] + cy * q.normal[1] + cz * q.normal[2];
        REQUIRE(dot > 0.0f);
    }
}

} // namespace

TEST_CASE("Athena CTM codec supports ctm, pillar, giant, and pane", "[mod_codecs][athena]") {
    ScopedTempDir tmp("athena");
    write_bytes(tmp.path / "assets/chipped/textures/block/empty.png", make_solid_png(16, 16, 10, 0, 0));
    write_bytes(tmp.path / "assets/chipped/textures/block/center.png", make_solid_png(16, 16, 0, 200, 0));
    write_bytes(tmp.path / "assets/chipped/textures/block/horiz.png", make_solid_png(16, 16, 0, 0, 200));
    write_bytes(tmp.path / "assets/chipped/textures/block/vert.png", make_solid_png(16, 16, 200, 200, 0));
    write_bytes(tmp.path / "assets/chipped/textures/block/inner.png", make_solid_png(16, 16, 200, 0, 200));
    write_text(tmp.path / "assets/chipped/athena/blockstates/fancy_stone.json", R"({
        "type": "athena:ctm",
        "ctm_textures": {
            "empty": "chipped:block/empty",
            "center": "chipped:block/center",
            "horizontal": "chipped:block/horiz",
            "vertical": "chipped:block/vert",
            "particle": "chipped:block/inner"
        }
    })");
    write_text(tmp.path / "assets/chipped/athena/blockstates/fancy_pillar.json", R"({
        "type": "athena:pillar",
        "ctm_textures": {
            "self": "chipped:block/empty",
            "top": "chipped:block/horiz",
            "center": "chipped:block/center",
            "bottom": "chipped:block/vert",
            "particle": "chipped:block/inner"
        }
    })");
    write_text(tmp.path / "assets/chipped/athena/blockstates/giant_wall.json", R"({
        "type": "athena:giant",
        "width": 2,
        "height": 2,
        "ctm_textures": {
            "1": "chipped:block/empty",
            "2": "chipped:block/center",
            "3": "chipped:block/horiz",
            "4": "chipped:block/vert"
        }
    })");

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"chipped", "Chipped", mmep::assets::SourceLayer::Mod, tmp.path, true, 0}).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    MiniWorld w;
    const auto sid = w.put(0, 64, 0, "chipped:fancy_stone");
    w.put(1, 64, 0, "chipped:fancy_stone"); // +X neighbor -> South face connects Right

    mmep::assets::ResolvedBlockAppearance dummy_app{};
    mmep::mod_codecs::ModCodecContext ctx{};
    ctx.pos = {0, 64, 0};
    ctx.state = &w.interner.get(sid);
    ctx.appearance = &dummy_app;
    ctx.block_interner = &w.interner;
    ctx.models = &models;
    ctx.textures = &textures;
    ctx.biomes = &biomes;
    ctx.face_culling = false;
    ctx.host_ctx = &w;
    ctx.get_block_fn = &MiniWorld::get_cb;
    ctx.is_full_opaque_neighbor_fn = &MiniWorld::opaque_cb;

    CollectingEmitter out;
    const auto& reg = mmep::mod_codecs::default_mod_codec_registry();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);

    // South face (+Z) has Right neighbor (+X): TL/BL should be empty(10,0,0), TR/BR should be horiz(0,0,200)!
    const auto& south_q = out.quads[static_cast<std::size_t>(mmep::assets::Direction::South)];
    REQUIRE(south_q.texture_id.starts_with("mmep:qtile/multi#ath_"));
    auto sdec = textures.find_cached_texture(south_q.texture_id);
    REQUIRE(sdec != nullptr);
    REQUIRE(sdec->frame_width == 16);
    REQUIRE(sdec->rgba_first_frame[0] == 10);             // TL pixel R=10 (empty)
    REQUIRE(sdec->rgba_first_frame[12 * 4 + 2] == 200);   // TR pixel B=200 (horiz)

    // Athena pillar test
    const auto psid = w.put(5, 64, 5, "chipped:fancy_pillar");
    w.put(5, 65, 5, "chipped:fancy_pillar");
    w.put(5, 63, 5, "chipped:fancy_pillar");
    ctx.pos = {5, 64, 5};
    ctx.state = &w.interner.get(psid);
    out.quads.clear();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    REQUIRE(out.quads[static_cast<std::size_t>(mmep::assets::Direction::Up)].texture_id == "chipped:block/inner");
    REQUIRE(out.quads[static_cast<std::size_t>(mmep::assets::Direction::North)].texture_id == "chipped:block/center");

    // Athena giant 2x2 test
    const auto gsid = w.put(10, 64, 10, "chipped:giant_wall");
    ctx.pos = {10, 64, 10};
    ctx.state = &w.interner.get(gsid);
    out.quads.clear();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);
}

TEST_CASE("Create ConnectedTextures supports 8x8 casings, 2x2 windows, vaults, and fluid tanks", "[mod_codecs][create_ctm]") {
    ScopedTempDir tmp("create_ctm");
    write_text(tmp.path / "assets/create/blockstates/andesite_casing.json",
               R"({"variants":{"":{"model":"create:block/andesite_casing"}}})");
    write_text(tmp.path / "assets/create/models/block/andesite_casing.json",
               R"({"parent":"minecraft:block/cube_all","textures":{"all":"create:block/andesite_casing"}})");
    write_text(tmp.path / "assets/minecraft/models/block/cube_all.json", R"({
        "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
            "down":{"texture":"#all"},"up":{"texture":"#all"},
            "north":{"texture":"#all"},"south":{"texture":"#all"},
            "west":{"texture":"#all"},"east":{"texture":"#all"}
        }}]
    })");
    write_bytes(tmp.path / "assets/create/textures/block/andesite_casing.png", make_solid_png(16, 16, 100, 100, 100));
    write_bytes(tmp.path / "assets/create/textures/block/andesite_casing_connected.png", make_indexed_sheet_png(8, 8, 16));

    // Item vault textures (small 16x16 + medium 64x64 4x4)
    for (const char* part : {"front", "side", "top", "bottom"}) {
        write_bytes(tmp.path / ("assets/create/textures/block/vault/vault_" + std::string(part) + "_small.png"),
                    make_solid_png(16, 16, 80, 60, 40));
        write_bytes(tmp.path / ("assets/create/textures/block/vault/vault_" + std::string(part) + "_medium.png"),
                    make_indexed_sheet_png(4, 4, 16));
    }

    // Fluid tank textures
    write_bytes(tmp.path / "assets/create/textures/block/fluid_tank.png", make_solid_png(16, 16, 180, 110, 60));
    write_bytes(tmp.path / "assets/create/textures/block/fluid_tank_connected.png", make_indexed_sheet_png(4, 4, 16));
    write_bytes(tmp.path / "assets/create/textures/block/fluid_tank_top.png", make_solid_png(16, 16, 170, 100, 50));
    write_bytes(tmp.path / "assets/create/textures/block/fluid_tank_top_connected.png", make_indexed_sheet_png(4, 4, 16));

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"create", "Create", mmep::assets::SourceLayer::Mod, tmp.path, true, 0}).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    MiniWorld w;
    // 3x3 vertical wall of andesite_casing in XY plane (center block at 1,65,0 has all 8 neighbors on South/North!)
    mmep::world::RuntimeStateId casing_sid = 0;
    for (int dx = 0; dx < 3; ++dx) {
        for (int dy = 0; dy < 3; ++dy) {
            casing_sid = w.put(dx, 64 + dy, 0, "create:andesite_casing");
        }
    }
    const auto& casing_st = w.interner.get(casing_sid);
    const auto app = models.resolve(casing_st.id, casing_st.properties, 0);

    mmep::mod_codecs::ModCodecContext ctx{};
    ctx.pos = {1, 65, 0};
    ctx.state = &w.interner.get(casing_sid);
    ctx.appearance = &app;
    ctx.block_interner = &w.interner;
    ctx.models = &models;
    ctx.textures = &textures;
    ctx.biomes = &biomes;
    ctx.face_culling = false;
    ctx.host_ctx = &w;
    ctx.get_block_fn = &MiniWorld::get_cb;
    ctx.is_full_opaque_neighbor_fn = &MiniWorld::opaque_cb;

    CollectingEmitter out;
    const auto& reg = mmep::mod_codecs::default_mod_codec_registry();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);
    // Center block on South face has all 8 neighbors -> Create 8x8 tile (6,6)!
    const auto& sq = out.quads[static_cast<std::size_t>(mmep::assets::Direction::South)];
    REQUIRE(sq.texture_id.find("#g8x8_6_6") != std::string::npos);

    // 2x2 Create Item Vault (axis=z)
    const auto vsid = w.put(10, 64, 0, "create:item_vault", {{"axis", "z"}});
    w.put(11, 64, 0, "create:item_vault", {{"axis", "z"}});
    w.put(10, 65, 0, "create:item_vault", {{"axis", "z"}});
    w.put(11, 65, 0, "create:item_vault", {{"axis", "z"}});
    mmep::assets::ResolvedBlockAppearance empty_app{};
    ctx.pos = {10, 64, 0};
    ctx.state = &w.interner.get(vsid);
    ctx.appearance = &empty_app;
    out.quads.clear();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);
    // South front of bottom-left (10,64,0): connects R (+X) and U (+Y) -> rect 4x4 tile (1, 2) on vault_front_medium!
    const auto& vfront = out.quads[static_cast<std::size_t>(mmep::assets::Direction::South)];
    REQUIRE(vfront.texture_id.find("vault_front_medium#g4x4_1_2") != std::string::npos);

    // 2x2 Create Fluid Tank
    const auto tsid = w.put(20, 64, 0, "create:fluid_tank", {{"shape", "plain"}});
    w.put(21, 64, 0, "create:fluid_tank", {{"shape", "plain"}});
    w.put(20, 64, 1, "create:fluid_tank", {{"shape", "plain"}});
    w.put(21, 64, 1, "create:fluid_tank", {{"shape", "plain"}});
    ctx.pos = {20, 64, 0};
    ctx.state = &w.interner.get(tsid);
    out.quads.clear();
    REQUIRE(reg.try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);
    const auto& ttop = out.quads[static_cast<std::size_t>(mmep::assets::Direction::Up)];
    REQUIRE(ttop.texture_id.find("fluid_tank_top_connected#g4x4_1_0") != std::string::npos);
}

TEST_CASE("Lua 5.4 plugin sandbox blocks unsafe APIs, bytecode, infinite loops, and memory bombs", "[mod_codecs][lua][security]") {
    mmep::mod_codecs::LuaPluginRegistry reg;

    // 1. Reject binary Lua bytecode chunks
    const std::string fake_bytecode = "\x1bLua\x54\x00\x19\x93\r\n\x1a\n";
    REQUIRE(!reg.load_from_string(fake_bytecode, "bytecode_attack").ok());

    // 2. Infinite loop during init is aborted cleanly by instruction hook
    REQUIRE(!reg.load_from_string("while true do end", "init_inf_loop").ok());

    // 3. Memory bomb during init is aborted cleanly by 8 MiB allocator cap
    REQUIRE(!reg.load_from_string(R"(
        local s = "0123456789abcdef"
        for i = 1, 24 do s = s .. s end
        return { name = "OOM", handles = {"x:y"}, emit = function() return false end }
    )", "init_oom").ok());

    // 4. Verify os/io/package/debug/load/loadfile/dofile/string.dump are all nil inside emit()
    REQUIRE(reg.load_from_string(R"(
        return {
            name = "Sandbox Probe",
            handles = { "test:probe" },
            emit = function(ctx)
                assert(os == nil and io == nil and package == nil and debug == nil and coroutine == nil)
                assert(dofile == nil and loadfile == nil and load == nil and collectgarbage == nil)
                assert(string.dump == nil)
                ctx.emit_box({0,0,0}, {16,16,16}, { texture = "minecraft:block/stone" })
                return true
            end,
        }
    )", "probe").ok());

    // 5. Infinite loop inside emit() is stopped by 50K instruction hook & trips circuit breaker after 16 errors
    REQUIRE(reg.load_from_string(R"(
        return {
            name = "Runtime Loop",
            handles = { "test:hang" },
            emit = function(ctx)
                while true do end
            end,
        }
    )", "runtime_hang").ok());

    mmep::assets::AssetVfs vfs;
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);
    auto reg_ptr = std::make_shared<mmep::mod_codecs::LuaPluginRegistry>(std::move(reg));
    auto codec_reg = mmep::mod_codecs::build_codec_registry_with_lua(reg_ptr);

    MiniWorld w;
    const auto probe_sid = w.put(0, 64, 0, "test:probe");
    const auto hang_sid = w.put(1, 64, 0, "test:hang");
    const auto vanilla_sid = w.put(2, 64, 0, "minecraft:stone");

    // Non-matching block has zero Lua execution
    REQUIRE(reg_ptr->matches_block_id("minecraft:stone") == false);
    (void)vanilla_sid;

    mmep::mod_codecs::ModCodecContext ctx{};
    ctx.pos = {0, 64, 0};
    ctx.state = &w.interner.get(probe_sid);
    ctx.block_interner = &w.interner;
    ctx.models = &models;
    ctx.textures = &textures;
    ctx.biomes = &biomes;
    ctx.host_ctx = &w;
    ctx.get_block_fn = &MiniWorld::get_cb;
    ctx.is_full_opaque_neighbor_fn = &MiniWorld::opaque_cb;

    CollectingEmitter out;
    REQUIRE(codec_reg->try_emit_block(ctx, out));
    REQUIRE(out.quads.size() == 6);
    assert_outward_ccw(out.quads);

    // Run hanging plugin 17 times -> must never hang and must trip circuit breaker at 16
    ctx.pos = {1, 64, 0};
    ctx.state = &w.interner.get(hang_sid);
    for (int i = 0; i < 17; ++i) {
        out.quads.clear();
        REQUIRE_FALSE(codec_reg->try_emit_block(ctx, out));
    }
    const auto& hang_info = reg_ptr->plugins().back();
    REQUIRE(hang_info.runtime_tripped());
    REQUIRE(hang_info.runtime_error_count() == 16);
    REQUIRE(hang_info.last_runtime_error().find("instruction limit") != std::string::npos);
}

TEST_CASE("Lua 5.4 plugin emits CTM, geometry, NBT, neighbor checks, and runs thread-safely", "[mod_codecs][lua]") {
    ScopedTempDir tmp("lua_ctm");
    write_bytes(tmp.path / "assets/mymod/textures/block/crate_sheet.png", make_indexed_sheet_png(4, 4, 16));
    write_bytes(tmp.path / "assets/mymod/textures/block/metal.png", make_solid_png(16, 16, 180, 180, 190));

    // Starter template must compile & validate cleanly
    const std::string starter = mmep::mod_codecs::generate_starter_lua_plugin_template(
        "My \"Quoted\" Pack", {"mymod:crate"});
    write_text(tmp.path / "plugins/starter.lua", starter);

    // Functional plugin using rect_4x4 CTM, cylinder, sloped roof, NBT, and neighbor()
    write_text(tmp.path / "plugins/mymod_ctm.lua", R"(
        return {
            name = "MyMod Connected Crates",
            version = "1.2.0",
            author = "Tester",
            description = "Tests CTM, NBT, cylinder, roof, and neighbor queries",
            handles = { "mymod:crate", "mymod:lamp_*" },
            occluder = false,
            emit = function(ctx)
                if ctx.block_id == "mymod:crate" then
                    ctx.emit_cube_ctm({
                        mode = "rect_4x4",
                        sheet = "mymod:block/crate_sheet",
                        cull = false,
                    })
                    return true
                end
                local lit = ctx.nbt ~= nil and ctx.nbt.Lit == 1
                local up_nb = ctx.neighbor(0, 1, 0)
                ctx.emit_cylinder({8, 8, 8}, 4, 16, "y", 10, {
                    texture = "mymod:block/metal",
                    emissive = (lit or up_nb.same_id) and 15 or 0,
                })
                ctx.emit_sloped_roof({0, 0, 0}, {16, 8, 16}, {
                    texture = "mymod:block/metal",
                    rotation_deg = 90,
                })
                return true
            end,
        }
    )");

    auto lua_reg = std::make_shared<mmep::mod_codecs::LuaPluginRegistry>();
    const std::size_t loaded = lua_reg->load_from_directory(tmp.path / "plugins", {"starter"});
    REQUIRE(loaded == 1);
    REQUIRE(lua_reg->total_plugin_count() == 2);
    REQUIRE(lua_reg->active_plugin_count() == 1);
    REQUIRE(lua_reg->occluder_override_for("mymod:crate") == std::optional<bool>(false));

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"mymod", "MyMod", mmep::assets::SourceLayer::Mod, tmp.path, true, 0}).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);
    auto codec_reg = mmep::mod_codecs::build_codec_registry_with_lua(lua_reg);

    MiniWorld w;
    const auto crate_sid = w.put(0, 64, 0, "mymod:crate");
    w.put(1, 64, 0, "mymod:crate");
    const auto lamp_sid = w.put(5, 64, 5, "mymod:lamp_red");

    mmep::nbt::NbtCompound be_cmp;
    be_cmp.entries["Lit"] = mmep::nbt::NbtTag(static_cast<std::int8_t>(1));
    auto nbt_bytes = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be_cmp))});
    REQUIRE(nbt_bytes.ok());
    mmep::world::RawBlockEntity be{};
    be.pos = {5, 64, 5};
    be.raw_nbt = std::move(nbt_bytes.value());

    // Single-threaded verification
    {
        mmep::mod_codecs::ModCodecContext ctx{};
        ctx.pos = {0, 64, 0};
        ctx.state = &w.interner.get(crate_sid);
        ctx.block_interner = &w.interner;
        ctx.models = &models;
        ctx.textures = &textures;
        ctx.biomes = &biomes;
        ctx.host_ctx = &w;
        ctx.get_block_fn = &MiniWorld::get_cb;
        ctx.is_full_opaque_neighbor_fn = &MiniWorld::opaque_cb;

        CollectingEmitter out;
        REQUIRE(codec_reg->try_emit_block(ctx, out));
        REQUIRE(out.quads.size() == 6);
        assert_outward_ccw(out.quads);
        // South face connects Right (+X) -> rect_4x4 tile (1, 3)
        REQUIRE(out.quads[static_cast<std::size_t>(mmep::assets::Direction::South)]
                    .texture_id.find("#g4x4_1_3") != std::string::npos);

        // Lamp with NBT Lit=1 -> cylinder + roof, emissive == 15
        ctx.pos = {5, 64, 5};
        ctx.state = &w.interner.get(lamp_sid);
        ctx.block_entity = &be;
        out.quads.clear();
        REQUIRE(codec_reg->try_emit_block(ctx, out));
        assert_outward_ccw(out.quads);
        REQUIRE(out.quads[0].emissive == 15);
    }

    // Multithreaded stress test (8 threads concurrently using thread-local Lua VMs -> clean under ASan/LSan!)
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&]() {
            for (int iter = 0; iter < 50; ++iter) {
                mmep::mod_codecs::ModCodecContext ctx{};
                ctx.pos = {0, 64, 0};
                ctx.state = &w.interner.get(crate_sid);
                ctx.block_interner = &w.interner;
                ctx.models = &models;
                ctx.textures = &textures;
                ctx.biomes = &biomes;
                ctx.host_ctx = &w;
                ctx.get_block_fn = &MiniWorld::get_cb;
                ctx.is_full_opaque_neighbor_fn = &MiniWorld::opaque_cb;
                CollectingEmitter out;
                if (!codec_reg->try_emit_block(ctx, out) || out.quads.size() != 6) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& th : threads) th.join();
    REQUIRE(failures.load() == 0);
}

TEST_CASE("mmep-cli inspect-mod inspects blockstates, Athena CTM, and connected PNG sheets", "[cli][inspect_mod]") {
    ScopedTempDir tmp("inspect_mod");
    write_text(tmp.path / "assets/samplemod/blockstates/crate.json",
               R"({"variants":{"facing=north":{"model":"samplemod:block/crate"}}})");
    write_text(tmp.path / "assets/samplemod/athena/blockstates/ctm_brick.json",
               R"({"type":"athena:ctm","ctm_textures":{"empty":"samplemod:block/e"}})");
    write_bytes(tmp.path / "assets/samplemod/textures/block/crate_connected.png", make_indexed_sheet_png(8, 8, 16));

    const std::string pstr = mmep::io::path_to_utf8(tmp.path);
    std::string a0 = "mmep-cli";
    std::string a1 = "inspect-mod";
    std::string a2 = pstr;
    std::string a3 = "--json";
    char* argv[] = {a0.data(), a1.data(), a2.data(), a3.data(), nullptr};
    REQUIRE(mmep::cli::cmd_inspect_mod(4, argv) == 0);
}

TEST_CASE("Batch 13: uncompressed STORE ZIP, player dedup Online priority, OBJ textures_subdir, and redstone default lit=true",
          "[batch13][io][world][export][assets]") {
    // 1. Uncompressed STORE ZIP (method 0)
    {
        const std::string payload = std::string(4096, 'A') + "MMEP_BUG_LOG_END";
        std::vector<std::pair<std::string, std::vector<std::uint8_t>>> entries;
        entries.emplace_back(
            "mmep-desktop.log",
            std::vector<std::uint8_t>(payload.begin(), payload.end()));
        auto zip_res = mmep::io::create_zip_in_memory(entries, false);
        REQUIRE(zip_res.ok());
        const auto& bytes = zip_res.value();
        REQUIRE(bytes.size() > payload.size());
        // Local file header signature PK\x03\x04 and compression method == 0 (STORE) at offset 8..9
        REQUIRE(bytes[0] == 0x50);
        REQUIRE(bytes[1] == 0x4B);
        REQUIRE(bytes[8] == 0x00);
        REQUIRE(bytes[9] == 0x00);
        auto z = mmep::io::ZipArchive::open_memory(bytes);
        REQUIRE(z.ok());
        auto back = z.value().read_entry_string("mmep-desktop.log");
        REQUIRE(back.ok());
        CHECK(back.value() == payload);
    }

    // 2. deduplicate_world_players: Licensed Online (v4) ALWAYS beats newer Offline (v3) and preserves is_singleplayer
    {
        mmep::world::WorldPlayerInfo lic{};
        lic.uuid = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
        lic.name = "TesterOne";
        lic.original_name = "TesterOne";
        lic.name_resolved = true;
        lic.uuid_version = 4;
        lic.account_kind = mmep::world::PlayerAccountKind::Online;
        lic.last_modified_unix = 1700000100;

        mmep::world::WorldPlayerInfo pir{};
        pir.uuid = "bbbbbbbb-bbbb-3bbb-8bbb-bbbbbbbbbbbb";
        pir.name = "TesterOne";
        pir.original_name = "TesterOne";
        pir.name_resolved = true;
        pir.uuid_version = 3;
        pir.account_kind = mmep::world::PlayerAccountKind::Offline;
        pir.is_singleplayer = true;
        pir.last_modified_unix = 1700009999; // Much newer than Online!

        std::vector<mmep::world::WorldPlayerInfo> list{pir, lic};
        mmep::world::deduplicate_world_players(list);
        REQUIRE(list.size() == 1);
        CHECK(list[0].is_online_license());
        CHECK(list[0].uuid == lic.uuid);
        CHECK(list[0].is_singleplayer);
    }

    // 3. redstone_wall_torch & campfire default lit=true when omitted
    {
        ScopedTempDir tmp("batch13_lit_default");
        write_text(tmp.path / "assets/minecraft/blockstates/redstone_wall_torch.json", R"({
            "variants": {
                "facing=north,lit=false": { "model": "minecraft:block/redstone_wall_torch_off" },
                "facing=north,lit=true":  { "model": "minecraft:block/redstone_wall_torch" }
            }
        })");
        write_text(tmp.path / "assets/minecraft/models/block/redstone_wall_torch.json", R"({
            "elements": [{ "from": [6,0,6], "to": [10,10,10], "faces": { "up": { "texture": "#t" } } }],
            "textures": { "t": "minecraft:block/redstone_torch" }
        })");
        write_text(tmp.path / "assets/minecraft/models/block/redstone_wall_torch_off.json", R"({
            "elements": [{ "from": [6,0,6], "to": [10,10,10], "faces": { "up": { "texture": "#t" } } }],
            "textures": { "t": "minecraft:block/redstone_torch_off" }
        })");
        mmep::assets::AssetVfs vfs;
        REQUIRE(vfs.add_path_source({"mc", "MC", mmep::assets::SourceLayer::VanillaBase, tmp.path, true, 0}).ok());
        mmep::assets::ModelResolver models(vfs);
        mmep::world::BlockState st;
        st.id = "minecraft:redstone_wall_torch";
        st.properties["facing"] = "north"; // lit omitted -> must default to lit=true!
        const auto app = models.resolve(st.id, st.properties, 0);
        REQUIRE(!app.parts.empty());
        REQUIRE(!app.parts[0].model->elements.empty());
        const auto& up_face = app.parts[0].model->elements[0].faces[static_cast<std::size_t>(mmep::assets::Direction::Up)];
        REQUIRE(up_face.has_value());
        CHECK(up_face->texture == "minecraft:block/redstone_torch");
    }

    // 4. ObjExportOptions::textures_subdir writes PNGs into custom subfolder and updates MTL
    {
        ScopedTempDir tmp("batch13_obj_subdir");
        write_bytes(tmp.path / "assets/minecraft/textures/block/stone.png", make_solid_png(16, 16, 128, 128, 128));
        mmep::assets::AssetVfs vfs;
        REQUIRE(vfs.add_path_source({"mc", "MC", mmep::assets::SourceLayer::VanillaBase, tmp.path, true, 0}).ok());
        mmep::assets::TextureRegistry textures(vfs);

        mmep::mesher::MeshResult mr;
        mr.texture_ids.push_back("minecraft:block/stone");
        mmep::mesher::MeshBatch b;
        b.texture_index = 0;
        b.bucket = mmep::assets::AlphaClass::Opaque;
        b.vertices = {
            {{0, 0, 0}, {0, 1, 0}, {0, 0}, {255, 255, 255, 255}},
            {{0, 0, 1}, {0, 1, 0}, {0, 1}, {255, 255, 255, 255}},
            {{1, 0, 1}, {0, 1, 0}, {1, 1}, {255, 255, 255, 255}},
            {{1, 0, 0}, {0, 1, 0}, {1, 0}, {255, 255, 255, 255}},
        };
        b.indices = {0, 1, 2, 0, 2, 3};
        mr.batches.push_back(std::move(b));

        mmep::exporter::ObjExportOptions opts;
        opts.texture_mode = mmep::exporter::TextureExportMode::IndividualPngs;
        opts.textures_subdir = "custom_scene_textures";
        const auto obj_p = tmp.path / "scene.obj";
        auto exp = mmep::exporter::export_mesh_to_obj(mr, textures, obj_p, opts);
        REQUIRE(exp.ok());
        CHECK(std::filesystem::is_directory(tmp.path / "custom_scene_textures"));
        CHECK_FALSE(std::filesystem::exists(tmp.path / "textures"));
        auto mtl_bytes = mmep::io::read_file_bytes(tmp.path / "scene.mtl");
        REQUIRE(mtl_bytes.ok());
        const std::string mtl_text(reinterpret_cast<const char*>(mtl_bytes.value().data()), mtl_bytes.value().size());
        CHECK(mtl_text.find("map_Kd custom_scene_textures/") != std::string::npos);
    }
}

TEST_CASE("Batch 13: floor player_head yaw, decorated_pot UV, hanging sign chains, isolated bed/chest caps, and coplanar offset",
          "[batch13][mesher]") {
    ScopedTempDir tmp("batch13_mesher_geom");
    // Minimal assets for player_head, decorated_pot, wall_hanging_sign, bed, chest, and coplanar block
    write_bytes(tmp.path / "assets/minecraft/textures/entity/player/wide/steve.png", make_solid_png(64, 64, 200, 160, 120));
    write_bytes(tmp.path / "assets/minecraft/textures/entity/decorated_pot/decorated_pot_base.png", make_solid_png(32, 32, 160, 90, 60));
    write_bytes(tmp.path / "assets/minecraft/textures/entity/decorated_pot/decorated_pot_side.png", make_solid_png(16, 16, 150, 80, 50));
    write_bytes(tmp.path / "assets/minecraft/textures/entity/signs/hanging/oak.png", make_solid_png(64, 32, 140, 110, 70));
    write_bytes(tmp.path / "assets/minecraft/textures/entity/bed/red.png", make_solid_png(64, 64, 180, 30, 30));
    write_bytes(tmp.path / "assets/minecraft/textures/entity/chest/normal_right.png", make_solid_png(64, 64, 170, 120, 40));
    write_bytes(tmp.path / "assets/minecraft/textures/block/oak_planks.png", make_solid_png(16, 16, 170, 130, 80));
    write_text(tmp.path / "assets/testmod/blockstates/coplanar_table.json",
               R"({"variants":{"":{"model":"testmod:block/coplanar_table"}}})");
    write_text(tmp.path / "assets/testmod/models/block/coplanar_table.json", R"({
        "textures": { "w": "minecraft:block/oak_planks" },
        "elements": [
            { "from": [0, 0, 0], "to": [2, 14, 2], "faces": { "north": { "texture": "#w" } } },
            { "from": [0, 10, 0], "to": [16, 14, 2], "faces": { "north": { "texture": "#w" } } }
        ]
    })");

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"pack", "Pack", mmep::assets::SourceLayer::VanillaBase, tmp.path, true, 0}).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    // Create minimal synthetic WorldSession with 1 real chunk (0, 0)
    const auto wdir = tmp.path / "world";
    std::filesystem::create_directories(wdir / "region");
    {
        mmep::nbt::NbtCompound data;
        data.entries["LevelName"] = mmep::nbt::NbtTag(std::string("Batch13Test"));
        data.entries["DataVersion"] = mmep::nbt::NbtTag(std::int32_t{3465});
        mmep::nbt::NbtCompound root;
        root.entries["Data"] = mmep::nbt::NbtTag(std::move(data));
        mmep::nbt::WriteOptions nwo{};
        nwo.compression = mmep::nbt::CompressionKind::Gzip;
        auto nbt_res = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, nwo);
        REQUIRE(nbt_res.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(wdir / "level.dat", nbt_res.value()).ok());

        mmep::world::BlockStateInterner b_int;
        mmep::world::BiomeInterner bm_int;
        mmep::world::ChunkData ch;
        ch.pos = {0, 0};
        ch.data_version = 3465;
        auto put_c = [&](int lx, int wy, int lz, const char* id, std::map<std::string, std::string> props = {}) {
            mmep::world::BlockState st;
            st.id = id;
            st.properties = std::move(props);
            ch.set_block(lx, wy, lz, b_int.intern(st));
        };
        put_c(1, 64, 1, "minecraft:player_head", {{"rotation", "0"}});
        put_c(4, 64, 1, "minecraft:decorated_pot", {{"facing", "north"}});
        put_c(7, 64, 1, "minecraft:oak_wall_hanging_sign", {{"facing", "north"}});
        put_c(10, 64, 1, "minecraft:red_bed", {{"facing", "north"}, {"part", "head"}});
        put_c(13, 64, 1, "minecraft:chest", {{"facing", "north"}, {"type", "left"}});
        put_c(1, 64, 6, "testmod:coplanar_table");

        auto enc_res = mmep::world::encode_chunk_nbt(ch, b_int, bm_int);
        REQUIRE(enc_res.ok());
        auto wire_res = mmep::nbt::serialize_nbt(enc_res.value());
        REQUIRE(wire_res.ok());
        std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
        updates[{0, 0}] = mmep::world::RawChunkPayload{
            mmep::world::kChunkCompZlib, 1000, std::move(wire_res.value())};
        REQUIRE(mmep::world::write_region_chunks_atomic(
                    wdir / "region" / "r.0.0.mca", mmep::world::RegionPos{0, 0}, updates)
                    .ok());
    }

    mmep::world::WorldSessionOptions wopts{};
    wopts.safe_copy_mode = false;
    auto sess_res = mmep::world::WorldSession::open(wdir, "minecraft:overworld", wopts);
    REQUIRE(sess_res.ok());
    auto& sess = *sess_res.value();

    mmep::mesher::MeshOptions mopt;
    mopt.center_xz_origin = false;
    mopt.face_culling = true;
    mopt.deduplicate_double_sided_faces = true;
    auto mesh_res = mmep::mesher::mesh_world_box(sess, models, textures, biomes, {0, 64, 0}, {15, 65, 8}, mopt);
    REQUIRE(mesh_res.ok());
    const auto& mr = mesh_res.value();

    // 1. Floor player_head[rotation=0] at (1,64,1): face with front UV u=[8/64..16/64] must face North (nz < -0.9)
    bool found_north_head_face = false;
    // 2. Decorated pot at (4,64,1): all side UVs strictly inside [1/16..15/16]
    bool saw_pot_side = false;
    bool pot_side_uv_in_bounds = true;
    // 3. Wall hanging sign at (7,64,1): has Cutout chain quad with y spanning [64 + 10/16 .. 64 + 15/16]
    bool saw_hanging_chain = false;
    // 4. Isolated red_bed[part=head,facing=north] at (10,64,1): South seam face at z = 2.0 (nz > 0.9) MUST be closed!
    bool saw_isolated_bed_south_cap = false;
    // 5. Isolated chest[type=left,facing=north] at (13,64,1): East seam face at x = 14.0 (nx > 0.9) MUST be closed!
    bool saw_isolated_chest_east_cap = false;
    // 6. Coplanar table at (1,64,6): the two overlapping North faces must have distinct Z coordinates (anti-Z-fighting!)
    std::vector<float> table_north_zs;

    for (const auto& b : mr.batches) {
        const std::string& tid = mr.texture_ids[b.texture_index];
        for (std::size_t vi = 0; vi + 3 < b.vertices.size(); vi += 4) {
            const auto& v0 = b.vertices[vi];
            const float cx = 0.25f * (v0.pos[0] + b.vertices[vi + 1].pos[0] + b.vertices[vi + 2].pos[0] + b.vertices[vi + 3].pos[0]);
            const float cy = 0.25f * (v0.pos[1] + b.vertices[vi + 1].pos[1] + b.vertices[vi + 2].pos[1] + b.vertices[vi + 3].pos[1]);
            const float cz = 0.25f * (v0.pos[2] + b.vertices[vi + 1].pos[2] + b.vertices[vi + 2].pos[2] + b.vertices[vi + 3].pos[2]);

            if (cx >= 0.9f && cx <= 2.1f && cz >= 0.9f && cz <= 2.1f && tid.find("steve") != std::string::npos) {
                const float umin = std::min({v0.uv[0], b.vertices[vi + 1].uv[0], b.vertices[vi + 2].uv[0], b.vertices[vi + 3].uv[0]});
                const float umax = std::max({v0.uv[0], b.vertices[vi + 1].uv[0], b.vertices[vi + 2].uv[0], b.vertices[vi + 3].uv[0]});
                if (std::fabs(umin - 8.0f / 64.0f) < 1e-3f && std::fabs(umax - 16.0f / 64.0f) < 1e-3f &&
                    v0.normal[2] < -0.9f) {
                    found_north_head_face = true;
                }
            }
            if (cx >= 3.9f && cx <= 5.1f && cz >= 0.9f && cz <= 2.1f && tid.find("decorated_pot_side") != std::string::npos) {
                saw_pot_side = true;
                for (int k = 0; k < 4; ++k) {
                    const float u = b.vertices[vi + static_cast<std::size_t>(k)].uv[0];
                    if (u < (1.0f / 16.0f) - 1e-4f || u > (15.0f / 16.0f) + 1e-4f) {
                        pot_side_uv_in_bounds = false;
                    }
                }
            }
            if (cx >= 6.9f && cx <= 8.1f && cz >= 0.9f && cz <= 2.1f && tid.find("signs/hanging/oak") != std::string::npos &&
                b.bucket == mmep::assets::AlphaClass::Cutout &&
                cy >= 10.0f / 16.0f && cy <= 15.0f / 16.0f) {
                saw_hanging_chain = true;
            }
            if (cx >= 9.9f && cx <= 11.1f && cz >= 1.9f && cz <= 2.1f && tid.find("bed/red") != std::string::npos &&
                v0.normal[2] > 0.9f && cy > 3.0f / 16.0f) {
                saw_isolated_bed_south_cap = true;
            }
            if (cx >= 13.95f && cx <= 14.1f && cz >= 0.9f && cz <= 2.1f && tid.find("chest/normal_right") != std::string::npos &&
                v0.normal[0] > 0.9f) {
                saw_isolated_chest_east_cap = true;
            }
            if (cx >= 0.9f && cx <= 2.1f && cz >= 5.9f && cz <= 7.1f && v0.normal[2] < -0.9f) {
                table_north_zs.push_back(cz);
            }
        }
    }

    CHECK(found_north_head_face);
    CHECK(saw_pot_side);
    CHECK(pot_side_uv_in_bounds);
    CHECK(saw_hanging_chain);
    CHECK(saw_isolated_bed_south_cap);
    CHECK(saw_isolated_chest_east_cap);
    REQUIRE(table_north_zs.size() == 2);
    CHECK(std::fabs(table_north_zs[0] - table_north_zs[1]) >= 0.0005f);
}

TEST_CASE("Batch 14: Blender export CPU-composites grass_block side + overlay into 1 single Opaque quad (0% Z-fighting)",
          "[batch14][mesher][export]") {
    ScopedTempDir tmp("batch14_grass_comp");
    // Opaque brown dirt side (16x16)
    write_bytes(tmp.path / "assets/minecraft/textures/block/grass_block_side.png",
                make_solid_png(16, 16, 130, 90, 60));
    // Cutout grayscale overlay: top half white (a=255), bottom half transparent (a=0)
    {
        std::vector<std::uint8_t> ov(16ULL * 16ULL * 4ULL, 0U);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 16; ++x) {
                const std::size_t idx = (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
                ov[idx + 0] = 255U;
                ov[idx + 1] = 255U;
                ov[idx + 2] = 255U;
                ov[idx + 3] = 255U;
            }
        }
        write_bytes(tmp.path / "assets/minecraft/textures/block/grass_block_side_overlay.png",
                    encode_rgba_png(16, 16, ov));
    }
    write_bytes(tmp.path / "assets/minecraft/textures/block/grass_block_top.png",
                make_solid_png(16, 16, 200, 200, 200));
    write_bytes(tmp.path / "assets/minecraft/textures/block/dirt.png",
                make_solid_png(16, 16, 130, 90, 60));
    write_bytes(tmp.path / "assets/minecraft/textures/colormap/grass.png",
                make_solid_png(256, 256, 80, 180, 60));
    write_text(tmp.path / "assets/minecraft/blockstates/grass_block.json",
               R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})");
    write_text(tmp.path / "assets/minecraft/models/block/grass_block.json", R"({
        "textures": {
            "bottom": "minecraft:block/dirt",
            "top": "minecraft:block/grass_block_top",
            "side": "minecraft:block/grass_block_side",
            "overlay": "minecraft:block/grass_block_side_overlay"
        },
        "elements": [
            { "from": [0, 0, 0], "to": [16, 16, 16], "faces": {
                "down":  { "uv": [0, 0, 16, 16], "texture": "#bottom", "cullface": "down" },
                "up":    { "uv": [0, 0, 16, 16], "texture": "#top",    "cullface": "up", "tintindex": 0 },
                "north": { "uv": [0, 0, 16, 16], "texture": "#side",   "cullface": "north" },
                "south": { "uv": [0, 0, 16, 16], "texture": "#side",   "cullface": "south" },
                "west":  { "uv": [0, 0, 16, 16], "texture": "#side",   "cullface": "west" },
                "east":  { "uv": [0, 0, 16, 16], "texture": "#side",   "cullface": "east" }
            }},
            { "from": [0, 0, 0], "to": [16, 16, 16], "faces": {
                "north": { "uv": [0, 0, 16, 16], "texture": "#overlay", "tintindex": 0, "cullface": "north" },
                "south": { "uv": [0, 0, 16, 16], "texture": "#overlay", "tintindex": 0, "cullface": "south" },
                "west":  { "uv": [0, 0, 16, 16], "texture": "#overlay", "tintindex": 0, "cullface": "west" },
                "east":  { "uv": [0, 0, 16, 16], "texture": "#overlay", "tintindex": 0, "cullface": "east" }
            }}
        ]
    })");

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source({"pack", "Pack", mmep::assets::SourceLayer::VanillaBase, tmp.path, true, 0}).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    const auto wdir = tmp.path / "world";
    std::filesystem::create_directories(wdir / "region");
    {
        mmep::nbt::NbtCompound data;
        data.entries["LevelName"] = mmep::nbt::NbtTag(std::string("Batch14Grass"));
        data.entries["DataVersion"] = mmep::nbt::NbtTag(std::int32_t{3465});
        mmep::nbt::NbtCompound root;
        root.entries["Data"] = mmep::nbt::NbtTag(std::move(data));
        mmep::nbt::WriteOptions nwo{};
        nwo.compression = mmep::nbt::CompressionKind::Gzip;
        auto nbt_res = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))}, nwo);
        REQUIRE(nbt_res.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(wdir / "level.dat", nbt_res.value()).ok());

        mmep::world::BlockStateInterner b_int;
        mmep::world::BiomeInterner bm_int;
        mmep::world::ChunkData ch;
        ch.pos = {0, 0};
        ch.data_version = 3465;
        ch.set_block(2, 64, 2, b_int.intern_simple("minecraft:grass_block"));
        auto enc_res = mmep::world::encode_chunk_nbt(ch, b_int, bm_int);
        REQUIRE(enc_res.ok());
        auto wire_res = mmep::nbt::serialize_nbt(enc_res.value());
        REQUIRE(wire_res.ok());
        std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
        updates[{0, 0}] = mmep::world::RawChunkPayload{
            mmep::world::kChunkCompZlib, 1000, std::move(wire_res.value())};
        REQUIRE(mmep::world::write_region_chunks_atomic(
                    wdir / "region" / "r.0.0.mca", mmep::world::RegionPos{0, 0}, updates)
                    .ok());
    }

    mmep::world::WorldSessionOptions wopts{};
    wopts.safe_copy_mode = false;
    auto sess_res = mmep::world::WorldSession::open(wdir, "minecraft:overworld", wopts);
    REQUIRE(sess_res.ok());

    mmep::mesher::MeshOptions mopt;
    mopt.deduplicate_double_sided_faces = true; // Blender export mode!
    auto mesh_res = mmep::mesher::mesh_world_box(
        *sess_res.value(), models, textures, biomes, {0, 64, 0}, {4, 65, 4}, mopt);
    REQUIRE(mesh_res.ok());
    const auto& mr = mesh_res.value();

    // Must emit EXACTLY 6 quads total (1 bottom, 1 top, 4 composited Opaque sides — ZERO Cutout overlay quads!)
    std::size_t total_quads = 0;
    std::size_t cutout_quads = 0;
    std::string comp_tid;
    for (const auto& b : mr.batches) {
        const std::size_t q = b.indices.size() / 6;
        total_quads += q;
        if (b.bucket == mmep::assets::AlphaClass::Cutout) {
            cutout_quads += q;
        }
        const std::string& tid = mr.texture_ids[b.texture_index];
        if (tid.starts_with("mmep:ovcomp_")) {
            comp_tid = tid;
            CHECK(b.bucket == mmep::assets::AlphaClass::Opaque);
            CHECK(q == 4);
        }
    }
    CHECK(total_quads == 6);
    CHECK(cutout_quads == 0);
    REQUIRE(!comp_tid.empty());

    // Verify top pixel is biome-tinted green (80,180,60) and bottom pixel is brown dirt (130,90,60)
    auto comp_tex = textures.load_texture(comp_tid);
    REQUIRE(comp_tex.ok());
    const auto& px = comp_tex.value()->rgba_first_frame;
    REQUIRE(px.size() == 16ULL * 16ULL * 4ULL);
    // Row 0 (top grass fringe)
    CHECK(px[0] == 80);
    CHECK(px[1] == 180);
    CHECK(px[2] == 60);
    CHECK(px[3] == 255);
    // Row 12 (bottom dirt)
    const std::size_t bot = (12ULL * 16ULL + 0ULL) * 4ULL;
    CHECK(px[bot + 0] == 130);
    CHECK(px[bot + 1] == 90);
    CHECK(px[bot + 2] == 60);
    CHECK(px[bot + 3] == 255);
}
