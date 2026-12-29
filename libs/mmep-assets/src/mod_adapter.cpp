// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/mod_adapter.hpp"

#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>

namespace mmep::assets {
namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c + ('a' - 'A')));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool json_read_int64_safe(const nlohmann::json& v, std::int64_t& out) noexcept {
    if (v.is_number_unsigned()) {
        const auto u = v.get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        out = static_cast<std::int64_t>(u);
        return true;
    }
    if (v.is_number_integer()) {
        out = v.get<std::int64_t>();
        return true;
    }
    return false;
}

bool json_read_clamped_float(const nlohmann::json& v, double lo, double hi, float& out) noexcept {
    if (!v.is_number()) {
        return false;
    }
    const double d = v.get<double>();
    if (!std::isfinite(d)) {
        return false;
    }
    out = static_cast<float>(std::clamp(d, lo, hi));
    return true;
}

bool is_already_normalized_id(std::string_view raw) noexcept {
    if (raw.empty()) {
        return false;
    }
    bool has_colon = false;
    for (unsigned char c : raw) {
        if (c >= 'A' && c <= 'Z') {
            return false;
        }
        if (c == ':') {
            has_colon = true;
        }
    }
    return has_colon;
}

std::string normalize_id(std::string_view raw) {
    std::string out = to_lower_ascii(raw);
    if (!out.empty() && out.find(':') == std::string::npos) {
        out.insert(0, "minecraft:");
    }
    return out;
}

std::optional<AdapterTintSpec> parse_tint_spec(const nlohmann::json& j) {
    if (!j.is_string()) {
        return std::nullopt;
    }
    std::string s = j.get<std::string>();
    std::string low;
    low.reserve(s.size());
    for (char c : s) {
        low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    AdapterTintSpec spec{};
    if (low == "none") {
        spec.kind = AdapterTintKind::None;
        return spec;
    }
    if (low == "grass") {
        spec.kind = AdapterTintKind::Grass;
        return spec;
    }
    if (low == "foliage" || low == "leaves") {
        spec.kind = AdapterTintKind::Foliage;
        return spec;
    }
    if (low == "water") {
        spec.kind = AdapterTintKind::Water;
        return spec;
    }
    if (low.size() == 7 && low[0] == '#') {
        auto hex_byte = [](char hi, char lo) -> std::optional<std::uint8_t> {
            auto digit = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                return -1;
            };
            const int h = digit(hi);
            const int l = digit(lo);
            if (h < 0 || l < 0) return std::nullopt;
            return static_cast<std::uint8_t>((h << 4) | l);
        };
        const auto r = hex_byte(low[1], low[2]);
        const auto g = hex_byte(low[3], low[4]);
        const auto b = hex_byte(low[5], low[6]);
        if (r && g && b) {
            spec.kind = AdapterTintKind::Fixed;
            spec.fixed_rgba = {*r, *g, *b, 255};
            return spec;
        }
    }
    return std::nullopt;
}

std::optional<AlphaClass> parse_alpha_class(const nlohmann::json& j) {
    if (!j.is_string()) {
        return std::nullopt;
    }
    std::string low = j.get<std::string>();
    for (char& c : low) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (low == "opaque") return AlphaClass::Opaque;
    if (low == "cutout" || low == "mask") return AlphaClass::Cutout;
    if (low == "translucent" || low == "blend") return AlphaClass::Translucent;
    return std::nullopt;
}

} // namespace

void ModAdapterRegistry::clear() {
    block_aliases_.clear();
    texture_aliases_.clear();
    block_tints_.clear();
    alpha_overrides_.clear();
    hidden_technical_blocks_.clear();
    geometry_templates_.clear();
    loaded_sources_.clear();
}

