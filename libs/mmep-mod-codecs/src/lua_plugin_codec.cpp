// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/lua_plugin_codec.hpp"
#include "codec_geom_helpers.hpp"
#include "ctm_helpers.hpp"

#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace mmep::mod_codecs {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kInv16 = 1.0f / 16.0f;
constexpr std::uint64_t kMaxRuntimeErrorsBeforeTrip = 16;
constexpr std::uint64_t kMaxLogMessagesPerPlugin = 8;
constexpr int kMaxNeighborOffset = 4;
constexpr int kMaxNbtDepth = 6;
constexpr int kMaxNbtEntries = 256;

constexpr const char* kActiveEmitRegistryKey = "mmep_active_emit_ctx";
constexpr const char* kPluginStatsRegistryKey = "mmep_plugin_stats_ptr";
constexpr const char* kPluginIdRegistryKey = "mmep_plugin_id_str";

struct VmSandboxState {
    std::size_t allocated_bytes = 0;
    std::size_t max_bytes = LuaPluginRegistry::kMaxVmMemoryBytes;
};

void* sandbox_lua_alloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize) noexcept {
    auto* st = static_cast<VmSandboxState*>(ud);
    const std::size_t old_bytes = (ptr != nullptr) ? osize : 0;
    if (nsize == 0) {
        if (ptr != nullptr) {
            std::free(ptr);
            if (st != nullptr) {
                st->allocated_bytes = (st->allocated_bytes >= old_bytes)
                    ? (st->allocated_bytes - old_bytes)
                    : 0;
            }
        }
        return nullptr;
    }
    if (st != nullptr && nsize > old_bytes) {
        const std::size_t delta = nsize - old_bytes;
        if (delta > st->max_bytes || st->allocated_bytes > st->max_bytes - delta) {
            return nullptr; // Hard OOM cap hit -> Lua raises LUA_ERRMEM cleanly
        }
    }
    void* new_ptr = std::realloc(ptr, nsize);
    if (new_ptr != nullptr && st != nullptr) {
        st->allocated_bytes = (st->allocated_bytes >= old_bytes)
            ? (st->allocated_bytes - old_bytes + nsize)
            : nsize;
    }
    return new_ptr;
}

void sandbox_instruction_hook(lua_State* L, lua_Debug* /*ar*/) {
    luaL_error(L, "MMEP Lua sandbox: instruction limit exceeded");
}

int sandbox_safe_print(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kPluginStatsRegistryKey);
    auto* stats = static_cast<LuaPluginRuntimeStats*>(lua_touserdata(L, -1));
    lua_pop(L, 1);

    if (stats != nullptr) {
        const auto count = stats->log_messages.fetch_add(1, std::memory_order_relaxed);
        if (count >= kMaxLogMessagesPerPlugin) {
            return 0;
        }
    }

    lua_getfield(L, LUA_REGISTRYINDEX, kPluginIdRegistryKey);
    const char* pid = lua_tostring(L, -1);
    const std::string plugin_id = pid ? pid : "lua";
    lua_pop(L, 1);

    const int n = std::min(lua_gettop(L), 16);
    std::string msg;
    for (int i = 1; i <= n; ++i) {
        if (i > 1) msg.push_back(' ');
        size_t len = 0;
        const char* s = luaL_tolstring(L, i, &len);
        if (s != nullptr) {
            const std::size_t take = std::min<std::size_t>(len, 256);
            msg.append(s, take);
        }
        lua_pop(L, 1);
        if (msg.size() > 512) {
            msg.resize(512);
            break;
        }
    }
    spdlog::info("[Lua plugin '{}'] {}", plugin_id, msg);
    return 0;
}

void open_safe_lua_libs(lua_State* L) {
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    lua_pop(L, 1);

    // Strip file/bytecode/GC functions from _G for strict sandbox isolation
    static constexpr const char* kBlockedGlobals[] = {
        "dofile", "loadfile", "load", "collectgarbage", "os", "io", "package", "debug", "coroutine"
    };
    for (const char* g : kBlockedGlobals) {
        lua_pushnil(L);
        lua_setglobal(L, g);
    }
    lua_pushcfunction(L, &sandbox_safe_print);
    lua_setglobal(L, "print");

    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    lua_pop(L, 1);

    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    lua_pushnil(L);
    lua_setfield(L, -2, "dump"); // Prevent bytecode serialization tricks
    lua_pop(L, 1);

    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop(L, 1);

    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 1);
}

struct ScopedLuaState {
    std::unique_ptr<VmSandboxState> sandbox = std::make_unique<VmSandboxState>();
    lua_State* L = nullptr;

    ScopedLuaState() = default;
    ~ScopedLuaState() { reset(); }
    ScopedLuaState(const ScopedLuaState&) = delete;
    ScopedLuaState& operator=(const ScopedLuaState&) = delete;
    ScopedLuaState(ScopedLuaState&& other) noexcept
        : sandbox(std::move(other.sandbox)), L(other.L) {
        other.L = nullptr;
    }
    ScopedLuaState& operator=(ScopedLuaState&& other) noexcept {
        if (this != &other) {
            reset();
            sandbox = std::move(other.sandbox);
            L = other.L;
            other.L = nullptr;
        }
        return *this;
    }

    bool init(std::size_t max_mem = LuaPluginRegistry::kMaxVmMemoryBytes) {
        reset();
        if (!sandbox) sandbox = std::make_unique<VmSandboxState>();
        sandbox->allocated_bytes = 0;
        sandbox->max_bytes = max_mem;
        L = lua_newstate(&sandbox_lua_alloc, sandbox.get());
        if (L == nullptr) {
            return false;
        }
        open_safe_lua_libs(L);
        return true;
    }

    void reset() noexcept {
        if (L != nullptr) {
            lua_close(L);
            L = nullptr;
        }
    }
};

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : static_cast<char>(ch));
    }
    return out;
}

std::string normalize_res_id(std::string_view raw) {
    if (raw.empty()) return {};
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    return "minecraft:" + std::string(raw);
}

std::optional<assets::Direction> parse_dir_name(std::string_view s) noexcept {
    const std::string low = to_lower_ascii(s);
    if (low == "down"  || low == "bottom") return assets::Direction::Down;
    if (low == "up"    || low == "top")    return assets::Direction::Up;
    if (low == "north")                    return assets::Direction::North;
    if (low == "south")                    return assets::Direction::South;
    if (low == "west")                     return assets::Direction::West;
    if (low == "east")                     return assets::Direction::East;
    return std::nullopt;
}

std::optional<assets::AlphaClass> parse_alpha_name(std::string_view s) noexcept {
    const std::string low = to_lower_ascii(s);
    if (low == "opaque" || low == "solid") return assets::AlphaClass::Opaque;
    if (low == "cutout" || low == "cutout_mipped") return assets::AlphaClass::Cutout;
    if (low == "translucent" || low == "blend") return assets::AlphaClass::Translucent;
    return std::nullopt;
}

bool parse_hex_color(std::string_view sv, std::array<std::uint8_t, 4>& out_rgba) noexcept {
    if (sv.size() == 7 && sv[0] == '#') {
        unsigned r = 0, g = 0, b = 0;
        if (std::sscanf(sv.data() + 1, "%02x%02x%02x", &r, &g, &b) == 3) {
            out_rgba = {static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b), 255};
            return true;
        }
    }
    return false;
}

struct ActiveEmitCall {
    const ModCodecContext* ctx = nullptr;
    ModQuadEmitter* out = nullptr;
    std::size_t emitted_quads = 0;
    std::optional<assets::AlphaClass> block_alpha_ov;
    bool callback_failed = false;
    std::string callback_error;

    void emit(const ModQuad& q) {
        if (out == nullptr || emitted_quads >= LuaPluginRegistry::kMaxQuadsPerBlock) {
            return;
        }
        // Reject NaN/Inf vertices or degenerate zero-area quads
        for (const auto& c : q.corners) {
            if (!std::isfinite(c[0]) || !std::isfinite(c[1]) || !std::isfinite(c[2])) {
                return;
            }
        }
        const detail::Vec3 e1{
            q.corners[1][0] - q.corners[0][0],
            q.corners[1][1] - q.corners[0][1],
            q.corners[1][2] - q.corners[0][2],
        };
        const detail::Vec3 e2{
            q.corners[2][0] - q.corners[0][0],
            q.corners[2][1] - q.corners[0][1],
            q.corners[2][2] - q.corners[0][2],
        };
        const float cx = e1[1] * e2[2] - e1[2] * e2[1];
        const float cy = e1[2] * e2[0] - e1[0] * e2[2];
        const float cz = e1[0] * e2[1] - e1[1] * e2[0];
        if (cx * cx + cy * cy + cz * cz < 1e-10f) {
            return;
        }
        out->emit_quad(q);
        ++emitted_quads;
    }
};

ActiveEmitCall* get_active_emit(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kActiveEmitRegistryKey);
    auto* call = static_cast<ActiveEmitCall*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return call;
}

float read_finite_float(lua_State* L, int idx, float def) noexcept {
    if (lua_isnumber(L, idx)) {
        const double v = static_cast<double>(lua_tonumber(L, idx));
        if (std::isfinite(v) && std::fabs(v) <= 1e6) {
            return static_cast<float>(v);
        }
    }
    return def;
}

