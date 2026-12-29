// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"
#include "codec_geom_helpers.hpp"
#include "ctm_helpers.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mmep::mod_codecs {
namespace {

enum class AthenaKind : std::uint8_t {
    None = 0,
    Ctm,
    Pillar,
    Giant,
    Pane,
};

struct AthenaBlockRule {
    AthenaKind kind = AthenaKind::None;
    // CTM 5-texture set: [0]=empty, [1]=center, [2]=horizontal, [3]=vertical, [4]=particle
    std::array<std::string, 5> ctm_tex;
    // Pillar texture set: self, top, center, bottom, particle
    std::string pillar_self;
    std::string pillar_top;
    std::string pillar_center;
    std::string pillar_bottom;
    std::string pillar_particle;
    // Giant tiled texture grid: width x height, row-major 1..N
    int giant_width = 1;
    int giant_height = 1;
    std::vector<std::string> giant_textures;
    // Optional explicit connect_to block IDs (empty = connect to same block ID)
    std::unordered_set<std::string> connect_blocks;
    bool connect_same = true;
    std::optional<assets::AlphaClass> render_type;
};

struct AthenaVfsIndex {
    std::uint64_t vfs_instance_id = 0;
    std::uint64_t vfs_revision = 0;
    std::unordered_map<std::string, AthenaBlockRule> rules;
};

std::string normalize_res_id(std::string_view raw, std::string_view default_ns = "minecraft") {
    if (raw.empty()) return {};
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    std::string out(default_ns);
    out.push_back(':');
    out.append(raw);
    return out;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv) {
        out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : static_cast<char>(ch));
    }
    return out;
}

void parse_connect_to(const nlohmann::json& cj, AthenaBlockRule& rule, int depth = 0) {
    if (depth > 8 || !cj.is_object()) return;
    const std::string ctype = cj.contains("type") && cj["type"].is_string()
        ? to_lower_ascii(cj["type"].get<std::string>())
        : std::string{};
    if (ctype == "athena:same" || ctype == "same") {
        rule.connect_same = true;
    } else if (ctype == "athena:block" || ctype == "block") {
        if (cj.contains("block") && cj["block"].is_string()) {
            rule.connect_blocks.insert(normalize_res_id(cj["block"].get<std::string>()));
        }
        if (cj.contains("blocks") && cj["blocks"].is_array()) {
            for (const auto& item : cj["blocks"]) {
                if (item.is_string()) {
                    rule.connect_blocks.insert(normalize_res_id(item.get<std::string>()));
                }
            }
        }
    } else if ((ctype == "athena:or" || ctype == "or") &&
               cj.contains("conditions") && cj["conditions"].is_array()) {
        for (const auto& sub : cj["conditions"]) {
            parse_connect_to(sub, rule, depth + 1);
        }
    }
}