void ModAdapterRegistry::load_builtin_defaults() {
    // Pure data-driven defaults for widely used invisible technical blocks & foliage/grass tints.
    // Mods and users can override any entry via `mmep_adapter.json`.
    static constexpr const char* kBuiltinJson = R"json({
        "schema_version": 1,
        "hidden_technical_blocks": [
            "minecraft:light",
            "minecraft:structure_void",
            "minecraft:air",
            "minecraft:cave_air",
            "minecraft:void_air",
            "create:gantry_carriage_dummy",
            "create:water_wheel_structure",
            "create:crushing_wheel_controller",
            "create:copycat_base",
            "framedblocks:framed_block",
            "supplementaries:light_block",
            "supplementaries:structure_temp",
            "doomsday_decoration:vehicle_collision",
            "scguns:temporary_light",
            "nifty:coal_generator_dummy",
            "nifty:crusher_dummy",
            "lightoverlay:light",
            "modernfix:dummy",
            "flywheel:dummy"
        ],
        "block_aliases": {
            "framedblocks:framed_cube": { "target": "minecraft:oak_planks" },
            "framedblocks:framed_slab": { "target": "minecraft:oak_slab" },
            "framedblocks:framed_stairs": { "target": "minecraft:oak_stairs" },
            "copycats:copycat_block": { "target": "minecraft:smooth_stone" },
            "copycats:copycat_slab": { "target": "minecraft:smooth_stone_slab" },
            "create:copycat_panel": { "target": "minecraft:iron_block" },
            "create:copycat_step": { "target": "minecraft:smooth_stone_slab" }
        },
        "block_tints": {
            "biomesoplenty:origin_grass_block": "grass",
            "biomesoplenty:mossy_black_sand": "grass",
            "biomesoplenty:clover": "grass",
            "biomesoplenty:reed": "grass",
            "biomesoplenty:bush": "foliage",
            "biomesoplenty:willow_vine": "foliage",
            "biomesoplenty:flowering_oak_leaves": "foliage",
            "biomesoplenty:cypress_leaves": "foliage",
            "biomesoplenty:fir_leaves": "foliage",
            "biomesoplenty:pine_leaves": "foliage",
            "biomesoplenty:mahogany_leaves": "foliage",
            "biomesoplenty:willow_leaves": "foliage",
            "biomesoplenty:palm_leaves": "foliage",
            "biomesoplenty:redwood_leaves": "foliage",
            "regions_unexplored:alpha_grass_block": "grass",
            "regions_unexplored:argillite_grass_block": "grass",
            "regions_unexplored:chalk_grass_block": "grass",
            "regions_unexplored:deepslate_grass_block": "grass",
            "regions_unexplored:peat_grass_block": "grass",
            "regions_unexplored:silt_grass_block": "grass",
            "regions_unexplored:stone_grass_block": "grass",
            "regions_unexplored:prismoss": "grass",
            "regions_unexplored:deepslate_prismoss": "grass",
            "regions_unexplored:clover": "grass",
            "regions_unexplored:duckweed": "grass",
            "regions_unexplored:oak_shrub": "foliage",
            "mcwfences:spruce_hedge": "#619961",
            "mcwfences:birch_hedge": "#80A755",
            "biomeswevegone:lush_grass_block": "grass",
            "farmersdelight:rich_soil_farmland": "#FFFFFF"
        }
    })json";
    (void)load_from_json(kBuiltinJson, "builtin:defaults");
}