bool read_vec3(lua_State* L, int idx, std::array<float, 3>& out) {
    const int abs_idx = lua_absindex(L, idx);
    if (!lua_istable(L, abs_idx)) return false;
    for (int i = 0; i < 3; ++i) {
        lua_geti(L, abs_idx, i + 1);
        out[static_cast<std::size_t>(i)] = read_finite_float(L, -1, 0.0f);
        lua_pop(L, 1);
    }
    return true;
}

std::string get_opt_string(lua_State* L, int tbl_idx, const char* key, std::string_view def = {}) {
    if (!lua_istable(L, tbl_idx)) return std::string(def);
    lua_getfield(L, tbl_idx, key);
    std::string out(def);
    if (lua_isstring(L, -1)) {
        size_t len = 0;
        const char* s = lua_tolstring(L, -1, &len);
        if (s != nullptr) out.assign(s, len);
    }
    lua_pop(L, 1);
    return out;
}

bool get_opt_bool(lua_State* L, int tbl_idx, const char* key, bool def) {
    if (!lua_istable(L, tbl_idx)) return def;
    lua_getfield(L, tbl_idx, key);
    bool res = def;
    if (lua_isboolean(L, -1)) {
        res = (lua_toboolean(L, -1) != 0);
    }
    lua_pop(L, 1);
    return res;
}

int get_opt_int(lua_State* L, int tbl_idx, const char* key, int def) {
    if (!lua_istable(L, tbl_idx)) return def;
    lua_getfield(L, tbl_idx, key);
    int res = def;
    if (lua_isnumber(L, -1)) {
        const double d = static_cast<double>(lua_tonumber(L, -1));
        if (std::isfinite(d)) {
            res = static_cast<int>(std::clamp(d, -1e6, 1e6));
        }
    }
    lua_pop(L, 1);
    return res;
}

struct LuaQuadStyle {
    std::array<std::uint8_t, 4> color = {255, 255, 255, 255};
    std::optional<assets::AlphaClass> alpha;
    std::uint8_t emissive = 0;
    std::array<float, 3> rotation_deg = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> origin16 = {8.0f, 8.0f, 8.0f};
    std::optional<std::array<float, 4>> uv16;
    int uv_rot = 0;
    bool cull = false;
};