std::optional<AthenaBlockRule> parse_athena_json(std::string_view json_text, std::string_view ns) {
    const auto j = nlohmann::json::parse(json_text, nullptr, false);
    if (!j.is_object()) {
        return std::nullopt;
    }
    if (!j.contains("type") || !j["type"].is_string()) {
        return std::nullopt;
    }
    const std::string type = to_lower_ascii(j["type"].get<std::string>());
    AthenaBlockRule rule{};

    if (j.contains("render_type") && j["render_type"].is_string()) {
        const std::string rt = to_lower_ascii(j["render_type"].get<std::string>());
        if (rt == "cutout" || rt == "cutout_mipped") {
            rule.render_type = assets::AlphaClass::Cutout;
        } else if (rt == "translucent") {
            rule.render_type = assets::AlphaClass::Translucent;
        } else if (rt == "solid") {
            rule.render_type = assets::AlphaClass::Opaque;
        }
    }

    if (j.contains("connect_to")) {
        rule.connect_same = false;
        parse_connect_to(j["connect_to"], rule);
        if (rule.connect_blocks.empty()) {
            rule.connect_same = true;
        }
    }

    const nlohmann::json* tex_obj = nullptr;
    if (j.contains("ctm_textures") && j["ctm_textures"].is_object()) {
        tex_obj = &j["ctm_textures"];
    } else if (j.contains("textures") && j["textures"].is_object()) {
        tex_obj = &j["textures"];
    }
    if (tex_obj == nullptr) {
        return std::nullopt;
    }

    auto read_tex = [&](const char* key) -> std::string {
        auto it = tex_obj->find(key);
        if (it != tex_obj->end() && it->is_string()) {
            return normalize_res_id(it->get<std::string>(), ns);
        }
        return {};
    };

    if (type == "athena:ctm" || type == "ctm" || type == "athena:pane" || type == "pane") {
        rule.kind = (type == "athena:pane" || type == "pane") ? AthenaKind::Pane : AthenaKind::Ctm;
        std::string empty = read_tex("empty");
        std::string center = read_tex("center");
        std::string horiz = read_tex("horizontal");
        std::string vert = read_tex("vertical");
        std::string part = read_tex("particle");
        if (empty.empty()) empty = !part.empty() ? part : center;
        if (empty.empty()) return std::nullopt;
        if (center.empty()) center = empty;
        if (horiz.empty()) horiz = empty;
        if (vert.empty()) vert = empty;
        if (part.empty()) part = empty;
        rule.ctm_tex = {std::move(empty), std::move(center), std::move(horiz), std::move(vert), std::move(part)};
        return rule;
    }

    if (type == "athena:pillar" || type == "pillar") {
        rule.kind = AthenaKind::Pillar;
        rule.pillar_self = read_tex("self");
        rule.pillar_top = read_tex("top");
        rule.pillar_center = read_tex("center");
        rule.pillar_bottom = read_tex("bottom");
        rule.pillar_particle = read_tex("particle");
        if (rule.pillar_self.empty()) rule.pillar_self = rule.pillar_center;
        if (rule.pillar_self.empty()) return std::nullopt;
        if (rule.pillar_top.empty()) rule.pillar_top = rule.pillar_self;
        if (rule.pillar_center.empty()) rule.pillar_center = rule.pillar_self;
        if (rule.pillar_bottom.empty()) rule.pillar_bottom = rule.pillar_self;
        if (rule.pillar_particle.empty()) rule.pillar_particle = rule.pillar_self;
        return rule;
    }

    if (type == "athena:giant" || type == "giant") {
        rule.kind = AthenaKind::Giant;
        int gw = 1;
        int gh = 1;
        if (j.contains("width") && j["width"].is_number_integer()) {
            gw = static_cast<int>(std::clamp<std::int64_t>(j["width"].get<std::int64_t>(), 1, 16));
        }
        if (j.contains("height") && j["height"].is_number_integer()) {
            gh = static_cast<int>(std::clamp<std::int64_t>(j["height"].get<std::int64_t>(), 1, 16));
        }
        rule.giant_width = gw;
        rule.giant_height = gh;
        const int total = gw * gh;
        rule.giant_textures.resize(static_cast<std::size_t>(total));
        std::string fallback;
        for (int i = 0; i < total; ++i) {
            const std::string k = std::to_string(i + 1);
            std::string t = read_tex(k.c_str());
            if (!t.empty() && fallback.empty()) fallback = t;
            rule.giant_textures[static_cast<std::size_t>(i)] = std::move(t);
        }
        if (fallback.empty()) return std::nullopt;
        for (auto& t : rule.giant_textures) {
            if (t.empty()) t = fallback;
        }
        return rule;
    }

    return std::nullopt;
}