io::Result<std::size_t> ModAdapterRegistry::load_from_json(
    std::string_view json_text,
    std::string_view source_name) {
    if (json_text.empty()) {
        return std::size_t{0};
    }

    try {
    const auto j = nlohmann::json::parse(json_text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return io::make_error("Invalid JSON in mmep_adapter: " + std::string(source_name));
    }
    if (j.contains("schema_version")) {
        std::int64_t sv = 0;
        if (!json_read_int64_safe(j["schema_version"], sv)) {
            return io::make_error("Invalid schema_version type in mmep_adapter: " + std::string(source_name));
        }
        if (sv < 1 || sv > 2) {
            return io::make_error(
                "Unsupported mmep_adapter schema_version " + std::to_string(sv) +
                " in " + std::string(source_name));
        }
    }

    std::size_t added = 0;

    if (j.contains("block_aliases") && j["block_aliases"].is_object()) {
        for (auto it = j["block_aliases"].begin(); it != j["block_aliases"].end(); ++it) {
            const std::string key = normalize_id(it.key());
            if (key.empty()) continue;
            BlockAliasRule rule{};
            if (it.value().is_string()) {
                rule.target_block_id = normalize_id(it.value().get<std::string>());
            } else if (it.value().is_object()) {
                const auto& obj = it.value();
                if (obj.contains("target") && obj["target"].is_string()) {
                    rule.target_block_id = normalize_id(obj["target"].get<std::string>());
                }
                if (obj.contains("properties") && obj["properties"].is_object()) {
                    for (auto pit = obj["properties"].begin(); pit != obj["properties"].end(); ++pit) {
                        if (pit.value().is_string()) {
                            rule.property_overrides[pit.key()] = pit.value().get<std::string>();
                        } else if (pit.value().is_boolean()) {
                            rule.property_overrides[pit.key()] = pit.value().get<bool>() ? "true" : "false";
                        } else if (pit.value().is_number_unsigned()) {
                            rule.property_overrides[pit.key()] = std::to_string(pit.value().get<std::uint64_t>());
                        } else if (pit.value().is_number_integer()) {
                            rule.property_overrides[pit.key()] = std::to_string(pit.value().get<std::int64_t>());
                        }
                    }
                }
                if (obj.contains("tint")) {
                    rule.tint = parse_tint_spec(obj["tint"]);
                }
            }
            if (!rule.target_block_id.empty()) {
                block_aliases_[key] = std::move(rule);
                // Explicitly aliasing a block supersedes prior hidden or geometry rules for this key
                hidden_technical_blocks_.erase(key);
                geometry_templates_.erase(key);
                ++added;
            }
        }
    }

    if (j.contains("texture_aliases") && j["texture_aliases"].is_object()) {
        for (auto it = j["texture_aliases"].begin(); it != j["texture_aliases"].end(); ++it) {
            if (!it.value().is_string()) continue;
            const std::string k = normalize_id(it.key());
            const std::string v = normalize_id(it.value().get<std::string>());
            if (!k.empty() && !v.empty()) {
                texture_aliases_[k] = v;
                ++added;
            }
        }
    }

    if (j.contains("block_tints") && j["block_tints"].is_object()) {
        for (auto it = j["block_tints"].begin(); it != j["block_tints"].end(); ++it) {
            const std::string k = normalize_id(it.key());
            const auto spec = parse_tint_spec(it.value());
            if (!k.empty() && spec.has_value()) {
                block_tints_[k] = *spec;
                ++added;
            }
        }
    }

    if (j.contains("alpha_overrides") && j["alpha_overrides"].is_object()) {
        for (auto it = j["alpha_overrides"].begin(); it != j["alpha_overrides"].end(); ++it) {
            const std::string k = normalize_id(it.key());
            const auto ac = parse_alpha_class(it.value());
            if (!k.empty() && ac.has_value()) {
                alpha_overrides_[k] = *ac;
                ++added;
            }
        }
    }

    if (j.contains("hidden_technical_blocks") && j["hidden_technical_blocks"].is_array()) {
        for (const auto& item : j["hidden_technical_blocks"]) {
            if (!item.is_string()) continue;
            const std::string k = normalize_id(item.get<std::string>());
            if (!k.empty()) {
                hidden_technical_blocks_.insert(k);
                block_aliases_.erase(k);
                geometry_templates_.erase(k);
                ++added;
            }
        }
    }

    // Schema v2: Declarative parametric 3D geometry templates (`box`, `cylinder`, `sloped_roof`, `sign_board`)
    if (j.contains("geometry_templates") && j["geometry_templates"].is_object()) {
        auto read_vec3 = [](const nlohmann::json& obj, const char* field, std::array<float, 3> fallback) {
            if (!obj.contains(field) || !obj[field].is_array() || obj[field].size() < 3) {
                return fallback;
            }
            std::array<float, 3> out = fallback;
            for (std::size_t i = 0; i < 3; ++i) {
                float v = out[i];
                if (json_read_clamped_float(obj[field][i], -32.0, 48.0, v)) {
                    out[i] = v;
                }
            }
            return out;
        };

        // Parses `rotation_deg`: either a single scalar (Y-axis degrees) or `[rx, ry, rz]`.
        auto read_rotation_deg = [](const nlohmann::json& obj) -> std::array<float, 3> {
            std::array<float, 3> out = {0.0f, 0.0f, 0.0f};
            if (!obj.contains("rotation_deg")) {
                return out;
            }
            const auto& rj = obj["rotation_deg"];
            if (rj.is_number()) {
                float v = 0.0f;
                if (json_read_clamped_float(rj, -360.0, 360.0, v)) {
                    out[1] = v;
                }
            } else if (rj.is_array() && rj.size() >= 3) {
                for (std::size_t i = 0; i < 3; ++i) {
                    float v = 0.0f;
                    if (json_read_clamped_float(rj[i], -360.0, 360.0, v)) {
                        out[i] = v;
                    }
                }
            }
            return out;
        };

        auto parse_face_index = [](std::string_view key) noexcept -> int {
            if (key == "down")  return 0;
            if (key == "up")    return 1;
            if (key == "north") return 2;
            if (key == "south") return 3;
            if (key == "west")  return 4;
            if (key == "east")  return 5;
            return -1;
        };

        for (auto it = j["geometry_templates"].begin(); it != j["geometry_templates"].end(); ++it) {
            if (!it.value().is_object()) continue;
            const std::string key = normalize_id(it.key());
            if (key.empty()) continue;
            const auto& obj = it.value();
            if (!obj.contains("primitives") || !obj["primitives"].is_array()) continue;

            ParametricGeometryRule rule{};
            if (obj.contains("facing_rotate") && obj["facing_rotate"].is_boolean()) {
                rule.facing_rotate = obj["facing_rotate"].get<bool>();
            }
            if (obj.contains("full_opaque") && obj["full_opaque"].is_boolean()) {
                rule.full_opaque = obj["full_opaque"].get<bool>();
            }
            rule.rotation_deg = read_rotation_deg(obj);

            constexpr std::size_t kMaxPrimsPerRule = 64;
            for (const auto& pj : obj["primitives"]) {
                if (rule.primitives.size() >= kMaxPrimsPerRule) break;
                if (!pj.is_object()) continue;
                std::string ptype = "box";
                if (pj.contains("type") && pj["type"].is_string()) {
                    ptype = to_lower_ascii(pj["type"].get<std::string>());
                }
                ParametricPrimitive prim{};
                if (ptype == "box") {
                    prim.kind = ParametricPrimitiveKind::Box;
                } else if (ptype == "cylinder") {
                    prim.kind = ParametricPrimitiveKind::Cylinder;
                } else if (ptype == "sloped_roof" || ptype == "slope" || ptype == "roof") {
                    prim.kind = ParametricPrimitiveKind::SlopedRoof;
                } else if (ptype == "sign_board" || ptype == "signboard") {
                    prim.kind = ParametricPrimitiveKind::SignBoard;
                } else {
                    continue;
                }

                std::array<float, 3> default_from = {0.0f, 0.0f, 0.0f};
                std::array<float, 3> default_to = {16.0f, 16.0f, 16.0f};
                if (prim.kind == ParametricPrimitiveKind::SignBoard) {
                    std::string mount;
                    if (pj.contains("mount") && pj["mount"].is_string()) {
                        mount = to_lower_ascii(pj["mount"].get<std::string>());
                    } else if (pj.contains("wall") && pj["wall"].is_boolean() && pj["wall"].get<bool>()) {
                        mount = "wall";
                    }
                    const bool has_custom_bounds = pj.contains("from") || pj.contains("to");
                    if (mount == "wall") {
                        default_from = {0.0f, 4.5f, 14.67f};
                        default_to = {16.0f, 12.5f, 16.0f};
                        prim.sign_has_post = false;
                    } else if (mount == "hanging") {
                        default_from = {1.0f, 0.0f, 7.0f};
                        default_to = {15.0f, 10.0f, 9.0f};
                        prim.sign_has_post = false;
                    } else {
                        default_from = {0.0f, 9.0f, 7.33f};
                        default_to = {16.0f, 17.0f, 8.67f};
                        prim.sign_has_post = (mount == "standing") || !has_custom_bounds;
                    }
                    if (pj.contains("post") && pj["post"].is_boolean()) {
                        prim.sign_has_post = pj["post"].get<bool>();
                    }
                    if (pj.contains("post_width")) {
                        float pw = prim.post_width;
                        if (json_read_clamped_float(pj["post_width"], 0.25, 8.0, pw)) {
                            prim.post_width = pw;
                        }
                    }
                    if (pj.contains("post_texture") && pj["post_texture"].is_string()) {
                        prim.post_texture = normalize_id(pj["post_texture"].get<std::string>());
                    }
                }

                prim.from = read_vec3(pj, "from", default_from);
                prim.to = read_vec3(pj, "to", default_to);
                for (std::size_t ax = 0; ax < 3; ++ax) {
                    if (prim.from[ax] > prim.to[ax]) {
                        std::swap(prim.from[ax], prim.to[ax]);
                    }
                }
                prim.center = read_vec3(pj, "center", {8.0f, 8.0f, 8.0f});
                prim.origin = read_vec3(pj, "origin", {8.0f, 8.0f, 8.0f});
                prim.rotation_deg = read_rotation_deg(pj);
                if (pj.contains("radius")) {
                    float r = prim.radius;
                    if (json_read_clamped_float(pj["radius"], 0.05, 32.0, r)) prim.radius = r;
                }
                if (pj.contains("height")) {
                    float h = prim.height;
                    if (json_read_clamped_float(pj["height"], 0.05, 48.0, h)) prim.height = h;
                }
                if (pj.contains("axis") && pj["axis"].is_string()) {
                    const auto ax = pj["axis"].get<std::string>();
                    if (!ax.empty()) {
                        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ax[0])));
                        if (c == 'x' || c == 'y' || c == 'z') prim.axis = c;
                    }
                }
                if (pj.contains("segments")) {
                    std::int64_t seg = 0;
                    if (json_read_int64_safe(pj["segments"], seg)) {
                        prim.segments = static_cast<int>(std::clamp<std::int64_t>(seg, 4, 24));
                    } else if (pj["segments"].is_number_unsigned()) {
                        prim.segments = 24;
                    }
                }
                if (pj.contains("texture") && pj["texture"].is_string()) {
                    prim.texture = normalize_id(pj["texture"].get<std::string>());
                }
                if (pj.contains("faces") && pj["faces"].is_object()) {
                    for (auto fit = pj["faces"].begin(); fit != pj["faces"].end(); ++fit) {
                        const std::string fkey = to_lower_ascii(fit.key());
                        std::string tex_val;
                        if (fit.value().is_string()) {
                            tex_val = normalize_id(fit.value().get<std::string>());
                        } else if (fit.value().is_object() &&
                                   fit.value().contains("texture") &&
                                   fit.value()["texture"].is_string()) {
                            tex_val = normalize_id(fit.value()["texture"].get<std::string>());
                        }
                        if (tex_val.empty()) continue;

                        const int fi = parse_face_index(fkey);
                        if (fi >= 0) {
                            prim.face_textures[static_cast<std::size_t>(fi)] = std::move(tex_val);
                        } else if (fkey == "front" && prim.face_textures[2].empty()) {
                            prim.face_textures[2] = std::move(tex_val);
                        } else if (fkey == "back" && prim.face_textures[3].empty()) {
                            prim.face_textures[3] = std::move(tex_val);
                        } else if (fkey == "all" && prim.texture.empty()) {
                            prim.texture = std::move(tex_val);
                        }
                    }
                }
                if (pj.contains("tint")) {
                    prim.tint = parse_tint_spec(pj["tint"]);
                }
                if (pj.contains("alpha")) {
                    prim.alpha = parse_alpha_class(pj["alpha"]);
                }
                if (pj.contains("emissive")) {
                    std::int64_t em = 0;
                    if (json_read_int64_safe(pj["emissive"], em)) {
                        prim.emissive = static_cast<std::uint8_t>(std::clamp<std::int64_t>(em, 0, 15));
                    } else if (pj["emissive"].is_number_unsigned()) {
                        prim.emissive = 15;
                    }
                }
                rule.primitives.push_back(std::move(prim));
            }
            if (!rule.primitives.empty()) {
                geometry_templates_[key] = std::move(rule);
                hidden_technical_blocks_.erase(key);
                block_aliases_.erase(key);
                ++added;
            }
        }
    }

    if (added > 0) {
        loaded_sources_.emplace_back(source_name);
    }
    return added;
    } catch (const std::exception& e) {
        return io::make_error("Failed parsing mmep_adapter " + std::string(source_name) + ": " + e.what());
    } catch (...) {
        return io::make_error("Unknown error parsing mmep_adapter: " + std::string(source_name));
    }
}