LuaQuadStyle parse_quad_style(lua_State* L, int opts_idx, const ActiveEmitCall& call, bool default_cull) {
    LuaQuadStyle st{};
    st.alpha = call.block_alpha_ov;
    st.cull = default_cull;
    if (!lua_istable(L, opts_idx)) {
        return st;
    }
    const int abs_idx = lua_absindex(L, opts_idx);
    st.cull = get_opt_bool(L, abs_idx, "cull", default_cull);
    st.emissive = static_cast<std::uint8_t>(std::clamp(get_opt_int(L, abs_idx, "emissive", 0), 0, 15));
    st.uv_rot = get_opt_int(L, abs_idx, "uv_rot", 0);

    const std::string alpha_s = get_opt_string(L, abs_idx, "alpha");
    if (!alpha_s.empty()) {
        if (auto a = parse_alpha_name(alpha_s)) st.alpha = a;
    }

    lua_getfield(L, abs_idx, "tint");
    if (lua_isstring(L, -1)) {
        const std::string ts = lua_tostring(L, -1);
        const std::string low = to_lower_ascii(ts);
        if (low == "grass" && call.ctx != nullptr) {
            st.color = call.ctx->sample_biome_tint(assets::BlockTintKind::Grass);
        } else if (low == "foliage" && call.ctx != nullptr) {
            st.color = call.ctx->sample_biome_tint(assets::BlockTintKind::Foliage);
        } else if (low == "water" && call.ctx != nullptr) {
            st.color = call.ctx->sample_biome_tint(assets::BlockTintKind::Water);
        } else {
            (void)parse_hex_color(ts, st.color);
        }
    } else if (lua_istable(L, -1)) {
        std::array<float, 3> rgb{255.0f, 255.0f, 255.0f};
        if (read_vec3(L, -1, rgb)) {
            st.color = {
                static_cast<std::uint8_t>(std::clamp(rgb[0], 0.0f, 255.0f)),
                static_cast<std::uint8_t>(std::clamp(rgb[1], 0.0f, 255.0f)),
                static_cast<std::uint8_t>(std::clamp(rgb[2], 0.0f, 255.0f)),
                255
            };
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "origin");
    if (lua_istable(L, -1)) {
        (void)read_vec3(L, -1, st.origin16);
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "rotation_deg");
    if (lua_isnumber(L, -1)) {
        st.rotation_deg = {0.0f, read_finite_float(L, -1, 0.0f), 0.0f};
    } else if (lua_istable(L, -1)) {
        (void)read_vec3(L, -1, st.rotation_deg);
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "uv");
    if (lua_istable(L, -1)) {
        std::array<float, 4> uv{0.0f, 0.0f, 16.0f, 16.0f};
        for (int i = 0; i < 4; ++i) {
            lua_geti(L, -1, i + 1);
            uv[static_cast<std::size_t>(i)] = read_finite_float(L, -1, (i >= 2) ? 16.0f : 0.0f);
            lua_pop(L, 1);
        }
        st.uv16 = uv;
    }
    lua_pop(L, 1);

    return st;
}

detail::Vec3 apply_style_rotation(detail::Vec3 p, const LuaQuadStyle& st) noexcept {
    const detail::Vec3 pivot{st.origin16[0] * kInv16, st.origin16[1] * kInv16, st.origin16[2] * kInv16};
    if (std::fabs(st.rotation_deg[0]) > 1e-4f) p = detail::rotate_around_axis_deg(p, pivot, 'x', st.rotation_deg[0]);
    if (std::fabs(st.rotation_deg[1]) > 1e-4f) p = detail::rotate_around_axis_deg(p, pivot, 'y', st.rotation_deg[1]);
    if (std::fabs(st.rotation_deg[2]) > 1e-4f) p = detail::rotate_around_axis_deg(p, pivot, 'z', st.rotation_deg[2]);
    return p;
}

std::string resolve_lua_tex(const ModCodecContext& ctx, std::string_view raw) {
    if (raw.empty()) return "mmep:solid_fallback";
    std::string id = normalize_res_id(raw);
    if (ctx.adapters != nullptr) {
        if (auto at = ctx.adapters->find_texture_alias(id)) {
            id = std::string(*at);
        }
    }
    return id;
}

// Evaluates connectivity for `emit_face_ctm` / `emit_cube_ctm` supporting:
//  - default: same block_id
//  - `opts.connect_to`: array of exact IDs or `prefix*` patterns
//  - `opts.connect_fn(dx, dy, dz)`: custom Lua predicate
bool check_ctm_neighbor(
    lua_State* L,
    int opts_idx,
    ActiveEmitCall& call,
    std::int32_t dx,
    std::int32_t dy,
    std::int32_t dz,
    const std::vector<std::string>& connect_list,
    bool has_connect_list,
    int connect_fn_idx) {
    if (call.callback_failed || call.ctx == nullptr) {
        return false;
    }
    const auto& ctx = *call.ctx;
    if (connect_fn_idx > 0) {
        lua_pushvalue(L, connect_fn_idx);
        lua_pushinteger(L, dx);
        lua_pushinteger(L, dy);
        lua_pushinteger(L, dz);
        if (lua_pcall(L, 3, 1, 0) == LUA_OK) {
            const bool res = (lua_toboolean(L, -1) != 0);
            lua_pop(L, 1);
            return res;
        }
        const char* err = lua_tostring(L, -1);
        call.callback_failed = true;
        call.callback_error = err ? err : "Lua connect_fn error";
        lua_pop(L, 1);
        return false;
    }
    (void)opts_idx;
    const auto nsid = ctx.get_block(ctx.pos.x + dx, ctx.pos.y + dy, ctx.pos.z + dz);
    if (nsid == world::kAirStateId || ctx.block_interner == nullptr || nsid >= ctx.block_interner->size()) {
        return false;
    }
    const std::string_view nid = ctx.block_interner->get(nsid).id;
    if (!has_connect_list) {
        return ctx.state != nullptr && nid == ctx.state->id;
    }
    for (const auto& pat : connect_list) {
        if (!pat.empty() && pat.back() == '*') {
            const std::string_view pfx(pat.data(), pat.size() - 1);
            if (nid.starts_with(pfx)) return true;
        } else if (nid == pat) {
            return true;
        }
    }
    return false;
}

bool emit_single_ctm_face(
    lua_State* L,
    int opts_idx,
    assets::Direction dir,
    const detail::Vec3& lo,
    const detail::Vec3& hi,
    ActiveEmitCall& call) {
    if (call.ctx == nullptr || call.ctx->textures == nullptr || !lua_istable(L, opts_idx)) {
        return false;
    }
    const auto& ctx = *call.ctx;
    const int abs_idx = lua_absindex(L, opts_idx);
    const LuaQuadStyle style = parse_quad_style(L, abs_idx, call, true);
    const auto off = detail::dir_offset(dir);

    if (style.cull && ctx.face_culling) {
        if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
            return true;
        }
        const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
        if (nsid != world::kAirStateId) {
            const bool n_opaque = ctx.is_full_opaque_neighbor(nsid);
            const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
            const bool same_non_opaque =
                (nsid == self_sid) && style.alpha.has_value() && *style.alpha != assets::AlphaClass::Opaque;
            if (n_opaque || same_non_opaque) {
                return true;
            }
        }
    }

    const std::string mode = to_lower_ascii(get_opt_string(L, abs_idx, "mode", "single"));
    const std::string tex_raw = get_opt_string(L, abs_idx, "texture");
    const std::string sheet_raw = get_opt_string(L, abs_idx, "sheet");
    const std::string base_tex = resolve_lua_tex(ctx, !tex_raw.empty() ? tex_raw : sheet_raw);
    const std::string sheet_tex = resolve_lua_tex(ctx, !sheet_raw.empty() ? sheet_raw : tex_raw);

    std::vector<std::string> connect_list;
    bool has_connect_list = false;
    lua_getfield(L, abs_idx, "connect_to");
    if (lua_istable(L, -1)) {
        has_connect_list = true;
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= std::min<lua_Integer>(n, 64); ++i) {
            lua_geti(L, -1, i);
            if (lua_isstring(L, -1)) {
                connect_list.push_back(normalize_res_id(lua_tostring(L, -1)));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    int connect_fn_idx = 0;
    lua_getfield(L, abs_idx, "connect_fn");
    if (lua_isfunction(L, -1)) {
        connect_fn_idx = lua_gettop(L);
    } else {
        lua_pop(L, 1);
    }

    auto sample_nb = [&]() -> detail::Neighbor8 {
        return detail::sample_neighbor8(
            ctx.pos.x, ctx.pos.y, ctx.pos.z, dir,
            [&](std::int32_t nx, std::int32_t ny, std::int32_t nz) {
                return check_ctm_neighbor(
                    L, abs_idx, call,
                    nx - ctx.pos.x, ny - ctx.pos.y, nz - ctx.pos.z,
                    connect_list, has_connect_list, connect_fn_idx);
            });
    };

    std::string chosen_tex = base_tex;
    if (mode == "ctm47" || mode == "fusion_8x8") {
        const auto nb = sample_nb();
        const auto [tx, ty] = detail::fusion_full_8x8_tile(detail::canonical_ctm_mask8(nb));
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, 8, 8, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "create_8x8") {
        const auto nb = sample_nb();
        const auto [tx, ty] = detail::create_omni_8x8_tile(detail::canonical_ctm_mask8(nb));
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, 8, 8, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "create_4x4" || mode == "rect_4x4") {
        const auto nb = sample_nb();
        const auto [tx, ty] = detail::create_rect_4x4_tile(nb);
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, 4, 4, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "create_2x2_h") {
        const auto nb = sample_nb();
        const auto [tx, ty] = detail::create_horiz_2x2_tile(nb);
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, 2, 2, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "create_2x2_v") {
        const auto nb = sample_nb();
        const auto [tx, ty] = detail::create_vert_2x2_tile(nb);
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, 2, 2, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "pieced_5x1") {
        const auto nb = sample_nb();
        const std::uint8_t m8 = detail::canonical_ctm_mask8(nb);
        const auto qt = detail::select_quadrant_tiles(nb, true);
        char tag[16];
        std::snprintf(tag, sizeof(tag), "lp%02x", static_cast<unsigned>(m8));
        if (auto r = ctx.textures->load_quadrant_tile(base_tex, sheet_tex, 5, 1, qt, tag)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "ctm_2x2") {
        const auto nb = sample_nb();
        const std::uint8_t m8 = detail::canonical_ctm_mask8(nb);
        if (m8 != 0) {
            const auto qt = detail::select_quadrant_tiles(nb, false);
            char tag[16];
            std::snprintf(tag, sizeof(tag), "lc%02x", static_cast<unsigned>(m8));
            if (auto r = ctx.textures->load_quadrant_tile(base_tex, sheet_tex, 2, 2, qt, tag)) {
                chosen_tex = r.value()->id;
            }
        }
    } else if (mode == "athena_5") {
        std::array<std::string, 5> atex{base_tex, base_tex, base_tex, base_tex, base_tex};
        lua_getfield(L, abs_idx, "textures");
        const int tsrc = lua_istable(L, -1) ? lua_gettop(L) : abs_idx;
        const std::string t_empty = get_opt_string(L, tsrc, "empty");
        const std::string t_center = get_opt_string(L, tsrc, "center");
        const std::string t_horiz = get_opt_string(L, tsrc, "horizontal");
        const std::string t_vert = get_opt_string(L, tsrc, "vertical");
        const std::string t_part = get_opt_string(L, tsrc, "particle");
        lua_pop(L, 1);
        if (!t_empty.empty())  atex[0] = resolve_lua_tex(ctx, t_empty);
        if (!t_center.empty()) atex[1] = resolve_lua_tex(ctx, t_center); else atex[1] = atex[0];
        if (!t_horiz.empty())  atex[2] = resolve_lua_tex(ctx, t_horiz);  else atex[2] = atex[0];
        if (!t_vert.empty())   atex[3] = resolve_lua_tex(ctx, t_vert);   else atex[3] = atex[0];
        if (!t_part.empty())   atex[4] = resolve_lua_tex(ctx, t_part);   else atex[4] = atex[0];

        const auto nb = sample_nb();
        const std::uint8_t m8 = detail::canonical_ctm_mask8(nb);
        const auto qidx = detail::select_athena_quadrants(nb);
        char tag[16];
        std::snprintf(tag, sizeof(tag), "la%02x", static_cast<unsigned>(m8));
        if (auto r = ctx.textures->load_multi_quadrant_tile(
                {atex[static_cast<std::size_t>(qidx[0])],
                 atex[static_cast<std::size_t>(qidx[1])],
                 atex[static_cast<std::size_t>(qidx[2])],
                 atex[static_cast<std::size_t>(qidx[3])]},
                tag)) {
            chosen_tex = r.value()->id;
        }
    } else if (mode == "grid") {
        const int cols = std::clamp(get_opt_int(L, abs_idx, "cols", 1), 1, 64);
        const int rows = std::clamp(get_opt_int(L, abs_idx, "rows", 1), 1, 64);
        const int tx = std::clamp(get_opt_int(L, abs_idx, "tx", 0), 0, cols - 1);
        const int ty = std::clamp(get_opt_int(L, abs_idx, "ty", 0), 0, rows - 1);
        if (auto r = ctx.textures->load_grid_tile(sheet_tex, cols, rows, tx, ty)) {
            chosen_tex = r.value()->id;
        }
    }

    if (connect_fn_idx > 0) {
        lua_pop(L, 1);
    }

    if (!detail::box_face_is_non_degenerate(lo, hi, dir)) {
        return true;
    }
    auto corners = detail::build_box_face_corners(lo, hi, dir);
    for (auto& p : corners) {
        p = apply_style_rotation(p, style);
        p[0] += ctx.local_base[0];
        p[1] += ctx.local_base[1];
        p[2] += ctx.local_base[2];
    }

    ModQuad q{};
    q.texture_id = std::move(chosen_tex);
    q.alpha_override = style.alpha;
    q.corners = corners;
    q.normal = detail::compute_quad_normal(corners);
    q.uvs = style.uv16.has_value()
        ? detail::build_model_face_uvs(*style.uv16, style.uv_rot)
        : (style.uv_rot != 0
               ? detail::build_model_face_uvs({0.0f, 0.0f, 16.0f, 16.0f}, style.uv_rot)
               : detail::build_box_face_uvs(lo, hi, dir));
    q.color = style.color;
    q.emissive = style.emissive;
    call.emit(q);
    return true;
}

// --- Lua ctx API callbacks ---

int lua_ctx_neighbor(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;
    const int dx = std::clamp(static_cast<int>(luaL_checkinteger(L, 1)), -kMaxNeighborOffset, kMaxNeighborOffset);
    const int dy = std::clamp(static_cast<int>(luaL_checkinteger(L, 2)), -kMaxNeighborOffset, kMaxNeighborOffset);
    const int dz = std::clamp(static_cast<int>(luaL_checkinteger(L, 3)), -kMaxNeighborOffset, kMaxNeighborOffset);

    const auto& ctx = *call->ctx;
    const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
    const auto nsid = ctx.get_block(ctx.pos.x + dx, ctx.pos.y + dy, ctx.pos.z + dz);

    lua_createtable(L, 0, 5);
    std::string nid = "minecraft:air";
    const world::BlockState* nst = nullptr;
    if (nsid != world::kAirStateId && ctx.block_interner != nullptr && nsid < ctx.block_interner->size()) {
        nst = &ctx.block_interner->get(nsid);
        nid = nst->id;
    }
    lua_pushlstring(L, nid.data(), nid.size());
    lua_setfield(L, -2, "id");

    lua_pushboolean(L, ctx.state != nullptr && nid == ctx.state->id);
    lua_setfield(L, -2, "same_id");

    lua_pushboolean(L, nsid != world::kAirStateId && nsid == self_sid);
    lua_setfield(L, -2, "same_state");

    lua_pushboolean(L, nsid != world::kAirStateId && ctx.is_full_opaque_neighbor(nsid));
    lua_setfield(L, -2, "opaque");

    lua_createtable(L, 0, nst ? static_cast<int>(nst->properties.size()) : 0);
    if (nst != nullptr) {
        for (const auto& [k, v] : nst->properties) {
            lua_pushlstring(L, v.data(), v.size());
            lua_setfield(L, -2, k.c_str());
        }
    }
    lua_setfield(L, -2, "props");
    return 1;
}

int lua_ctx_has_texture(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr || call->ctx->textures == nullptr) {
        lua_pushboolean(L, 0);
        return 1;
    }
    size_t len = 0;
    const char* s = luaL_checklstring(L, 1, &len);
    const std::string tid = resolve_lua_tex(*call->ctx, std::string_view(s, len));
    lua_pushboolean(L, call->ctx->textures->load_texture(tid).ok() ? 1 : 0);
    return 1;
}

int lua_ctx_emit_box(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;

    std::array<float, 3> f16{0.0f, 0.0f, 0.0f};
    std::array<float, 3> t16{16.0f, 16.0f, 16.0f};
    if (!read_vec3(L, 1, f16) || !read_vec3(L, 2, t16)) {
        return 0;
    }
    const detail::Vec3 lo{
        std::min(f16[0], t16[0]) * kInv16,
        std::min(f16[1], t16[1]) * kInv16,
        std::min(f16[2], t16[2]) * kInv16,
    };
    const detail::Vec3 hi{
        std::max(f16[0], t16[0]) * kInv16,
        std::max(f16[1], t16[1]) * kInv16,
        std::max(f16[2], t16[2]) * kInv16,
    };

    const bool has_opts = lua_istable(L, 3);
    const LuaQuadStyle style = parse_quad_style(L, 3, *call, false);
    const std::string def_tex = resolve_lua_tex(*call->ctx, get_opt_string(L, 3, "texture"));

    std::array<std::string, 6> face_tex{def_tex, def_tex, def_tex, def_tex, def_tex, def_tex};
    if (has_opts) {
        lua_getfield(L, 3, "faces");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                    if (auto d = parse_dir_name(lua_tostring(L, -2))) {
                        face_tex[static_cast<std::size_t>(*d)] = resolve_lua_tex(*call->ctx, lua_tostring(L, -1));
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    const auto& ctx = *call->ctx;
    for (int di = 0; di < 6; ++di) {
        const auto dir = static_cast<assets::Direction>(di);
        if (!detail::box_face_is_non_degenerate(lo, hi, dir)) continue;
        const auto off = detail::dir_offset(dir);
        if (style.cull && ctx.face_culling) {
            if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) continue;
            const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
            if (nsid != world::kAirStateId && ctx.is_full_opaque_neighbor(nsid)) continue;
        }
        auto corners = detail::build_box_face_corners(lo, hi, dir);
        for (auto& p : corners) {
            p = apply_style_rotation(p, style);
            p[0] += ctx.local_base[0];
            p[1] += ctx.local_base[1];
            p[2] += ctx.local_base[2];
        }
        ModQuad q{};
        q.texture_id = face_tex[static_cast<std::size_t>(di)];
        q.alpha_override = style.alpha;
        q.corners = corners;
        q.normal = detail::compute_quad_normal(corners);
        q.uvs = style.uv16.has_value()
            ? detail::build_model_face_uvs(*style.uv16, style.uv_rot)
            : detail::build_box_face_uvs(lo, hi, dir);
        q.color = style.color;
        q.emissive = style.emissive;
        call->emit(q);
    }
    return 0;
}

int lua_ctx_emit_quad(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;
    if (!lua_istable(L, 1) || !lua_istable(L, 2) || !lua_isstring(L, 3)) {
        return 0;
    }

    const LuaQuadStyle style = parse_quad_style(L, 4, *call, false);
    std::array<detail::Vec3, 4> corners{};
    for (int i = 0; i < 4; ++i) {
        lua_geti(L, 1, i + 1);
        std::array<float, 3> pt{0.0f, 0.0f, 0.0f};
        const bool ok = read_vec3(L, -1, pt);
        lua_pop(L, 1);
        if (!ok) return 0;
        detail::Vec3 p{pt[0] * kInv16, pt[1] * kInv16, pt[2] * kInv16};
        p = apply_style_rotation(p, style);
        p[0] += call->ctx->local_base[0];
        p[1] += call->ctx->local_base[1];
        p[2] += call->ctx->local_base[2];
        corners[static_cast<std::size_t>(i)] = p;
    }

    std::array<detail::Vec2, 4> uvs{};
    for (int i = 0; i < 4; ++i) {
        lua_geti(L, 2, i + 1);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            return 0;
        }
        lua_geti(L, -1, 1);
        const float u = read_finite_float(L, -1, 0.0f);
        lua_pop(L, 1);
        lua_geti(L, -1, 2);
        const float v = read_finite_float(L, -1, 0.0f);
        lua_pop(L, 1);
        lua_pop(L, 1);
        uvs[static_cast<std::size_t>(i)] = {std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f)};
    }

    ModQuad q{};
    q.texture_id = resolve_lua_tex(*call->ctx, lua_tostring(L, 3));
    q.alpha_override = style.alpha;
    q.corners = corners;
    q.normal = detail::compute_quad_normal(corners);
    q.uvs = uvs;
    q.color = style.color;
    q.emissive = style.emissive;
    call->emit(q);
    return 0;
}

int lua_ctx_emit_cylinder(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;
    std::array<float, 3> center16{8.0f, 8.0f, 8.0f};
    if (!read_vec3(L, 1, center16)) return 0;
    const float r = std::clamp(read_finite_float(L, 2, 4.0f), 0.25f, 32.0f) * kInv16;
    const float h = std::clamp(read_finite_float(L, 3, 16.0f), 0.25f, 64.0f) * kInv16;
    int seg = std::clamp(static_cast<int>(luaL_optinteger(L, 5, 12)), 4, 24);
    seg = std::max(4, seg & ~1);
    const std::string axis_s = lua_isstring(L, 4) ? to_lower_ascii(lua_tostring(L, 4)) : "y";
    const char axis = (!axis_s.empty() && (axis_s[0] == 'x' || axis_s[0] == 'y' || axis_s[0] == 'z'))
        ? axis_s[0] : 'y';

    const LuaQuadStyle style = parse_quad_style(L, 6, *call, false);
    const std::string side_tex = resolve_lua_tex(*call->ctx, get_opt_string(L, 6, "texture"));
    const std::string cap_raw = get_opt_string(L, 6, "cap_texture");
    const std::string cap_tex = !cap_raw.empty() ? resolve_lua_tex(*call->ctx, cap_raw) : side_tex;

    const detail::Vec3 c{center16[0] * kInv16, center16[1] * kInv16, center16[2] * kInv16};
    const float hh = h * 0.5f;

    auto orient_pt = [&](float x, float y, float z) -> detail::Vec3 {
        detail::Vec3 p{x, y, z};
        if (axis == 'z') p = detail::rotate_around_axis_deg(p, c, 'x', 90.0f);
        else if (axis == 'x') p = detail::rotate_around_axis_deg(p, c, 'z', -90.0f);
        p = apply_style_rotation(p, style);
        p[0] += call->ctx->local_base[0];
        p[1] += call->ctx->local_base[1];
        p[2] += call->ctx->local_base[2];
        return p;
    };

    std::vector<detail::Vec3> ring_lo(static_cast<std::size_t>(seg));
    std::vector<detail::Vec3> ring_hi(static_cast<std::size_t>(seg));
    std::vector<detail::Vec2> cap_uv(static_cast<std::size_t>(seg));
    for (int i = 0; i < seg; ++i) {
        const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(seg);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        ring_lo[static_cast<std::size_t>(i)] = orient_pt(c[0] + r * ca, c[1] - hh, c[2] + r * sa);
        ring_hi[static_cast<std::size_t>(i)] = orient_pt(c[0] + r * ca, c[1] + hh, c[2] + r * sa);
        cap_uv[static_cast<std::size_t>(i)] = {
            std::clamp(0.5f + 0.5f * ca, 0.0f, 1.0f),
            std::clamp(0.5f + 0.5f * sa, 0.0f, 1.0f),
        };
    }

    auto emit_q = [&](const std::array<detail::Vec3, 4>& crn, const std::array<detail::Vec2, 4>& uvs, const std::string& t) {
        ModQuad q{};
        q.texture_id = t;
        q.alpha_override = style.alpha;
        q.corners = crn;
        q.normal = detail::compute_quad_normal(crn);
        q.uvs = uvs;
        q.color = style.color;
        q.emissive = style.emissive;
        call->emit(q);
    };

    for (int i = 0; i < seg; ++i) {
        const int nxt = (i + 1) % seg;
        const float u0 = static_cast<float>(i) / static_cast<float>(seg);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(seg);
        emit_q(
            {ring_hi[static_cast<std::size_t>(nxt)], ring_lo[static_cast<std::size_t>(nxt)],
             ring_lo[static_cast<std::size_t>(i)],   ring_hi[static_cast<std::size_t>(i)]},
            {{{u1, 0.0f}, {u1, 1.0f}, {u0, 1.0f}, {u0, 0.0f}}},
            side_tex);
    }
    auto emit_cap = [&](const std::vector<detail::Vec3>& ring, bool rev) {
        auto idx = [&](int k) -> std::size_t {
            return static_cast<std::size_t>(rev ? ((seg - k) % seg) : (k % seg));
        };
        const std::size_t i0 = idx(0);
        for (int k = 1; k + 2 < seg; k += 2) {
            emit_q({ring[i0], ring[idx(k)], ring[idx(k + 1)], ring[idx(k + 2)]},
                   {cap_uv[i0], cap_uv[idx(k)], cap_uv[idx(k + 1)], cap_uv[idx(k + 2)]},
                   cap_tex);
        }
    };
    emit_cap(ring_hi, true);
    emit_cap(ring_lo, false);
    return 0;
}

int lua_ctx_emit_sloped_roof(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;
    std::array<float, 3> f16{0.0f, 0.0f, 0.0f};
    std::array<float, 3> t16{16.0f, 16.0f, 16.0f};
    if (!read_vec3(L, 1, f16) || !read_vec3(L, 2, t16)) return 0;

    const LuaQuadStyle style = parse_quad_style(L, 3, *call, false);
    const std::string tex = resolve_lua_tex(*call->ctx, get_opt_string(L, 3, "texture"));

    const float x0 = std::min(f16[0], t16[0]) * kInv16;
    const float y0 = std::min(f16[1], t16[1]) * kInv16;
    const float z0 = std::min(f16[2], t16[2]) * kInv16;
    const float x1 = std::max(f16[0], t16[0]) * kInv16;
    const float y1 = std::max(f16[1], t16[1]) * kInv16;
    const float z1 = std::max(f16[2], t16[2]) * kInv16;
    if ((x1 - x0) < 1e-4f || (y1 - y0) < 1e-4f || (z1 - z0) < 1e-4f) return 0;

    auto xf = [&](detail::Vec3 p) -> detail::Vec3 {
        p = apply_style_rotation(p, style);
        p[0] += call->ctx->local_base[0];
        p[1] += call->ctx->local_base[1];
        p[2] += call->ctx->local_base[2];
        return p;
    };
    auto emit_q = [&](std::array<detail::Vec3, 4> crn, std::array<detail::Vec2, 4> uvs) {
        for (auto& p : crn) p = xf(p);
        ModQuad q{};
        q.texture_id = tex;
        q.alpha_override = style.alpha;
        q.corners = crn;
        q.normal = detail::compute_quad_normal(crn);
        q.uvs = uvs;
        q.color = style.color;
        q.emissive = style.emissive;
        call->emit(q);
    };

    const std::array<detail::Vec2, 4> kFullUv{{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    // Sloped top (rising toward -Z: high edge at (z0, y1), low edge at (z1, y0)), outward CCW
    emit_q({{{x0, y1, z0}, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z0}}}, kFullUv);
    // Bottom (-Y)
    emit_q({{{x0, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}}}, kFullUv);
    // Back vertical face (-Z)
    emit_q({{{x1, y1, z0}, {x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}}}, kFullUv);
    // West triangular gable (-X, degenerate quad with 4th vertex = 3rd? Use non-degenerate midpoint along slope!)
    const float ym = 0.5f * (y0 + y1);
    const float zm = 0.5f * (z0 + z1);
    emit_q({{{x0, y1, z0}, {x0, y0, z0}, {x0, y0, z1}, {x0, ym, zm}}},
           {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {0.5f, 0.5f}}});
    // East triangular gable (+X)
    emit_q({{{x1, ym, zm}, {x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}}},
           {{{0.5f, 0.5f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}});
    return 0;
}

int lua_ctx_emit_face_ctm(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr) return 0;
    const char* dir_str = luaL_checkstring(L, 1);
    auto dir = parse_dir_name(dir_str ? dir_str : "");
    if (!dir || !lua_istable(L, 2)) return 0;

    detail::Vec3 lo{0.0f, 0.0f, 0.0f};
    detail::Vec3 hi{1.0f, 1.0f, 1.0f};
    lua_getfield(L, 2, "from");
    if (lua_istable(L, -1)) {
        std::array<float, 3> v{};
        if (read_vec3(L, -1, v)) lo = {v[0] * kInv16, v[1] * kInv16, v[2] * kInv16};
    }
    lua_pop(L, 1);
    lua_getfield(L, 2, "to");
    if (lua_istable(L, -1)) {
        std::array<float, 3> v{};
        if (read_vec3(L, -1, v)) hi = {v[0] * kInv16, v[1] * kInv16, v[2] * kInv16};
    }
    lua_pop(L, 1);

    (void)emit_single_ctm_face(L, 2, *dir, lo, hi, *call);
    return 0;
}

int lua_ctx_emit_cube_ctm(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr || !lua_istable(L, 1)) return 0;

    detail::Vec3 lo{0.0f, 0.0f, 0.0f};
    detail::Vec3 hi{1.0f, 1.0f, 1.0f};
    lua_getfield(L, 1, "from");
    if (lua_istable(L, -1)) {
        std::array<float, 3> v{};
        if (read_vec3(L, -1, v)) lo = {v[0] * kInv16, v[1] * kInv16, v[2] * kInv16};
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "to");
    if (lua_istable(L, -1)) {
        std::array<float, 3> v{};
        if (read_vec3(L, -1, v)) hi = {v[0] * kInv16, v[1] * kInv16, v[2] * kInv16};
    }
    lua_pop(L, 1);

    static constexpr std::array<const char*, 6> kDirNames{"down", "up", "north", "south", "east", "west"};
    static constexpr std::array<assets::Direction, 6> kDirs{
        assets::Direction::Down, assets::Direction::Up,
        assets::Direction::North, assets::Direction::South,
        assets::Direction::East, assets::Direction::West,
    };

    lua_getfield(L, 1, "faces");
    const bool has_faces_tbl = lua_istable(L, -1);
    const int faces_idx = lua_gettop(L);

    for (std::size_t i = 0; i < 6; ++i) {
        int face_opts_idx = 1;
        bool pushed_temp = false;
        if (has_faces_tbl) {
            lua_getfield(L, faces_idx, kDirNames[i]);
            if (lua_istable(L, -1)) {
                face_opts_idx = lua_gettop(L);
                pushed_temp = true;
            } else if (lua_isstring(L, -1)) {
                // Shorthand: faces = { up = "mod:block/top" } -> single-texture face preserving cube cull/alpha/tint
                const std::string ftex = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_createtable(L, 0, 6);
                lua_pushstring(L, "single");
                lua_setfield(L, -2, "mode");
                lua_pushlstring(L, ftex.data(), ftex.size());
                lua_setfield(L, -2, "texture");
                lua_getfield(L, 1, "cull");   lua_setfield(L, -2, "cull");
                lua_getfield(L, 1, "alpha");  lua_setfield(L, -2, "alpha");
                lua_getfield(L, 1, "tint");   lua_setfield(L, -2, "tint");
                lua_getfield(L, 1, "emissive"); lua_setfield(L, -2, "emissive");
                face_opts_idx = lua_gettop(L);
                pushed_temp = true;
            } else {
                lua_pop(L, 1);
            }
        }
        (void)emit_single_ctm_face(L, face_opts_idx, kDirs[i], lo, hi, *call);
        if (pushed_temp) {
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1); // pop faces field
    return 0;
}

int lua_ctx_emit_model(lua_State* L) {
    auto* call = get_active_emit(L);
    if (call == nullptr || call->ctx == nullptr || call->ctx->appearance == nullptr ||
        call->ctx->state == nullptr) {
        return 0;
    }
    const auto& ctx = *call->ctx;
    const LuaQuadStyle style = parse_quad_style(L, 1, *call, true);

    std::unordered_map<std::string, std::string> overrides;
    std::string wildcard_tex;
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "texture_overrides");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                    const std::string k = lua_tostring(L, -2);
                    const std::string v = resolve_lua_tex(ctx, lua_tostring(L, -1));
                    if (k == "*") wildcard_tex = v;
                    else overrides[normalize_res_id(k)] = v;
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    const auto tint_kind = assets::classify_block_tint(ctx.state->id);
    for (const auto& part : ctx.appearance->parts) {
        if (!part.model) continue;
        for (const auto& elem : part.model->elements) {
            const detail::Vec3 lo{elem.from[0] * kInv16, elem.from[1] * kInv16, elem.from[2] * kInv16};
            const detail::Vec3 hi{elem.to[0] * kInv16, elem.to[1] * kInv16, elem.to[2] * kInv16};
            for (int di = 0; di < 6; ++di) {
                const auto& fopt = elem.faces[static_cast<std::size_t>(di)];
                if (!fopt.has_value()) continue;
                const auto dir = static_cast<assets::Direction>(di);
                if (!detail::box_face_is_non_degenerate(lo, hi, dir)) continue;

                std::string tex_id = resolve_lua_tex(ctx, fopt->texture);
                if (auto oit = overrides.find(tex_id); oit != overrides.end()) {
                    tex_id = oit->second;
                } else if (!wildcard_tex.empty()) {
                    tex_id = wildcard_tex;
                }

                auto corners = detail::build_box_face_corners(lo, hi, dir);
                for (auto& p : corners) {
                    if (elem.rotation.has_value()) {
                        const auto& r = *elem.rotation;
                        const detail::Vec3 ro{r.origin[0] * kInv16, r.origin[1] * kInv16, r.origin[2] * kInv16};
                        if (r.is_euler) {
                            if (std::fabs(r.euler_deg[0]) > 1e-4f) p = detail::rotate_around_axis_deg(p, ro, 'x', r.euler_deg[0]);
                            if (std::fabs(r.euler_deg[1]) > 1e-4f) p = detail::rotate_around_axis_deg(p, ro, 'y', r.euler_deg[1]);
                            if (std::fabs(r.euler_deg[2]) > 1e-4f) p = detail::rotate_around_axis_deg(p, ro, 'z', r.euler_deg[2]);
                        } else if (std::fabs(r.angle) > 1e-4f) {
                            p = detail::rotate_around_axis_deg(p, ro, r.axis, r.angle);
                        }
                    }
                    if (part.rot_x != 0) p = detail::rotate_around_axis_deg(p, {0.5f, 0.5f, 0.5f}, 'x', -static_cast<float>(part.rot_x));
                    if (part.rot_y != 0) p = detail::rotate_around_axis_deg(p, {0.5f, 0.5f, 0.5f}, 'y', -static_cast<float>(part.rot_y));
                    if (part.rot_z != 0) p = detail::rotate_around_axis_deg(p, {0.5f, 0.5f, 0.5f}, 'z', -static_cast<float>(part.rot_z));
                    p = apply_style_rotation(p, style);
                    p[0] += ctx.local_base[0];
                    p[1] += ctx.local_base[1];
                    p[2] += ctx.local_base[2];
                }
                const detail::Vec3 normal = detail::compute_quad_normal(corners);
                if (style.cull && ctx.face_culling && fopt->cullface.has_value()) {
                    const int wdir = detail::dominant_world_direction(normal, di);
                    const auto off = detail::dir_offset(static_cast<assets::Direction>(wdir));
                    if (ctx.cull_void_bottom && wdir == static_cast<int>(assets::Direction::Down) &&
                        ctx.pos.y <= ctx.world_min_y) {
                        continue;
                    }
                    const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                    if (nsid != world::kAirStateId && ctx.is_full_opaque_neighbor(nsid)) continue;
                }
                ModQuad q{};
                q.texture_id = std::move(tex_id);
                q.alpha_override = style.alpha;
                q.corners = corners;
                q.normal = normal;
                q.uvs = detail::build_model_face_uvs(fopt->uv, fopt->rotation);
                q.color = (style.color[0] != 255 || style.color[1] != 255 || style.color[2] != 255)
                    ? style.color
                    : detail::resolve_face_color(ctx, *ctx.state, q.texture_id, tint_kind, fopt->tintindex);
                q.emissive = std::max(style.emissive, static_cast<std::uint8_t>(std::clamp(elem.light_emission, 0, 15)));
                call->emit(q);
            }
        }
    }
    return 0;
}

