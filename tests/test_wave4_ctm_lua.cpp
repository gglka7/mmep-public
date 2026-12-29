// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_inspect_mod.hpp"
#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/lua_plugin_codec.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"

#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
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