std::size_t ModAdapterRegistry::load_from_vfs(const AssetVfs& vfs) {
    std::size_t total = 0;
    // Merge adapters per source in strict lowest->highest layer priority order:
    // within each source, `assets/<ns>/mmep_adapter.json` runs before root `mmep_adapter.json`,
    // and higher-priority resource packs always override lower-priority mods.
    for (const auto& doc : vfs.read_all_adapter_documents()) {
        if (auto cnt = load_from_json(doc.content, "vfs:" + doc.source_id + ":" + doc.vfs_path)) {
            total += cnt.value();
        }
    }
    return total;
}

std::size_t ModAdapterRegistry::load_from_directory(const std::filesystem::path& dir) {
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec) || ec) {
        return 0;
    }
    std::vector<std::filesystem::path> json_files;
    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        std::error_code fec;
        if (!it->is_symlink(fec) && !fec && it->is_regular_file(fec) && !fec &&
            to_lower_ascii(io::path_to_utf8(it->path().extension())) == ".json") {
            json_files.push_back(it->path());
        }
    }
    std::sort(json_files.begin(), json_files.end());

    constexpr std::size_t kMaxAdapterBytes = 4ULL * 1024ULL * 1024ULL;
    std::size_t total = 0;
    for (const auto& f : json_files) {
        std::error_code sec;
        const std::uint64_t fsz = std::filesystem::file_size(f, sec);
        if (sec || fsz == 0 || fsz > kMaxAdapterBytes) {
            continue;
        }
        std::ifstream in(f, std::ios::binary);
        if (!in) continue;
        std::string content;
        content.resize(kMaxAdapterBytes + 1);
        in.read(content.data(), static_cast<std::streamsize>(kMaxAdapterBytes + 1));
        const std::streamsize nread = in.gcount();
        if (nread <= 0 || static_cast<std::size_t>(nread) > kMaxAdapterBytes) {
            continue;
        }
        content.resize(static_cast<std::size_t>(nread));
        if (auto cnt = load_from_json(content, io::path_to_utf8(f))) {
            total += cnt.value();
        }
    }
    return total;
}