void push_nbt_tag_bounded(lua_State* L, const nbt::NbtTag& tag, int depth, int& budget) {
    if (depth > kMaxNbtDepth || budget <= 0) {
        lua_pushnil(L);
        return;
    }
    --budget;
    if (const auto* s = tag.as_string()) {
        lua_pushlstring(L, s->data(), s->size());
    } else if (const auto b = tag.as_byte()) {
        lua_pushinteger(L, *b);
    } else if (const auto sh = tag.as_short()) {
        lua_pushinteger(L, *sh);
    } else if (const auto iv = tag.as_int()) {
        lua_pushinteger(L, *iv);
    } else if (const auto lv = tag.as_long()) {
        lua_pushinteger(L, static_cast<lua_Integer>(*lv));
    } else if (const auto fv = tag.as_float()) {
        lua_pushnumber(L, static_cast<lua_Number>(*fv));
    } else if (const auto dv = tag.as_double()) {
        lua_pushnumber(L, static_cast<lua_Number>(*dv));
    } else if (const auto* cmp = tag.as_compound()) {
        lua_createtable(L, 0, static_cast<int>(std::min<std::size_t>(cmp->entries.size(), 32)));
        for (const auto& [k, v] : cmp->entries) {
            if (budget <= 0) break;
            push_nbt_tag_bounded(L, v, depth + 1, budget);
            lua_setfield(L, -2, k.c_str());
        }
    } else if (const auto* lst = tag.as_list()) {
        const std::size_t n = std::min<std::size_t>(lst->items.size(), 64);
        lua_createtable(L, static_cast<int>(n), 0);
        for (std::size_t i = 0; i < n && budget > 0; ++i) {
            push_nbt_tag_bounded(L, lst->items[i], depth + 1, budget);
            lua_seti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    } else {
        lua_pushnil(L);
    }
}

void push_emit_ctx_table(lua_State* L, const ModCodecContext& ctx) {
    lua_createtable(L, 0, 14);

    if (ctx.state != nullptr) {
        lua_pushlstring(L, ctx.state->id.data(), ctx.state->id.size());
        lua_setfield(L, -2, "block_id");
    }
    lua_pushinteger(L, ctx.pos.x);
    lua_setfield(L, -2, "x");
    lua_pushinteger(L, ctx.pos.y);
    lua_setfield(L, -2, "y");
    lua_pushinteger(L, ctx.pos.z);
    lua_setfield(L, -2, "z");

    lua_createtable(L, 0, ctx.state ? static_cast<int>(ctx.state->properties.size()) : 0);
    if (ctx.state != nullptr) {
        for (const auto& [k, v] : ctx.state->properties) {
            lua_pushlstring(L, v.data(), v.size());
            lua_setfield(L, -2, k.c_str());
        }
    }
    lua_setfield(L, -2, "props");

    if (ctx.block_entity != nullptr && !ctx.block_entity->raw_nbt.empty()) {
        if (auto parsed = nbt::parse_nbt_raw(ctx.block_entity->raw_nbt); parsed.ok()) {
            int budget = kMaxNbtEntries;
            push_nbt_tag_bounded(L, parsed.value().tag, 0, budget);
            lua_setfield(L, -2, "nbt");
        }
    }

    lua_pushcfunction(L, &lua_ctx_neighbor);         lua_setfield(L, -2, "neighbor");
    lua_pushcfunction(L, &lua_ctx_has_texture);      lua_setfield(L, -2, "has_texture");
    lua_pushcfunction(L, &lua_ctx_emit_box);         lua_setfield(L, -2, "emit_box");
    lua_pushcfunction(L, &lua_ctx_emit_quad);        lua_setfield(L, -2, "emit_quad");
    lua_pushcfunction(L, &lua_ctx_emit_cylinder);    lua_setfield(L, -2, "emit_cylinder");
    lua_pushcfunction(L, &lua_ctx_emit_sloped_roof); lua_setfield(L, -2, "emit_sloped_roof");
    lua_pushcfunction(L, &lua_ctx_emit_face_ctm);    lua_setfield(L, -2, "emit_face_ctm");
    lua_pushcfunction(L, &lua_ctx_emit_cube_ctm);    lua_setfield(L, -2, "emit_cube_ctm");
    lua_pushcfunction(L, &lua_ctx_emit_model);       lua_setfield(L, -2, "emit_model");
}

struct CompiledPluginVm {
    ScopedLuaState vm;
    int emit_ref = LUA_NOREF;
    bool failed = false;

    bool compile(
        const std::string& source,
        const std::string& plugin_id,
        LuaPluginRuntimeStats* stats) {
        if (!vm.init(LuaPluginRegistry::kMaxVmMemoryBytes)) {
            failed = true;
            return false;
        }
        lua_State* L = vm.L;
        lua_pushlightuserdata(L, stats);
        lua_setfield(L, LUA_REGISTRYINDEX, kPluginStatsRegistryKey);
        lua_pushlstring(L, plugin_id.data(), plugin_id.size());
        lua_setfield(L, LUA_REGISTRYINDEX, kPluginIdRegistryKey);

        const std::string chunk_name = "@" + plugin_id;
        // Text-only mode ("t") strictly blocks precompiled binary Lua bytecode!
        if (luaL_loadbufferx(L, source.data(), source.size(), chunk_name.c_str(), "t") != LUA_OK) {
            failed = true;
            return false;
        }
        lua_sethook(L, &sandbox_instruction_hook, LUA_MASKCOUNT, LuaPluginRegistry::kMaxInitInstructions);
        const int rc = lua_pcall(L, 0, 1, 0);
        lua_sethook(L, nullptr, 0, 0);
        if (rc != LUA_OK || !lua_istable(L, -1)) {
            failed = true;
            return false;
        }
        lua_getfield(L, -1, "emit");
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 2);
            failed = true;
            return false;
        }
        emit_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        lua_pop(L, 1); // pop returned module table
        return true;
    }
};