std::shared_ptr<const AthenaVfsIndex> get_athena_index(const assets::AssetVfs& vfs) {
    static std::shared_mutex s_mutex;
    static std::vector<std::shared_ptr<const AthenaVfsIndex>> s_cache;

    const std::uint64_t vid = vfs.instance_id();
    const std::uint64_t vrev = vfs.revision();
    {
        std::shared_lock rlock(s_mutex);
        for (const auto& entry : s_cache) {
            if (entry && entry->vfs_instance_id == vid && entry->vfs_revision == vrev) {
                return entry;
            }
        }
    }

    auto built = std::make_shared<AthenaVfsIndex>();
    built->vfs_instance_id = vid;
    built->vfs_revision = vrev;

    const auto paths = vfs.list_paths("assets/", ".json");
    constexpr std::string_view kPrefix = "assets/";
    constexpr std::string_view kMarker = "/athena/blockstates/";
    constexpr std::string_view kExt = ".json";

    for (const auto& p : paths) {
        const std::string_view sv(p);
        if (!sv.starts_with(kPrefix) || !sv.ends_with(kExt)) continue;
        const std::size_t mpos = sv.find(kMarker, kPrefix.size());
        if (mpos == std::string_view::npos || mpos == kPrefix.size()) continue;
        const std::string_view ns = sv.substr(kPrefix.size(), mpos - kPrefix.size());
        if (ns.find('/') != std::string_view::npos) continue;
        const std::size_t name_start = mpos + kMarker.size();
        if (name_start >= sv.size() - kExt.size()) continue;
        const std::string_view bname = sv.substr(name_start, sv.size() - kExt.size() - name_start);
        auto txt = vfs.read_string(p, 512ULL * 1024ULL);
        if (!txt) continue;
        if (auto parsed = parse_athena_json(txt.value(), ns)) {
            std::string block_id(ns);
            block_id.push_back(':');
            block_id.append(bname);
            built->rules.emplace(std::move(block_id), std::move(*parsed));
        }
    }

    std::unique_lock wlock(s_mutex);
    for (auto& entry : s_cache) {
        if (entry && entry->vfs_instance_id == vid) {
            entry = built;
            return built;
        }
    }
    if (s_cache.size() >= 8) {
        s_cache.erase(s_cache.begin());
    }
    s_cache.push_back(built);
    return built;
}

class AthenaCtmCodec final : public IModBlockCodec {
public:
    std::string_view name() const noexcept override { return "athena_ctm"; }
    int priority() const noexcept override { return 58; }

    bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* /*block_entity*/,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* /*adapters*/) const noexcept override {
        return appearance != nullptr && !block_id.empty() && !block_id.starts_with("minecraft:");
    }

    bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const override {
        if (ctx.state == nullptr || ctx.textures == nullptr) {
            return false;
        }
        const auto index = get_athena_index(ctx.textures->vfs());
        if (!index || index->rules.empty()) {
            return false;
        }
        const auto it = index->rules.find(ctx.state->id);
        if (it == index->rules.end()) {
            return false;
        }
        const auto& rule = it->second;

        std::optional<assets::AlphaClass> alpha_ov = rule.render_type;
        if (ctx.adapters != nullptr) {
            if (auto a = ctx.adapters->find_alpha_override(ctx.state->id)) {
                alpha_ov = a;
            }
        }
        if (!alpha_ov.has_value() && ctx.solid_leaves && assets::is_leaves_block_id(ctx.state->id)) {
            alpha_ov = assets::AlphaClass::Opaque;
        }

        const auto self_sid = ctx.get_block(ctx.pos.x, ctx.pos.y, ctx.pos.z);
        auto connects_at = [&](std::int32_t nx, std::int32_t ny, std::int32_t nz) -> bool {
            const auto nsid = ctx.get_block(nx, ny, nz);
            if (nsid == world::kAirStateId) return false;
            if (rule.connect_same && nsid == self_sid) return true;
            if (ctx.block_interner != nullptr && nsid < ctx.block_interner->size()) {
                const auto& nid = ctx.block_interner->get(nsid).id;
                if (rule.connect_same && nid == ctx.state->id) return true;
                if (rule.connect_blocks.contains(nid)) return true;
            }
            return false;
        };

        auto apply_alias = [&](const std::string& tex_id) -> std::string {
            if (ctx.adapters != nullptr) {
                if (auto at = ctx.adapters->find_texture_alias(tex_id)) {
                    return std::string(*at);
                }
            }
            return tex_id;
        };

        // Athena Pane (thin connected glass/metal pane)
        if (rule.kind == AthenaKind::Pane) {
            auto prop_true = [&](const char* k) -> bool {
                auto pit = ctx.state->properties.find(k);
                return pit != ctx.state->properties.end() && pit->second == "true";
            };
            const bool cn = prop_true("north") || connects_at(ctx.pos.x, ctx.pos.y, ctx.pos.z - 1);
            const bool cs = prop_true("south") || connects_at(ctx.pos.x, ctx.pos.y, ctx.pos.z + 1);
            const bool cw = prop_true("west")  || connects_at(ctx.pos.x - 1, ctx.pos.y, ctx.pos.z);
            const bool ce = prop_true("east")  || connects_at(ctx.pos.x + 1, ctx.pos.y, ctx.pos.z);
            const std::string side_tex = apply_alias(rule.ctm_tex[0]);
            const std::string edge_tex = apply_alias(rule.ctm_tex[4]);

            auto emit_sub = [&](const detail::Vec3& lo, const detail::Vec3& hi, std::array<bool, 6> skip) {
                for (int di = 0; di < 6; ++di) {
                    if (skip[static_cast<std::size_t>(di)]) continue;
                    const auto dir = static_cast<assets::Direction>(di);
                    auto corners = detail::build_box_face_corners(lo, hi, dir);
                    for (auto& p : corners) {
                        p[0] += ctx.local_base[0];
                        p[1] += ctx.local_base[1];
                        p[2] += ctx.local_base[2];
                    }
                    const auto off = detail::dir_offset(dir);
                    ModQuad q{};
                    q.texture_id = (dir == assets::Direction::Up || dir == assets::Direction::Down)
                        ? edge_tex : side_tex;
                    q.alpha_override = alpha_ov;
                    q.corners = corners;
                    q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
                    q.uvs = detail::build_box_face_uvs(lo, hi, dir);
                    q.color = {255, 255, 255, 255};
                    q.emissive = 0;
                    out.emit_quad(q);
                }
            };
            constexpr float p0 = 7.0f / 16.0f;
            constexpr float p1 = 9.0f / 16.0f;
            emit_sub({p0, 0.0f, p0}, {p1, 1.0f, p1}, {false, false, cn, cs, cw, ce});
            if (cn) emit_sub({p0, 0.0f, 0.0f}, {p1, 1.0f, p0}, {false, false, false, true, false, false});
            if (cs) emit_sub({p0, 0.0f, p1}, {p1, 1.0f, 1.0f}, {false, false, true, false, false, false});
            if (cw) emit_sub({0.0f, 0.0f, p0}, {p0, 1.0f, p1}, {false, false, false, false, false, true});
            if (ce) emit_sub({p1, 0.0f, p0}, {1.0f, 1.0f, p1}, {false, false, false, false, true, false});
            return true;
        }

        // Full cube: Athena CTM, Pillar, or Giant
        constexpr detail::Vec3 kLo{0.0f, 0.0f, 0.0f};
        constexpr detail::Vec3 kHi{1.0f, 1.0f, 1.0f};
        const auto tint_kind = assets::classify_block_tint(ctx.state->id);
        std::string_view pillar_axis = "y";
        if (auto ait = ctx.state->properties.find("axis"); ait != ctx.state->properties.end()) {
            pillar_axis = ait->second;
        }

        const bool is_non_opaque = alpha_ov.has_value() && *alpha_ov != assets::AlphaClass::Opaque;

        for (int di = 0; di < 6; ++di) {
            const auto dir = static_cast<assets::Direction>(di);
            const auto off = detail::dir_offset(dir);
            if (ctx.face_culling) {
                if (ctx.cull_void_bottom && dir == assets::Direction::Down && ctx.pos.y <= ctx.world_min_y) {
                    continue;
                }
                const auto nsid = ctx.get_block(ctx.pos.x + off.dx, ctx.pos.y + off.dy, ctx.pos.z + off.dz);
                if (nsid != world::kAirStateId) {
                    if (ctx.is_full_opaque_neighbor(nsid) || (is_non_opaque && nsid == self_sid)) {
                        continue;
                    }
                }
            }

            std::string chosen_tex;
            if (rule.kind == AthenaKind::Ctm) {
                const auto nb = detail::sample_neighbor8(ctx.pos.x, ctx.pos.y, ctx.pos.z, dir, connects_at);
                const std::uint8_t mask8 = detail::canonical_ctm_mask8(nb);
                if (mask8 == 0) {
                    chosen_tex = apply_alias(rule.ctm_tex[0]);
                } else if (mask8 == 0xFF) {
                    chosen_tex = apply_alias(rule.ctm_tex[1]);
                } else {
                    const auto qidx = detail::select_athena_quadrants(nb);
                    std::array<std::string, 4> qstr{
                        apply_alias(rule.ctm_tex[static_cast<std::size_t>(qidx[0])]),
                        apply_alias(rule.ctm_tex[static_cast<std::size_t>(qidx[1])]),
                        apply_alias(rule.ctm_tex[static_cast<std::size_t>(qidx[2])]),
                        apply_alias(rule.ctm_tex[static_cast<std::size_t>(qidx[3])]),
                    };
                    char tagbuf[24];
                    std::snprintf(tagbuf, sizeof(tagbuf), "ath_%02x", static_cast<unsigned>(mask8));
                    auto qres = ctx.textures->load_multi_quadrant_tile(
                        {qstr[0], qstr[1], qstr[2], qstr[3]}, tagbuf);
                    chosen_tex = qres ? qres.value()->id : qstr[0];
                }
            } else if (rule.kind == AthenaKind::Pillar) {
                const bool is_cap =
                    (pillar_axis == "y" && (dir == assets::Direction::Up || dir == assets::Direction::Down)) ||
                    (pillar_axis == "x" && (dir == assets::Direction::East || dir == assets::Direction::West)) ||
                    (pillar_axis == "z" && (dir == assets::Direction::North || dir == assets::Direction::South));
                if (is_cap) {
                    chosen_tex = apply_alias(rule.pillar_particle);
                } else {
                    int adx = 0, ady = 0, adz = 0;
                    if (pillar_axis == "x") adx = 1;
                    else if (pillar_axis == "z") adz = 1;
                    else ady = 1;
                    const bool has_pos = connects_at(ctx.pos.x + adx, ctx.pos.y + ady, ctx.pos.z + adz);
                    const bool has_neg = connects_at(ctx.pos.x - adx, ctx.pos.y - ady, ctx.pos.z - adz);
                    if (has_pos && has_neg) chosen_tex = apply_alias(rule.pillar_center);
                    else if (has_neg)       chosen_tex = apply_alias(rule.pillar_top);
                    else if (has_pos)       chosen_tex = apply_alias(rule.pillar_bottom);
                    else                    chosen_tex = apply_alias(rule.pillar_self);
                }
            } else if (rule.kind == AthenaKind::Giant) {
                std::int64_t u = 0;
                std::int64_t v = 0;
                const std::int64_t x64 = ctx.pos.x;
                const std::int64_t y64 = ctx.pos.y;
                const std::int64_t z64 = ctx.pos.z;
                switch (dir) {
                    case assets::Direction::North: u = -x64; v = -y64; break;
                    case assets::Direction::South: u =  x64; v = -y64; break;
                    case assets::Direction::West:  u =  z64; v = -y64; break;
                    case assets::Direction::East:  u = -z64; v = -y64; break;
                    case assets::Direction::Up:    u =  x64; v =  z64; break;
                    case assets::Direction::Down:  u =  x64; v = -z64; break;
                }
                const int col = detail::positive_mod(u, rule.giant_width);
                const int row = detail::positive_mod(v, rule.giant_height);
                const std::size_t idx = static_cast<std::size_t>(row * rule.giant_width + col);
                chosen_tex = apply_alias(rule.giant_textures[idx % rule.giant_textures.size()]);
            }

            auto corners = detail::build_box_face_corners(kLo, kHi, dir);
            for (auto& p : corners) {
                p[0] += ctx.local_base[0];
                p[1] += ctx.local_base[1];
                p[2] += ctx.local_base[2];
            }
            ModQuad q{};
            q.texture_id = std::move(chosen_tex);
            q.alpha_override = alpha_ov;
            q.corners = corners;
            q.normal = {static_cast<float>(off.dx), static_cast<float>(off.dy), static_cast<float>(off.dz)};
            q.uvs = detail::build_box_face_uvs(kLo, kHi, dir);
            q.color = detail::resolve_face_color(ctx, *ctx.state, q.texture_id, tint_kind, -1);
            q.emissive = 0;
            out.emit_quad(q);
        }
        return true;
    }
};

} // namespace

std::unique_ptr<IModBlockCodec> create_athena_ctm_codec() {
    return std::make_unique<AthenaCtmCodec>();
}

} // namespace mmep::mod_codecs