const BlockAliasRule* ModAdapterRegistry::find_block_alias(std::string_view block_id) const noexcept {
    if (block_aliases_.empty() || block_id.empty()) return nullptr;
    if (is_already_normalized_id(block_id)) {
        if (auto it = block_aliases_.find(block_id); it != block_aliases_.end()) {
            return &it->second;
        }
        return nullptr;
    }
    try {
        const std::string key = normalize_id(block_id);
        if (auto it = block_aliases_.find(key); it != block_aliases_.end()) {
            return &it->second;
        }
    } catch (...) {}
    return nullptr;
}

std::optional<std::string_view> ModAdapterRegistry::find_texture_alias(std::string_view texture_id) const noexcept {
    if (texture_aliases_.empty() || texture_id.empty()) return std::nullopt;
    if (is_already_normalized_id(texture_id)) {
        if (auto it = texture_aliases_.find(texture_id); it != texture_aliases_.end()) {
            return it->second;
        }
        return std::nullopt;
    }
    try {
        const std::string key = normalize_id(texture_id);
        if (auto it = texture_aliases_.find(key); it != texture_aliases_.end()) {
            return it->second;
        }
    } catch (...) {}
    return std::nullopt;
}

const AdapterTintSpec* ModAdapterRegistry::find_block_tint(std::string_view block_id) const noexcept {
    if (block_tints_.empty() || block_id.empty()) return nullptr;
    if (is_already_normalized_id(block_id)) {
        if (auto it = block_tints_.find(block_id); it != block_tints_.end()) {
            return &it->second;
        }
        return nullptr;
    }
    try {
        const std::string key = normalize_id(block_id);
        if (auto it = block_tints_.find(key); it != block_tints_.end()) {
            return &it->second;
        }
    } catch (...) {}
    return nullptr;
}