struct LuaThreadVmPool {
    std::uint64_t generation_id = 0;
    std::vector<std::unique_ptr<CompiledPluginVm>> vms;

    void sync_generation(std::uint64_t gen, std::size_t plugin_count) {
        if (generation_id != gen || vms.size() != plugin_count) {
            vms.clear();
            vms.resize(plugin_count);
            generation_id = gen;
        }
    }
};

class LuaPluginCodec final : public IModBlockCodec {
public:
    explicit LuaPluginCodec(std::shared_ptr<const LuaPluginRegistry> reg)
        : registry_(std::move(reg)) {}

    std::string_view name() const noexcept override { return "lua_plugins"; }
    int priority() const noexcept override { return 110; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* /*appearance*/,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (!registry_ || !registry_->has_active_handlers()) {
            return false;
        }
        return registry_->matches_block_id(block_id);
    }

    std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        if (!registry_ || !registry_->has_active_handlers()) {
            return std::nullopt;
        }
        return registry_->occluder_override_for(block_id);
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (!registry_ || !registry_->has_active_handlers() || ctx.state == nullptr) {
            return false;
        }
        std::vector<std::size_t> matched;
        registry_->collect_matching_plugins(ctx.state->id, matched);
        if (matched.empty()) {
            return false;
        }

        thread_local LuaThreadVmPool tls_pool;
        tls_pool.sync_generation(registry_->generation_id(), registry_->total_plugin_count());