std::optional<AlphaClass> ModAdapterRegistry::find_alpha_override(std::string_view block_id) const noexcept {
    if (alpha_overrides_.empty() || block_id.empty()) return std::nullopt;
    if (is_already_normalized_id(block_id)) {
        if (auto it = alpha_overrides_.find(block_id); it != alpha_overrides_.end()) {
            return it->second;
        }
        return std::nullopt;
    }
    try {
        const std::string key = normalize_id(block_id);
        if (auto it = alpha_overrides_.find(key); it != alpha_overrides_.end()) {
            return it->second;
        }
    } catch (...) {}
    return std::nullopt;
}

bool ModAdapterRegistry::is_hidden_technical_block(std::string_view block_id) const noexcept {
    if (hidden_technical_blocks_.empty() || block_id.empty()) return false;
    if (is_already_normalized_id(block_id)) {
        return hidden_technical_blocks_.contains(block_id);
    }
    try {
        return hidden_technical_blocks_.contains(normalize_id(block_id));
    } catch (...) {
        return false;
    }
}

const ParametricGeometryRule* ModAdapterRegistry::find_geometry_template(std::string_view block_id) const noexcept {
    if (geometry_templates_.empty() || block_id.empty()) return nullptr;
    if (is_already_normalized_id(block_id)) {
        if (auto it = geometry_templates_.find(block_id); it != geometry_templates_.end()) {
            return &it->second;
        }
        return nullptr;
    }
    try {
        const std::string key = normalize_id(block_id);
        if (auto it = geometry_templates_.find(key); it != geometry_templates_.end()) {
            return &it->second;
        }
    } catch (...) {}
    return nullptr;
}

std::size_t ModAdapterRegistry::total_rule_count() const noexcept {
    return block_aliases_.size() +
           texture_aliases_.size() +
           block_tints_.size() +
           alpha_overrides_.size() +
           hidden_technical_blocks_.size() +
           geometry_templates_.size();
}

std::string generate_missing_blocks_adapter_template_v2(
    const std::map<std::string, std::size_t>& missing_block_counts) {
    nlohmann::json root = nlohmann::json::object();
    root["schema_version"] = 2;
    root["hidden_technical_blocks"] = nlohmann::json::array();
    root["block_aliases"] = nlohmann::json::object();
    root["texture_aliases"] = nlohmann::json::object();
    root["block_tints"] = nlohmann::json::object();
    root["alpha_overrides"] = nlohmann::json::object();

    nlohmann::json templates = nlohmann::json::object();

    for (const auto& [raw_id, count] : missing_block_counts) {
        (void)count;
        const std::string id = normalize_id(raw_id);
        if (id.empty()) {
            continue;
        }
        std::string_view path = id;
        if (const auto colon = id.find(':'); colon != std::string_view::npos) {
            path = std::string_view(id).substr(colon + 1);
        }

        nlohmann::json rule = nlohmann::json::object();
        nlohmann::json prim = nlohmann::json::object();

        const bool is_wall_sign =
            (path.find("wall_sign") != std::string_view::npos) ||
            (path.find("wall_plaque") != std::string_view::npos);
        const bool is_hanging_sign =
            (path.find("hanging_sign") != std::string_view::npos) ||
            (path.find("hanging_canvas_sign") != std::string_view::npos);
        const bool is_sign =
            is_wall_sign || is_hanging_sign ||
            path.ends_with("_sign") ||
            (path.find("sign_board") != std::string_view::npos) ||
            (path.find("signboard") != std::string_view::npos);
        const bool is_roof =
            (path.find("roof") != std::string_view::npos) ||
            (path.find("slope") != std::string_view::npos);
        const bool is_cyl =
            (path.find("pipe") != std::string_view::npos) ||
            (path.find("pillar") != std::string_view::npos) ||
            (path.find("column") != std::string_view::npos) ||
            (path.find("shaft") != std::string_view::npos) ||
            path.ends_with("_post") ||
            path.ends_with("_pole");

        if (is_sign) {
            rule["facing_rotate"] = true;
            rule["full_opaque"] = false;
            prim["type"] = "sign_board";
            if (is_wall_sign) {
                prim["mount"] = "wall";
                prim["post"] = false;
            } else if (is_hanging_sign) {
                prim["mount"] = "hanging";
                prim["post"] = false;
            } else {
                prim["mount"] = "standing";
                prim["post"] = true;
            }
            prim["rotation_deg"] = nlohmann::json::array({0, 0, 0});
            prim["texture"] = "minecraft:block/oak_planks";
            prim["faces"] = nlohmann::json{
                {"north", "minecraft:block/oak_planks"},
                {"south", "minecraft:block/oak_planks"},
            };
        } else if (is_roof) {
            rule["facing_rotate"] = true;
            rule["full_opaque"] = false;
            prim["type"] = "sloped_roof";
            prim["from"] = nlohmann::json::array({0, 0, 0});
            prim["to"] = nlohmann::json::array({16, 16, 16});
            prim["rotation_deg"] = nlohmann::json::array({0, 0, 0});
            prim["texture"] = "minecraft:block/deepslate_tiles";
            prim["faces"] = nlohmann::json{
                {"up", "minecraft:block/deepslate_tiles"},
                {"down", "minecraft:block/oak_planks"},
            };
        } else if (is_cyl) {
            rule["facing_rotate"] = false;
            rule["full_opaque"] = false;
            prim["type"] = "cylinder";
            prim["center"] = nlohmann::json::array({8, 8, 8});
            prim["radius"] = 4.0;
            prim["height"] = 16.0;
            prim["axis"] = "y";
            prim["segments"] = 12;
            prim["rotation_deg"] = nlohmann::json::array({0, 0, 0});
            prim["texture"] = "minecraft:block/stone";
        } else {
            rule["facing_rotate"] = false;
            rule["full_opaque"] = true;
            prim["type"] = "box";
            prim["from"] = nlohmann::json::array({0, 0, 0});
            prim["to"] = nlohmann::json::array({16, 16, 16});
            prim["rotation_deg"] = nlohmann::json::array({0, 0, 0});
            prim["texture"] = "minecraft:block/stone";
            prim["faces"] = nlohmann::json{
                {"up", "minecraft:block/stone"},
                {"down", "minecraft:block/stone"},
                {"north", "minecraft:block/stone"},
                {"south", "minecraft:block/stone"},
                {"east", "minecraft:block/stone"},
                {"west", "minecraft:block/stone"},
            };
        }

        rule["primitives"] = nlohmann::json::array({std::move(prim)});
        templates[id] = std::move(rule);
    }

    root["geometry_templates"] = std::move(templates);
    return root.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

} // namespace mmep::assets