        std::optional<assets::AlphaClass> block_alpha_ov;
        if (ctx.adapters != nullptr) {
            block_alpha_ov = ctx.adapters->find_alpha_override(ctx.state->id);
        }
        if (!block_alpha_ov.has_value() && ctx.solid_leaves && assets::is_leaves_block_id(ctx.state->id)) {
            block_alpha_ov = assets::AlphaClass::Opaque;
        }

        const auto& infos = registry_->plugins();
        for (const std::size_t idx : matched) {
            if (idx >= infos.size()) continue;
            const auto& info = infos[idx];
            if (!info.enabled || !info.valid || info.runtime_tripped()) continue;

            auto& slot = tls_pool.vms[idx];
            if (!slot) {
                slot = std::make_unique<CompiledPluginVm>();
                if (!slot->compile(registry_->plugin_source(idx), info.id, info.runtime_stats.get())) {
                    continue;
                }
            }
            if (slot->failed || slot->vm.L == nullptr || slot->emit_ref == LUA_NOREF) {
                continue;
            }

            lua_State* L = slot->vm.L;
            ActiveEmitCall active{};
            active.ctx = &ctx;
            active.out = &out;
            active.block_alpha_ov = block_alpha_ov;

            lua_pushlightuserdata(L, &active);
            lua_setfield(L, LUA_REGISTRYINDEX, kActiveEmitRegistryKey);

            lua_rawgeti(L, LUA_REGISTRYINDEX, slot->emit_ref);
            push_emit_ctx_table(L, ctx);

            lua_sethook(L, &sandbox_instruction_hook, LUA_MASKCOUNT, LuaPluginRegistry::kMaxEmitInstructions);
            const int rc = lua_pcall(L, 1, 1, 0);
            lua_sethook(L, nullptr, 0, 0);

            lua_pushnil(L);
            lua_setfield(L, LUA_REGISTRYINDEX, kActiveEmitRegistryKey);

            if (rc != LUA_OK || active.callback_failed) {
                std::string err_str;
                if (rc != LUA_OK) {
                    const char* err = lua_tostring(L, -1);
                    err_str = err ? err : "Lua runtime error";
                    lua_pop(L, 1);
                } else {
                    lua_pop(L, 1);
                    err_str = active.callback_error.empty() ? "Lua callback error" : active.callback_error;
                }
                if (info.runtime_stats) {
                    const auto errs = info.runtime_stats->runtime_errors.fetch_add(1, std::memory_order_relaxed) + 1;
                    {
                        std::lock_guard lock(info.runtime_stats->error_mutex);
                        info.runtime_stats->last_runtime_error = err_str;
                    }
                    if (errs >= kMaxRuntimeErrorsBeforeTrip) {
                        info.runtime_stats->tripped.store(true, std::memory_order_relaxed);
                        spdlog::warn("[Lua plugin '{}'] Disabled after {} runtime errors (last: {})",
                                     info.id, errs, err_str);
                    }
                }
                // Run a fast GC step if memory approached cap
                if (slot->vm.sandbox && slot->vm.sandbox->allocated_bytes > (LuaPluginRegistry::kMaxVmMemoryBytes / 2)) {
                    lua_gc(L, LUA_GCCOLLECT, 0);
                }
                continue;
            }

            const bool handled = (lua_toboolean(L, -1) != 0);
            lua_pop(L, 1);
            if (slot->vm.sandbox && slot->vm.sandbox->allocated_bytes > (LuaPluginRegistry::kMaxVmMemoryBytes / 2)) {
                lua_gc(L, LUA_GCCOLLECT, 0);
            }
            if (handled) {
                return true;
            }
        }
        return false;
    }

private:
    std::shared_ptr<const LuaPluginRegistry> registry_;
};

std::uint64_t next_registry_generation() noexcept {
    static std::atomic<std::uint64_t> s_gen{1};
    return s_gen.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

LuaPluginRegistry::LuaPluginRegistry() : generation_id_(next_registry_generation()) {}

void LuaPluginRegistry::clear() {
    plugins_.clear();
    sources_.clear();
    exact_handles_.clear();
    prefix_handles_.clear();
    generation_id_ = next_registry_generation();
}

io::Result<std::size_t> LuaPluginRegistry::load_from_string(
    std::string_view lua_source,
    std::string_view id,
    std::string_view source_label,
    bool enabled,
    const std::filesystem::path& file_path) {
    if (plugins_.size() >= kMaxPluginsTotal) {
        return io::make_error("Lua plugin limit reached (" + std::to_string(kMaxPluginsTotal) + ")");
    }
    if (lua_source.size() > kMaxPluginFileBytes) {
        return io::make_error("Lua plugin exceeds 512 KiB size cap: " + std::string(id));
    }

    LuaPluginInfo info{};
    info.id = id.empty() ? ("plugin_" + std::to_string(plugins_.size() + 1)) : std::string(id);
    info.name = info.id;
    info.file_path = file_path;
    info.source_label = source_label.empty() ? info.id : std::string(source_label);
    info.enabled = enabled;
    info.runtime_stats = std::make_shared<LuaPluginRuntimeStats>();

    ScopedLuaState vm;
    if (!vm.init(kMaxVmMemoryBytes)) {
        info.load_error = "Failed to initialize sandboxed Lua 5.4 VM";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }

    lua_State* L = vm.L;
    lua_pushlightuserdata(L, info.runtime_stats.get());
    lua_setfield(L, LUA_REGISTRYINDEX, kPluginStatsRegistryKey);
    lua_pushlstring(L, info.id.data(), info.id.size());
    lua_setfield(L, LUA_REGISTRYINDEX, kPluginIdRegistryKey);

    const std::string chunk_name = "@" + info.id;
    // Mode "t" strictly rejects binary bytecode chunks!
    if (luaL_loadbufferx(L, lua_source.data(), lua_source.size(), chunk_name.c_str(), "t") != LUA_OK) {
        const char* err = lua_tostring(L, -1);
        info.load_error = err ? err : "Lua syntax error";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }

    lua_sethook(L, &sandbox_instruction_hook, LUA_MASKCOUNT, kMaxInitInstructions);
    const int rc = lua_pcall(L, 0, 1, 0);
    lua_sethook(L, nullptr, 0, 0);
    if (rc != LUA_OK) {
        const char* err = lua_tostring(L, -1);
        info.load_error = err ? err : "Lua initialization error";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }
    if (!lua_istable(L, -1)) {
        info.load_error = "Plugin script must return a table { name=..., handles={...}, emit=function(ctx)... end }";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }

    const int mod_idx = lua_gettop(L);
    if (auto s = get_opt_string(L, mod_idx, "name"); !s.empty()) info.name = std::move(s);
    info.version = get_opt_string(L, mod_idx, "version");
    info.author = get_opt_string(L, mod_idx, "author");
    info.description = get_opt_string(L, mod_idx, "description");

    lua_getfield(L, mod_idx, "occluder");
    if (lua_isboolean(L, -1)) {
        info.occluder_override = (lua_toboolean(L, -1) != 0);
    }
    lua_pop(L, 1);

    lua_getfield(L, mod_idx, "emit");
    const bool has_emit = lua_isfunction(L, -1);
    lua_pop(L, 1);
    if (!has_emit) {
        info.load_error = "Plugin table is missing required `emit(ctx)` function";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }

    lua_getfield(L, mod_idx, "handles");
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= std::min<lua_Integer>(n, 512); ++i) {
            lua_geti(L, -1, i);
            if (lua_isstring(L, -1)) {
                const std::string raw = lua_tostring(L, -1);
                if (!raw.empty()) {
                    info.handles.push_back(normalize_res_id(raw));
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    if (info.handles.empty()) {
        info.load_error = "Plugin table must declare at least one block ID or prefix in `handles = { ... }`";
        plugins_.push_back(std::move(info));
        sources_.emplace_back(lua_source);
        return io::make_error(plugins_.back().load_error);
    }

    info.valid = true;
    const std::size_t handle_cnt = info.handles.size();
    plugins_.push_back(std::move(info));
    sources_.emplace_back(lua_source);
    rebuild_dispatch_index();
    return handle_cnt;
}

io::Result<std::size_t> LuaPluginRegistry::load_from_file(
    const std::filesystem::path& file_path,
    bool enabled) {
    auto bytes_res = io::read_file_bytes(file_path, kMaxPluginFileBytes);
    const std::string stem = io::path_to_utf8(file_path.stem());
    const std::string label = io::path_to_utf8(file_path.filename());
    if (!bytes_res) {
        LuaPluginInfo info{};
        info.id = stem.empty() ? label : stem;
        info.name = info.id;
        info.file_path = file_path;
        info.source_label = label;
        info.enabled = enabled;
        info.load_error = bytes_res.error().message;
        info.runtime_stats = std::make_shared<LuaPluginRuntimeStats>();
        plugins_.push_back(std::move(info));
        sources_.emplace_back();
        return bytes_res.error();
    }
    const auto& bytes = bytes_res.value();
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    // Strip optional UTF-8 BOM
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    return load_from_string(text, stem, label, enabled, file_path);
}

std::size_t LuaPluginRegistry::load_from_directory(
    const std::filesystem::path& dir,
    const std::unordered_set<std::string>& disabled_ids) {
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec) || ec) {
        return 0;
    }
    const auto dir_canon = std::filesystem::weakly_canonical(dir, ec);
    if (ec || dir_canon.empty()) {
        return 0;
    }

    std::vector<std::filesystem::path> lua_files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) continue;
        const auto& p = entry.path();
        const std::string fname = io::path_to_utf8(p.filename());
        if (fname.empty() || fname[0] == '.') continue;
        const std::string ext = to_lower_ascii(io::path_to_utf8(p.extension()));
        if (ext != ".lua") continue;
        // Guard against symlinks escaping the plugins directory
        const auto p_canon = std::filesystem::weakly_canonical(p, fec);
        if (fec || p_canon.empty()) continue;
        const auto rel = std::filesystem::relative(p_canon, dir_canon, fec);
        if (fec || rel.empty() || rel.is_absolute() || io::path_to_utf8(*rel.begin()) == "..") {
            continue;
        }
        lua_files.push_back(p);
    }
    std::sort(lua_files.begin(), lua_files.end(), [](const auto& a, const auto& b) {
        return io::path_to_utf8(a.filename()) < io::path_to_utf8(b.filename());
    });

    std::size_t loaded_active = 0;
    std::unordered_set<std::string> seen_ids;
    for (const auto& existing : plugins_) {
        seen_ids.insert(existing.id);
    }
    for (const auto& p : lua_files) {
        if (plugins_.size() >= kMaxPluginsTotal) break;
        const std::string stem = io::path_to_utf8(p.stem());
        if (!seen_ids.insert(stem).second) {
            continue; // User plugins dir overrides/avoids duplicate with exe dir
        }
        const bool enabled = !disabled_ids.contains(stem);
        auto res = load_from_file(p, enabled);
        if (res.ok() && enabled) {
            ++loaded_active;
        }
    }
    return loaded_active;
}

std::size_t LuaPluginRegistry::active_plugin_count() const noexcept {
    std::size_t cnt = 0;
    for (const auto& p : plugins_) {
        if (p.enabled && p.valid && !p.runtime_tripped()) {
            ++cnt;
        }
    }
    return cnt;
}

void LuaPluginRegistry::rebuild_dispatch_index() {
    exact_handles_.clear();
    prefix_handles_.clear();
    generation_id_ = next_registry_generation();

    for (std::size_t i = 0; i < plugins_.size(); ++i) {
        const auto& p = plugins_[i];
        if (!p.enabled || !p.valid) continue;
        for (const auto& h : p.handles) {
            if (!h.empty() && h.back() == '*') {
                prefix_handles_.emplace_back(h.substr(0, h.size() - 1), i);
            } else if (!h.empty()) {
                exact_handles_[h].push_back(i);
            }
        }
    }
}

bool LuaPluginRegistry::matches_block_id(std::string_view block_id) const noexcept {
    if (exact_handles_.contains(block_id)) {
        return true;
    }
    for (const auto& [pfx, idx] : prefix_handles_) {
        (void)idx;
        if (block_id.starts_with(pfx)) {
            return true;
        }
    }
    return false;
}

std::optional<bool> LuaPluginRegistry::occluder_override_for(std::string_view block_id) const noexcept {
    if (auto it = exact_handles_.find(block_id); it != exact_handles_.end()) {
        for (const std::size_t idx : it->second) {
            if (idx < plugins_.size() && plugins_[idx].occluder_override.has_value()) {
                return plugins_[idx].occluder_override;
            }
        }
    }
    for (const auto& [pfx, idx] : prefix_handles_) {
        if (idx < plugins_.size() && block_id.starts_with(pfx) &&
            plugins_[idx].occluder_override.has_value()) {
            return plugins_[idx].occluder_override;
        }
    }
    return std::nullopt;
}

void LuaPluginRegistry::collect_matching_plugins(
    std::string_view block_id,
    std::vector<std::size_t>& out_indices) const {
    out_indices.clear();
    if (auto it = exact_handles_.find(block_id); it != exact_handles_.end()) {
        for (const std::size_t idx : it->second) {
            out_indices.push_back(idx);
        }
    }
    for (const auto& [pfx, idx] : prefix_handles_) {
        if (block_id.starts_with(pfx)) {
            if (std::find(out_indices.begin(), out_indices.end(), idx) == out_indices.end()) {
                out_indices.push_back(idx);
            }
        }
    }
}

const std::string& LuaPluginRegistry::plugin_source(std::size_t index) const {
    static const std::string kEmpty;
    return (index < sources_.size()) ? sources_[index] : kEmpty;
}

std::unique_ptr<IModBlockCodec> create_lua_plugin_codec(
    std::shared_ptr<const LuaPluginRegistry> registry) {
    return std::make_unique<LuaPluginCodec>(std::move(registry));
}

std::shared_ptr<const ModCodecRegistry> build_codec_registry_with_lua(
    std::shared_ptr<const LuaPluginRegistry> lua_plugins) {
    auto reg = std::make_shared<ModCodecRegistry>();
    reg->register_builtin_codecs();
    if (lua_plugins && lua_plugins->has_active_handlers()) {
        reg->register_codec(create_lua_plugin_codec(std::move(lua_plugins)));
    }
    return reg;
}

std::string generate_starter_lua_plugin_template(
    std::string_view plugin_name,
    const std::vector<std::string>& sample_block_ids) {
    auto esc_lua = [](std::string_view sv) -> std::string {
        std::string r;
        r.reserve(sv.size());
        for (char c : sv) {
            if (c == '\\' || c == '"') {
                r.push_back('\\');
                r.push_back(c);
            } else if (c == '\n' || c == '\r') {
                r.push_back(' ');
            } else {
                r.push_back(c);
            }
        }
        return r;
    };
    std::string out;
    out += "-- MMEP Sandboxed Lua 5.4 Block Codec Plugin\n";
    out += "-- Drop this .lua file into MMEP's plugins/ folder and click Reload in Mods Manager -> Lua Plugins.\n";
    out += "-- Full API & AI generation guide: docs/MMEP_LUA_SKILL.md\n\n";
    out += "return {\n";
    out += "    name = \"" + esc_lua(plugin_name.empty() ? "Custom Mod Connected Blocks" : plugin_name) + "\",\n";
    out += "    version = \"1.0.0\",\n";
    out += "    author = \"Your Name\",\n";
    out += "    description = \"Example connected textures / custom geometry plugin for MMEP\",\n";
    out += "    handles = {\n";
    if (sample_block_ids.empty()) {
        out += "        \"examplemod:connected_crate\",\n";
        out += "        -- \"examplemod:ctm_*\", -- wildcard prefix supported\n";
    } else {
        for (std::size_t i = 0; i < std::min<std::size_t>(sample_block_ids.size(), 16); ++i) {
            out += "        \"" + esc_lua(sample_block_ids[i]) + "\",\n";
        }
    }
    out += "    },\n";
    out += "    occluder = true, -- set false for non-full / transparent blocks\n\n";
    out += "    emit = function(ctx)\n";
    out += "        -- Example 1: 4x4 connected crate (sides & top connect seamlessly)\n";
    out += "        local sheet = \"examplemod:block/connected_crate_sheet\"\n";
    out += "        if ctx.has_texture(sheet) then\n";
    out += "            ctx.emit_cube_ctm({\n";
    out += "                mode = \"rect_4x4\", -- also: ctm47, create_8x8, pieced_5x1, ctm_2x2, athena_5, grid\n";
    out += "                sheet = sheet,\n";
    out += "                cull = true,\n";
    out += "            })\n";
    out += "            return true\n";
    out += "        end\n\n";
    out += "        -- Return false to fall back to MMEP's built-in codecs & JSON models\n";
    out += "        return false\n";
    out += "    end,\n";
    out += "}\n";
    return out;
}

} // namespace mmep::mod_codecs
