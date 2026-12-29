// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/block_model.hpp"
#include "mmep/assets/obj_loader.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace mmep::assets {
namespace {

constexpr int kMaxParentDepth = 32;
constexpr int kMaxTextureHops = 16;

std::string normalize_resource_id(std::string_view raw) {
    if (raw.find(':') != std::string_view::npos) {
        return std::string(raw);
    }
    return "minecraft:" + std::string(raw);
}

std::string json_scalar_to_string(const nlohmann::json& j) {
    if (j.is_string()) {
        return j.get<std::string>();
    }
    if (j.is_boolean()) {
        return j.get<bool>() ? "true" : "false";
    }
    if (j.is_number_integer()) {
        return std::to_string(j.get<std::int64_t>());
    }
    return {};
}

std::array<float, 4> compute_default_uv(
    const std::array<float, 3>& from,
    const std::array<float, 3>& to,
    Direction dir) noexcept {
    switch (dir) {
        case Direction::Down:  return {from[0], 16.0f - to[2], to[0], 16.0f - from[2]};
        case Direction::Up:    return {from[0], from[2], to[0], to[2]};
        case Direction::North: return {16.0f - to[0], 16.0f - to[1], 16.0f - from[0], 16.0f - from[1]};
        case Direction::South: return {from[0], 16.0f - to[1], to[0], 16.0f - from[1]};
        case Direction::West:  return {from[2], 16.0f - to[1], to[2], 16.0f - from[1]};
        case Direction::East:  return {16.0f - to[2], 16.0f - to[1], 16.0f - from[2], 16.0f - from[1]};
    }
    return {0.0f, 0.0f, 16.0f, 16.0f};
}

std::pair<std::string, bool> resolve_texture_ref(
    std::string_view ref,
    const std::unordered_map<std::string, std::string>& textures,
    const std::unordered_set<std::string>& force_translucent_keys) {
    std::string current(ref);
    bool force_translucent = false;
    for (int hop = 0; hop < kMaxTextureHops; ++hop) {
        if (current.empty()) {
            return {{}, force_translucent};
        }
        if (current.front() != '#') {
            // Vanilla quirk (e.g. minecraft:block/heavy_core.json uses "texture": "all" without '#'):
            // if a bare identifier matches a key in the model's textures map, resolve it as a variable.
            if (current.find('/') == std::string::npos && current.find(':') == std::string::npos) {
                if (auto bare_it = textures.find(current); bare_it != textures.end()) {
                    if (force_translucent_keys.contains(current)) {
                        force_translucent = true;
                    }
                    current = bare_it->second;
                    continue;
                }
            }
            return {normalize_resource_id(current), force_translucent};
        }
        const std::string key = current.substr(1);
        if (force_translucent_keys.contains(key)) {
            force_translucent = true;
        }
        auto it = textures.find(key);
        if (it == textures.end()) {
            return {current, force_translucent}; // Unresolved placeholder
        }
        current = it->second;
    }
    return {current, force_translucent};
}

bool approx_eq(float a, float b) noexcept {
    return std::fabs(a - b) <= 1e-3f;
}

bool compute_is_full_opaque_cube(const BlockModel& model) noexcept {
    for (const auto& elem : model.elements) {
        if (elem.rotation.has_value()) {
            const auto& r = *elem.rotation;
            const bool has_rot = r.is_euler
                ? (!approx_eq(r.euler_deg[0], 0.0f) || !approx_eq(r.euler_deg[1], 0.0f) || !approx_eq(r.euler_deg[2], 0.0f))
                : !approx_eq(r.angle, 0.0f);
            if (has_rot) {
                continue;
            }
        }
        const bool full_bounds =
            approx_eq(elem.from[0], 0.0f) && approx_eq(elem.from[1], 0.0f) && approx_eq(elem.from[2], 0.0f) &&
            approx_eq(elem.to[0], 16.0f) && approx_eq(elem.to[1], 16.0f) && approx_eq(elem.to[2], 16.0f);
        if (!full_bounds) {
            continue;
        }
        bool all_faces = true;
        for (const auto& f : elem.faces) {
            if (!f.has_value()) {
                all_faces = false;
                break;
            }
        }
        if (all_faces) {
            return true;
        }
    }
    return false;
}

namespace {

float json_float_or(const nlohmann::json& j, float def) noexcept {
    if (j.is_number()) {
        const double d = j.get<double>();
        if (std::isfinite(d) &&
            std::fabs(d) <= static_cast<double>(std::numeric_limits<float>::max())) {
            return static_cast<float>(d);
        }
    }
    return def;
}

int json_int_field(const nlohmann::json& obj, const char* key, int def) noexcept {
    if (!obj.is_object()) return def;
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_number()) return def;
    if (it->is_number_unsigned()) {
        const auto u = it->get<std::uint64_t>();
        if (u >= static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            return std::numeric_limits<int>::max();
        }
        return static_cast<int>(u);
    }
    if (it->is_number_integer()) {
        const auto v = it->get<std::int64_t>();
        return static_cast<int>(std::clamp<std::int64_t>(
            v, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
    }
    const double d = it->get<double>();
    if (!std::isfinite(d)) return def;
    if (d <= static_cast<double>(std::numeric_limits<int>::min())) return std::numeric_limits<int>::min();
    if (d >= static_cast<double>(std::numeric_limits<int>::max())) return std::numeric_limits<int>::max();
    return static_cast<int>(d);
}

float json_float_field(const nlohmann::json& obj, const char* key, float def) noexcept {
    if (!obj.is_object()) return def;
    auto it = obj.find(key);
    if (it != obj.end() && it->is_number()) {
        const double d = it->get<double>();
        if (std::isfinite(d) &&
            std::fabs(d) <= static_cast<double>(std::numeric_limits<float>::max())) {
            return static_cast<float>(d);
        }
    }
    return def;
}

bool json_bool_field(const nlohmann::json& obj, const char* key, bool def) noexcept {
    if (!obj.is_object()) return def;
    auto it = obj.find(key);
    if (it != obj.end() && it->is_boolean()) {
        return it->get<bool>();
    }
    return def;
}

std::string json_string_field(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return {};
    auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) {
        return it->get<std::string>();
    }
    return {};
}

std::optional<ModelElement> parse_model_element_json(const nlohmann::json& ej) {
    if (!ej.is_object()) {
        return std::nullopt;
    }
    ModelElement elem;
    if (ej.contains("from") && ej["from"].is_array() && ej["from"].size() == 3) {
        elem.from = {
            json_float_or(ej["from"][0], 0.0f),
            json_float_or(ej["from"][1], 0.0f),
            json_float_or(ej["from"][2], 0.0f)
        };
    }
    if (ej.contains("to") && ej["to"].is_array() && ej["to"].size() == 3) {
        elem.to = {
            json_float_or(ej["to"][0], 16.0f),
            json_float_or(ej["to"][1], 16.0f),
            json_float_or(ej["to"][2], 16.0f)
        };
    }
    elem.shade = json_bool_field(ej, "shade", true);
    if (ej.contains("shade_direction_override") && ej["shade_direction_override"].is_string()) {
        elem.shade_direction_override = parse_direction(ej["shade_direction_override"].get<std::string>());
        if (elem.shade_direction_override == Direction::Up) {
            elem.shade = false;
        }
    }
    elem.light_emission = std::clamp(json_int_field(ej, "light_emission", 0), 0, 15);

    if (ej.contains("rotation") && ej["rotation"].is_object()) {
        const auto& rj = ej["rotation"];
        ElementRotation rot;
        if (rj.contains("origin") && rj["origin"].is_array() && rj["origin"].size() == 3) {
            rot.origin = {
                json_float_or(rj["origin"][0], 8.0f),
                json_float_or(rj["origin"][1], 8.0f),
                json_float_or(rj["origin"][2], 8.0f)
            };
        }
        if (rj.contains("x") || rj.contains("y") || rj.contains("z")) {
            rot.is_euler = true;
            rot.euler_deg = {
                json_float_field(rj, "x", 0.0f),
                json_float_field(rj, "y", 0.0f),
                json_float_field(rj, "z", 0.0f)
            };
        } else {
            if (rj.contains("axis") && rj["axis"].is_string() && !rj["axis"].get<std::string>().empty()) {
                rot.axis = rj["axis"].get<std::string>()[0];
            }
            rot.angle = json_float_field(rj, "angle", 0.0f);
        }
        rot.rescale = json_bool_field(rj, "rescale", false);
        elem.rotation = rot;
    }

    if (ej.contains("faces") && ej["faces"].is_object()) {
        for (auto fit = ej["faces"].begin(); fit != ej["faces"].end(); ++fit) {
            const auto dir = parse_direction(fit.key());
            if (!dir || !fit.value().is_object()) {
                continue;
            }
            const auto& fj = fit.value();
            ModelFace face;
            if (fj.contains("uv") && fj["uv"].is_array() && fj["uv"].size() == 4) {
                face.uv = {
                    json_float_or(fj["uv"][0], 0.0f),
                    json_float_or(fj["uv"][1], 0.0f),
                    json_float_or(fj["uv"][2], 16.0f),
                    json_float_or(fj["uv"][3], 16.0f)
                };
            } else {
                face.uv = compute_default_uv(elem.from, elem.to, *dir);
            }
            face.raw_texture = json_string_field(fj, "texture");
            face.texture = face.raw_texture;
            if (fj.contains("cullface") && fj["cullface"].is_string()) {
                face.cullface = parse_direction(fj["cullface"].get<std::string>());
            }
            face.rotation = json_int_field(fj, "rotation", 0);
            face.tintindex = json_int_field(fj, "tintindex", -1);
            elem.faces[static_cast<std::size_t>(*dir)] = std::move(face);
        }
    }
    return elem;
}

} // namespace

ModelVariantRef parse_variant_ref(const nlohmann::json& j) {
    ModelVariantRef ref;
    if (!j.is_object()) {
        return ref;
    }
    if (const std::string m = json_string_field(j, "model"); !m.empty()) {
        ref.model_id = normalize_resource_id(m);
    }
    ref.x = json_int_field(j, "x", 0);
    ref.y = json_int_field(j, "y", 0);
    ref.z = json_int_field(j, "z", 0);
    ref.uvlock = json_bool_field(j, "uvlock", false);
    ref.weight = std::max(1, json_int_field(j, "weight", 1));
    return ref;
}

std::vector<ModelVariantRef> parse_variant_list(const nlohmann::json& j) {
    std::vector<ModelVariantRef> out;
    if (j.is_object()) {
        out.push_back(parse_variant_ref(j));
    } else if (j.is_array()) {
        for (const auto& item : j) {
            if (item.is_object()) {
                out.push_back(parse_variant_ref(item));
            }
        }
    }
    return out;
}

std::map<std::string, std::string> parse_variant_key(std::string_view key) {
    std::map<std::string, std::string> props;
    if (key.empty()) {
        return props;
    }
    std::size_t pos = 0;
    while (pos < key.size()) {
        std::size_t comma = key.find(',', pos);
        if (comma == std::string_view::npos) {
            comma = key.size();
        }
        const std::string_view pair = key.substr(pos, comma - pos);
        pos = (comma < key.size()) ? comma + 1 : comma;

        const auto eq = pair.find('=');
        if (eq != std::string_view::npos) {
            props.emplace(std::string(pair.substr(0, eq)), std::string(pair.substr(eq + 1)));
        }
    }
    return props;
}

bool value_matches_pipe_list(std::string_view actual, std::string_view allowed_pattern) {
    std::size_t pos = 0;
    while (pos <= allowed_pattern.size()) {
        std::size_t bar = allowed_pattern.find('|', pos);
        if (bar == std::string_view::npos) {
            bar = allowed_pattern.size();
        }
        if (allowed_pattern.substr(pos, bar - pos) == actual) {
            return true;
        }
        if (bar == allowed_pattern.size()) {
            break;
        }
        pos = bar + 1;
    }
    return false;
}

bool is_block_default_property_value(
    std::string_view block_id,
    std::string_view key,
    std::string_view val) noexcept;

bool pattern_matches_block_default(
    std::string_view block_id,
    std::string_view key,
    std::string_view allowed_pattern) noexcept {
    if (value_matches_pipe_list("false", allowed_pattern) ||
        value_matches_pipe_list("none", allowed_pattern)) {
        return true;
    }
    std::size_t pos = 0;
    while (pos <= allowed_pattern.size()) {
        std::size_t bar = allowed_pattern.find('|', pos);
        if (bar == std::string_view::npos) {
            bar = allowed_pattern.size();
        }
        const std::string_view token = allowed_pattern.substr(pos, bar - pos);
        if (!token.empty() && is_block_default_property_value(block_id, key, token)) {
            return true;
        }
        if (bar == allowed_pattern.size()) {
            break;
        }
        pos = bar + 1;
    }
    return false;
}

struct WhenCondition {
    enum class Kind { Always, MatchAllProps, OrGroup, AndGroup };
    Kind kind = Kind::Always;
    std::map<std::string, std::string> props;
    std::vector<WhenCondition> children;

    bool evaluate(const std::map<std::string, std::string>& state_props, std::string_view block_id) const {
        switch (kind) {
            case Kind::Always:
                return true;
            case Kind::MatchAllProps:
                for (const auto& [k, pattern] : props) {
                    auto it = state_props.find(k);
                    if (it == state_props.end()) {
                        if (!pattern_matches_block_default(block_id, k, pattern)) {
                            return false;
                        }
                    } else if (!value_matches_pipe_list(it->second, pattern)) {
                        return false;
                    }
                }
                return true;
            case Kind::OrGroup:
                for (const auto& child : children) {
                    if (child.evaluate(state_props, block_id)) {
                        return true;
                    }
                }
                return false;
            case Kind::AndGroup:
                for (const auto& child : children) {
                    if (!child.evaluate(state_props, block_id)) {
                        return false;
                    }
                }
                return true;
        }
        return false;
    }
};

WhenCondition parse_when_condition(
    const nlohmann::json& j,
    std::set<std::string>& relevant_out,
    int depth = 0) {
    WhenCondition cond;
    constexpr int kMaxWhenDepth = 16;
    if (depth > kMaxWhenDepth || !j.is_object() || j.empty()) {
        cond.kind = WhenCondition::Kind::Always;
        return cond;
    }

    std::vector<WhenCondition> parts;
    WhenCondition prop_cond;
    prop_cond.kind = WhenCondition::Kind::MatchAllProps;

    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.key() == "OR" && it.value().is_array()) {
            WhenCondition or_c;
            or_c.kind = WhenCondition::Kind::OrGroup;
            for (const auto& item : it.value()) {
                or_c.children.push_back(parse_when_condition(item, relevant_out, depth + 1));
            }
            parts.push_back(std::move(or_c));
        } else if (it.key() == "AND" && it.value().is_array()) {
            WhenCondition and_c;
            and_c.kind = WhenCondition::Kind::AndGroup;
            for (const auto& item : it.value()) {
                and_c.children.push_back(parse_when_condition(item, relevant_out, depth + 1));
            }
            parts.push_back(std::move(and_c));
        } else {
            relevant_out.insert(it.key());
            prop_cond.props.emplace(it.key(), json_scalar_to_string(it.value()));
        }
    }

    if (!prop_cond.props.empty()) {
        parts.push_back(std::move(prop_cond));
    }
    if (parts.empty()) {
        cond.kind = WhenCondition::Kind::Always;
        return cond;
    }
    if (parts.size() == 1) {
        return std::move(parts.front());
    }
    cond.kind = WhenCondition::Kind::AndGroup;
    cond.children = std::move(parts);
    return cond;
}


bool is_block_default_property_value(
    std::string_view block_id,
    std::string_view key,
    std::string_view val) noexcept {
    if (key == "facing") {
        // Blocks whose vanilla Minecraft default facing is UP (compact MC 26.3+ string palette omits default props!)
        if (block_id == "minecraft:end_rod" ||
            block_id == "minecraft:lightning_rod" ||
            block_id == "minecraft:amethyst_cluster" ||
            block_id == "minecraft:large_amethyst_bud" ||
            block_id == "minecraft:medium_amethyst_bud" ||
            block_id == "minecraft:small_amethyst_bud" ||
            block_id.ends_with("shulker_box")) {
            return val == "up";
        }
        if (block_id == "minecraft:hopper") {
            return val == "down";
        }
        if (block_id == "minecraft:observer") {
            return val == "south";
        }
        return val == "north";
    }
    if (key == "axis") {
        if (block_id == "minecraft:nether_portal") {
            return val == "x";
        }
        return val == "y";
    }
    if (key == "vertical_direction") return val == "up";
    if (key == "thickness") return val == "tip";
    if (key == "enabled") return val == "true";
    if (key == "lit") {
        if (block_id == "minecraft:redstone_torch" ||
            block_id == "minecraft:redstone_wall_torch" ||
            block_id == "minecraft:campfire" ||
            block_id == "minecraft:soul_campfire") {
            return val == "true";
        }
        return val == "false";
    }
    if (key == "half") return val == "bottom" || val == "lower";
    if (key == "type") return val == "bottom" || val == "single";
    if (key == "shape") return val == "straight" || val == "north_south";
    if (key == "face") return val == "wall";
    if (key == "hinge") return val == "left";
    if (key == "part") return val == "foot";
    if (key == "attachment") return val == "floor";
    if (key == "layers" || key == "eggs" || key == "pickles" || key == "candles" ||
        key == "flower_amount" || key == "segment_amount") {
        return val == "1";
    }
    if (key == "distance") return val == "7";
    if (key == "age" || key == "stage" || key == "level" || key == "power" ||
        key == "rotation" || key == "bites" || key == "moisture" || key == "delay") {
        return val == "0" || (key == "delay" && val == "1");
    }
    if (key == "north" || key == "south" || key == "east" || key == "west" ||
        key == "up" || key == "down") {
        if (key == "up" && block_id.ends_with("_wall")) {
            return val == "true";
        }
        return val == "false" || val == "none";
    }
    return val == "false";
}

const ModelVariantRef& pick_weighted_variant(
    const std::vector<ModelVariantRef>& list,
    std::uint64_t hash) noexcept {
    if (list.size() == 1) {
        return list.front();
    }
    std::uint64_t total_weight = 0;
    for (const auto& v : list) {
        total_weight += static_cast<std::uint64_t>(std::max(1, v.weight));
    }
    std::uint64_t pick = (total_weight > 0) ? (hash % total_weight) : 0;
    for (const auto& v : list) {
        const auto w = static_cast<std::uint64_t>(std::max(1, v.weight));
        if (pick < w) {
            return v;
        }
        pick -= w;
    }
    return list.back();
}

} // namespace

std::optional<Direction> parse_direction(std::string_view name) noexcept {
    if (name == "down")  return Direction::Down;
    if (name == "up")    return Direction::Up;
    if (name == "north") return Direction::North;
    if (name == "south") return Direction::South;
    if (name == "west")  return Direction::West;
    if (name == "east")  return Direction::East;
    return std::nullopt;
}

std::string_view direction_name(Direction dir) noexcept {
    switch (dir) {
        case Direction::Down:  return "down";
        case Direction::Up:    return "up";
        case Direction::North: return "north";
        case Direction::South: return "south";
        case Direction::West:  return "west";
        case Direction::East:  return "east";
    }
    return "up";
}

std::uint64_t hash_block_position(std::int32_t x, std::int32_t y, std::int32_t z) noexcept {
    // Deterministic SplitMix64 hash over world block coordinates
    std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) * 3129871ULL) ^
                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z)) * 116129781ULL) ^
                      static_cast<std::uint64_t>(static_cast<std::uint32_t>(y));
    h = (h ^ (h >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27U)) * 0x94D049BB133111EBULL;
    return h ^ (h >> 31U);
}

struct ModelResolver::ParsedBlockState {
    struct VariantRule {
        std::map<std::string, std::string> required_props;
        std::vector<ModelVariantRef> options;
    };
    struct MultipartRule {
        WhenCondition when;
        std::vector<ModelVariantRef> apply;
    };

    bool is_multipart = false;
    bool has_weighted_variants = false;
    std::vector<std::string> relevant_properties;
    std::vector<VariantRule> variants;
    std::vector<MultipartRule> multipart;
};

ModelResolver::ModelResolver(const AssetVfs& vfs) : vfs_(vfs) {}
ModelResolver::~ModelResolver() = default;

void ModelResolver::clear_cache() {
    std::lock_guard lock(mutex_);
    model_cache_.clear();
    blockstate_cache_.clear();
    appearance_cache_.clear();
}

io::Result<std::shared_ptr<const BlockModel>> ModelResolver::load_model(std::string_view model_id) {
    std::lock_guard lock(mutex_);
    return load_model_locked(model_id, 0);
}

io::Result<std::shared_ptr<const BlockModel>> ModelResolver::load_model_locked(
    std::string_view raw_model_id,
    int depth) {
    if (depth > kMaxParentDepth) {
        return io::make_error("Model parent inheritance cycle or depth > 32: " + std::string(raw_model_id));
    }

    const std::string model_id = normalize_resource_id(raw_model_id);
    if (auto it = model_cache_.find(model_id); it != model_cache_.end()) {
        return it->second;
    }
    if (!active_model_stack_.insert(model_id).second) {
        return io::make_error("Model reference cycle detected: " + model_id);
    }
    struct ActiveModelPop {
        std::unordered_set<std::string>& stack;
        const std::string& id;
        ~ActiveModelPop() { stack.erase(id); }
    } pop_guard{active_model_stack_, model_id};

    std::string vfs_path = resource_location_to_vfs_path(model_id, "assets", "models", ".json");
    auto text_res = vfs_.read_string(vfs_path);
    if (!text_res) {
        // Legacy/ported mods (e.g. NiftyBlocks) sometimes omit `block/` in blockstate model refs (`mod:name`).
        const auto colon = model_id.find(':');
        if (colon != std::string::npos && model_id.find('/', colon + 1) == std::string::npos) {
            const std::string block_model_id =
                model_id.substr(0, colon + 1) + "block/" + model_id.substr(colon + 1);
            const std::string fallback_path =
                resource_location_to_vfs_path(block_model_id, "assets", "models", ".json");
            if (auto fb_res = vfs_.read_string(fallback_path)) {
                vfs_path = fallback_path;
                text_res = std::move(fb_res);
            }
        }
    }
    if (!text_res) {
        return text_res.error();
    }

    try {
    nlohmann::json j = nlohmann::json::parse(text_res.value());
    if (!j.is_object()) {
        return io::make_error("Model JSON root is not an object: " + vfs_path);
    }

    auto model = std::make_shared<BlockModel>();
    model->id = model_id;

    // 1. Inherit parent model if specified
    if (j.contains("parent") && j["parent"].is_string()) {
        const std::string parent_id = j["parent"].get<std::string>();
        if (parent_id != "builtin/generated" && parent_id != "builtin/entity" &&
            parent_id != "minecraft:builtin/generated" && parent_id != "minecraft:builtin/entity") {
            auto parent_res = load_model_locked(parent_id, depth + 1);
            if (parent_res) {
                const BlockModel& parent = *parent_res.value();
                model->ambient_occlusion = parent.ambient_occlusion;
                model->raw_textures = !parent.raw_textures.empty() ? parent.raw_textures : parent.textures;
                model->textures = model->raw_textures;
                model->force_translucent_textures = parent.force_translucent_textures;
                model->elements = parent.elements;
                model->obj_triangles = parent.obj_triangles;
            }
        }
    }

    if (j.contains("ambientocclusion") && j["ambientocclusion"].is_boolean()) {
        model->ambient_occlusion = j["ambientocclusion"].get<bool>();
    }

    // 2. Merge child texture definitions (supports both string and MC 26.x object {sprite, force_translucent})
    if (j.contains("textures") && j["textures"].is_object()) {
        for (auto it = j["textures"].begin(); it != j["textures"].end(); ++it) {
            if (it.value().is_string()) {
                const std::string val = it.value().get<std::string>();
                model->raw_textures[it.key()] = val;
                model->textures[it.key()] = val;
                model->force_translucent_textures.erase(it.key());
            } else if (it.value().is_object()) {
                const auto& tobj = it.value();
                if (tobj.contains("sprite") && tobj["sprite"].is_string()) {
                    const std::string val = tobj["sprite"].get<std::string>();
                    model->raw_textures[it.key()] = val;
                    model->textures[it.key()] = val;
                }
                if (json_bool_field(tobj, "force_translucent", false)) {
                    model->force_translucent_textures.insert(it.key());
                } else {
                    model->force_translucent_textures.erase(it.key());
                }
            }
        }
    }

    // 3. Parse Forge / NeoForge custom model loaders: obj, composite, elements, separate_transforms
    // Guard against exponential DAG expansion bombs (e.g. 30-level binary composite DAG -> 2^30 elements).
    constexpr std::size_t kMaxModelElements = 8192;
    constexpr std::size_t kMaxModelObjTriangles = 200'000;
    // Helper to load Wavefront OBJ + sibling .mtl `map_Kd` definitions into a BlockModel.
    auto load_obj_with_mtl = [&](const std::string& obj_loc, bool flip_v, BlockModel& dst_model) {
        std::string obj_path = resource_location_to_vfs_path(obj_loc, "assets", "", "");
        if (!vfs_.exists(obj_path)) {
            obj_path = resource_location_to_vfs_path(obj_loc, "assets", "models", "");
        }
        auto obj_text = vfs_.read_string(obj_path);
        if (!obj_text) {
            return;
        }
        // Parse any sibling `mtllib` files so `usemtl` names resolve to `#texture` keys or resource IDs!
        std::string obj_dir;
        if (const auto last_slash = obj_path.rfind('/'); last_slash != std::string::npos) {
            obj_dir = obj_path.substr(0, last_slash + 1);
        }
        for (const auto& mtl_file : extract_obj_mtllibs(obj_text.value())) {
            std::string mtl_path;
            if (mtl_file.find(':') != std::string::npos) {
                mtl_path = resource_location_to_vfs_path(mtl_file, "assets", "", "");
                if (!vfs_.exists(mtl_path)) {
                    mtl_path = resource_location_to_vfs_path(mtl_file, "assets", "models", "");
                }
            } else {
                mtl_path = obj_dir + mtl_file;
            }
            if (auto mtl_text = vfs_.read_string(mtl_path)) {
                for (const auto& [mname, map_kd] : parse_wavefront_mtl(mtl_text.value())) {
                    dst_model.raw_textures.try_emplace(mname, map_kd);
                    dst_model.textures.try_emplace(mname, map_kd);
                }
            }
        }
        if (auto tris = parse_wavefront_obj(obj_text.value(), flip_v)) {
            for (auto& tri : tris.value()) {
                if (dst_model.obj_triangles.size() >= kMaxModelObjTriangles) break;
                dst_model.obj_triangles.push_back(std::move(tri));
            }
        }
    };

    if (j.contains("loader") && j["loader"].is_string()) {
        const std::string loader = j["loader"].get<std::string>();
        model->custom_loader = loader;
        if ((loader == "neoforge:obj" || loader == "forge:obj") &&
            j.contains("model") && j["model"].is_string()) {
            const std::string obj_loc = j["model"].get<std::string>();
            const bool flip_v = json_bool_field(j, "flip_v", true);
            model->obj_triangles.clear();
            load_obj_with_mtl(obj_loc, flip_v, *model);
        } else if ((loader == "neoforge:composite" || loader == "forge:composite") &&
                   j.contains("children") && j["children"].is_object()) {
            // Merge each child inline JSON (resolving its own #textures before merge to avoid collisions)
            for (auto cit = j["children"].begin(); cit != j["children"].end(); ++cit) {
                if (!cit.value().is_object()) {
                    continue;
                }
                if (model->elements.size() >= kMaxModelElements &&
                    model->obj_triangles.size() >= kMaxModelObjTriangles) {
                    break;
                }
                const auto& cj = cit.value();
                const std::string child_key = cit.key();
                const bool has_custom_loader = cj.contains("loader") && cj["loader"].is_string();
                const bool is_external_json_child =
                    !has_custom_loader &&
                    cj.contains("model") && cj["model"].is_string() &&
                    !cj.contains("elements") &&
                    !cj["model"].get<std::string>().ends_with(".obj");

                auto merge_child_obj_triangles = [&](const BlockModel& src_child) {
                    for (auto tri : src_child.obj_triangles) {
                        if (model->obj_triangles.size() >= kMaxModelObjTriangles) break;
                        if (!tri.material.empty()) {
                            const std::string scoped_mat = child_key + "::" + tri.material;
                            auto tit = src_child.textures.find(tri.material);
                            if (tit != src_child.textures.end() && !tit->second.empty()) {
                                auto [rt, ft] = resolve_texture_ref(
                                    tit->second, src_child.textures, src_child.force_translucent_textures);
                                if (!rt.empty() && rt.front() != '#') {
                                    model->raw_textures[scoped_mat] = rt;
                                    model->textures[scoped_mat] = std::move(rt);
                                    if (ft) {
                                        model->force_translucent_textures.insert(scoped_mat);
                                    }
                                    tri.material = scoped_mat;
                                }
                            }
                        }
                        model->obj_triangles.push_back(std::move(tri));
                    }
                };

                if (is_external_json_child) {
                    if (auto cm = load_model_locked(cj["model"].get<std::string>(), depth + 1)) {
                        for (const auto& elem : cm.value()->elements) {
                            if (model->elements.size() >= kMaxModelElements) break;
                            model->elements.push_back(elem);
                        }
                        merge_child_obj_triangles(*cm.value());
                    }
                    continue;
                }
                auto child_model = std::make_shared<BlockModel>();
                child_model->raw_textures = model->raw_textures;
                child_model->textures = model->raw_textures;
                child_model->force_translucent_textures = model->force_translucent_textures;
                if (cj.contains("parent") && cj["parent"].is_string()) {
                    const std::string pid = cj["parent"].get<std::string>();
                    if (pid != "builtin/generated" && pid != "builtin/entity" &&
                        pid != "minecraft:builtin/generated" && pid != "minecraft:builtin/entity") {
                        if (auto pr = load_model_locked(pid, depth + 1)) {
                            const auto& pt = !pr.value()->raw_textures.empty()
                                ? pr.value()->raw_textures
                                : pr.value()->textures;
                            for (const auto& [tk, tv] : pt) {
                                child_model->raw_textures.try_emplace(tk, tv);
                                child_model->textures.try_emplace(tk, tv);
                            }
                            for (const auto& ftk : pr.value()->force_translucent_textures) {
                                child_model->force_translucent_textures.insert(ftk);
                            }
                            child_model->elements = pr.value()->elements;
                            child_model->obj_triangles = pr.value()->obj_triangles;
                        }
                    }
                }
                if (cj.contains("textures") && cj["textures"].is_object()) {
                    for (auto tit = cj["textures"].begin(); tit != cj["textures"].end(); ++tit) {
                        if (tit.value().is_string()) {
                            const std::string val = tit.value().get<std::string>();
                            child_model->raw_textures[tit.key()] = val;
                            child_model->textures[tit.key()] = val;
                            child_model->force_translucent_textures.erase(tit.key());
                        } else if (tit.value().is_object() && tit.value().contains("sprite") &&
                                   tit.value()["sprite"].is_string()) {
                            const std::string val = tit.value()["sprite"].get<std::string>();
                            child_model->raw_textures[tit.key()] = val;
                            child_model->textures[tit.key()] = val;
                            if (json_bool_field(tit.value(), "force_translucent", false)) {
                                child_model->force_translucent_textures.insert(tit.key());
                            } else {
                                child_model->force_translucent_textures.erase(tit.key());
                            }
                        }
                    }
                }
                if (has_custom_loader) {
                    const std::string cl = cj["loader"].get<std::string>();
                    if ((cl == "neoforge:obj" || cl == "forge:obj") &&
                        cj.contains("model") && cj["model"].is_string()) {
                        const std::string obj_loc = cj["model"].get<std::string>();
                        const bool flip_v = json_bool_field(cj, "flip_v", true);
                        load_obj_with_mtl(obj_loc, flip_v, *child_model);
                    }
                }
                for (const auto& [mname, mval] : child_model->textures) {
                    auto [rt, ft] = resolve_texture_ref(
                        mval, child_model->textures, child_model->force_translucent_textures);
                    if (!rt.empty() && rt.front() != '#') {
                        if (model->textures.try_emplace(mname, rt).second) {
                            model->raw_textures.try_emplace(mname, std::move(rt));
                            if (ft) {
                                model->force_translucent_textures.insert(mname);
                            }
                        }
                    }
                }
                if (cj.contains("elements") && cj["elements"].is_array()) {
                    child_model->elements.clear();
                    for (const auto& ej : cj["elements"]) {
                        if (child_model->elements.size() >= kMaxModelElements) break;
                        if (auto parsed_elem = parse_model_element_json(ej)) {
                            child_model->elements.push_back(std::move(*parsed_elem));
                        }
                    }
                }
                for (auto& elem : child_model->elements) {
                    if (model->elements.size() >= kMaxModelElements) break;
                    for (auto& face_opt : elem.faces) {
                        if (face_opt.has_value()) {
                            const std::string_view src_ref =
                                !face_opt->raw_texture.empty() ? std::string_view(face_opt->raw_texture)
                                                               : std::string_view(face_opt->texture);
                            auto [rt, ft] = resolve_texture_ref(
                                src_ref, child_model->textures, child_model->force_translucent_textures);
                            face_opt->texture = std::move(rt);
                            face_opt->raw_texture.clear();
                            face_opt->force_translucent = ft;
                        }
                    }
                    model->elements.push_back(std::move(elem));
                }
                merge_child_obj_triangles(*child_model);
            }
        } else if ((loader == "neoforge:separate_transforms" || loader == "forge:separate_transforms") &&
                   j.contains("base") && j["base"].is_object()) {
            const auto& bj = j["base"];
            if (bj.contains("parent") && bj["parent"].is_string()) {
                if (auto pr = load_model_locked(bj["parent"].get<std::string>(), depth + 1)) {
                    const auto& pt = !pr.value()->raw_textures.empty()
                        ? pr.value()->raw_textures
                        : pr.value()->textures;
                    for (const auto& [tk, tv] : pt) {
                        model->raw_textures.try_emplace(tk, tv);
                        model->textures.try_emplace(tk, tv);
                    }
                    for (const auto& ftk : pr.value()->force_translucent_textures) {
                        model->force_translucent_textures.insert(ftk);
                    }
                    model->elements = pr.value()->elements;
                    model->obj_triangles = pr.value()->obj_triangles;
                }
            }
            if (bj.contains("textures") && bj["textures"].is_object()) {
                for (auto tit = bj["textures"].begin(); tit != bj["textures"].end(); ++tit) {
                    if (tit.value().is_string()) {
                        const std::string val = tit.value().get<std::string>();
                        model->raw_textures[tit.key()] = val;
                        model->textures[tit.key()] = val;
                        model->force_translucent_textures.erase(tit.key());
                    } else if (tit.value().is_object() && tit.value().contains("sprite") &&
                               tit.value()["sprite"].is_string()) {
                        const std::string val = tit.value()["sprite"].get<std::string>();
                        model->raw_textures[tit.key()] = val;
                        model->textures[tit.key()] = val;
                        if (json_bool_field(tit.value(), "force_translucent", false)) {
                            model->force_translucent_textures.insert(tit.key());
                        } else {
                            model->force_translucent_textures.erase(tit.key());
                        }
                    }
                }
            }
            if (bj.contains("loader") && bj["loader"].is_string()) {
                const std::string bl = bj["loader"].get<std::string>();
                if ((bl == "neoforge:obj" || bl == "forge:obj") &&
                    bj.contains("model") && bj["model"].is_string()) {
                    const std::string obj_loc = bj["model"].get<std::string>();
                    const bool flip_v = json_bool_field(bj, "flip_v", true);
                    model->obj_triangles.clear();
                    load_obj_with_mtl(obj_loc, flip_v, *model);
                }
            }
            if (bj.contains("elements") && bj["elements"].is_array()) {
                model->elements.clear();
                for (const auto& ej : bj["elements"]) {
                    if (model->elements.size() >= kMaxModelElements) break;
                    if (auto parsed_elem = parse_model_element_json(ej)) {
                        model->elements.push_back(std::move(*parsed_elem));
                    }
                }
            }
        } else if (loader == "buildersdelight:connectedblockloader" ||
                   loader == "buildersdelight:connectedpaneloader") {
            // BuildersDelight omits `textures` in connected model JSONs and derives texture IDs from the
            // model path (e.g. `buildersdelight:block/glass_2` + optional `_top` for top/bottom or pane edges).
            const bool is_pane = (loader == "buildersdelight:connectedpaneloader");
            std::string base_tex = model_id;
            if (is_pane) {
                // Pane models are named `*_glass_pane_N` while their base texture is `*_glass_N`
                const auto pane_pos = base_tex.find("_pane");
                if (pane_pos != std::string::npos) {
                    const std::string candidate = base_tex.substr(0, pane_pos) + base_tex.substr(pane_pos + 5);
                    if (vfs_.exists(resource_location_to_vfs_path(candidate, "assets", "textures", ".png"))) {
                        base_tex = candidate;
                    }
                }
            }
            if (!vfs_.exists(resource_location_to_vfs_path(base_tex, "assets", "textures", ".png"))) {
                // Some BuildersDelight textures sit under textures/block/connected/<name>.png
                const auto colon = base_tex.find(':');
                const auto slash = base_tex.rfind('/');
                if (colon != std::string::npos && slash != std::string::npos && slash > colon) {
                    const std::string conn_tex =
                        base_tex.substr(0, slash + 1) + "connected/" + base_tex.substr(slash + 1);
                    if (vfs_.exists(resource_location_to_vfs_path(conn_tex, "assets", "textures", ".png"))) {
                        base_tex = conn_tex;
                    }
                }
            }
            std::string top_tex = base_tex + "_top";
            if (!vfs_.exists(resource_location_to_vfs_path(top_tex, "assets", "textures", ".png"))) {
                top_tex = base_tex;
            }
            model->textures.try_emplace("all", base_tex);
            model->textures.try_emplace("north", base_tex);
            model->textures.try_emplace("south", base_tex);
            model->textures.try_emplace("east", base_tex);
            model->textures.try_emplace("west", base_tex);
            model->textures.try_emplace("up", top_tex);
            model->textures.try_emplace("down", top_tex);
            model->textures.try_emplace("particle", base_tex);
            if (is_pane) {
                model->textures.try_emplace("pane", base_tex);
                model->textures.try_emplace("edge", top_tex);
                // Clear inherited cube elements so ConnectedTexturesCodec renders authentic pane geometry
                model->elements.clear();
            }
        }
    }

    // 4. Parse elements (replaces parent elements when present)
    if (j.contains("elements") && j["elements"].is_array()) {
        model->elements.clear();
        for (const auto& ej : j["elements"]) {
            if (model->elements.size() >= kMaxModelElements) {
                break;
            }
            if (!ej.is_object()) {
                continue;
            }
            ModelElement elem;
            if (ej.contains("from") && ej["from"].is_array() && ej["from"].size() == 3) {
                elem.from = {
                    json_float_or(ej["from"][0], 0.0f),
                    json_float_or(ej["from"][1], 0.0f),
                    json_float_or(ej["from"][2], 0.0f)
                };
            }
            if (ej.contains("to") && ej["to"].is_array() && ej["to"].size() == 3) {
                elem.to = {
                    json_float_or(ej["to"][0], 16.0f),
                    json_float_or(ej["to"][1], 16.0f),
                    json_float_or(ej["to"][2], 16.0f)
                };
            }
            elem.shade = json_bool_field(ej, "shade", true);
            if (ej.contains("shade_direction_override") && ej["shade_direction_override"].is_string()) {
                elem.shade_direction_override = parse_direction(ej["shade_direction_override"].get<std::string>());
                if (elem.shade_direction_override == Direction::Up) {
                    elem.shade = false;
                }
            }
            elem.light_emission = std::clamp(json_int_field(ej, "light_emission", 0), 0, 15);

            if (ej.contains("rotation") && ej["rotation"].is_object()) {
                const auto& rj = ej["rotation"];
                ElementRotation rot;
                if (rj.contains("origin") && rj["origin"].is_array() && rj["origin"].size() == 3) {
                    rot.origin = {
                        json_float_or(rj["origin"][0], 8.0f),
                        json_float_or(rj["origin"][1], 8.0f),
                        json_float_or(rj["origin"][2], 8.0f)
                    };
                }
                if (rj.contains("x") || rj.contains("y") || rj.contains("z")) {
                    rot.is_euler = true;
                    rot.euler_deg = {
                        json_float_field(rj, "x", 0.0f),
                        json_float_field(rj, "y", 0.0f),
                        json_float_field(rj, "z", 0.0f)
                    };
                } else {
                    if (rj.contains("axis") && rj["axis"].is_string() && !rj["axis"].get<std::string>().empty()) {
                        rot.axis = rj["axis"].get<std::string>()[0];
                    }
                    rot.angle = json_float_field(rj, "angle", 0.0f);
                }
                rot.rescale = json_bool_field(rj, "rescale", false);
                elem.rotation = rot;
            }

            if (ej.contains("faces") && ej["faces"].is_object()) {
                for (auto fit = ej["faces"].begin(); fit != ej["faces"].end(); ++fit) {
                    const auto dir = parse_direction(fit.key());
                    if (!dir || !fit.value().is_object()) {
                        continue;
                    }
                    const auto& fj = fit.value();
                    ModelFace face;
                    if (fj.contains("uv") && fj["uv"].is_array() && fj["uv"].size() == 4) {
                        face.uv = {
                            json_float_or(fj["uv"][0], 0.0f),
                            json_float_or(fj["uv"][1], 0.0f),
                            json_float_or(fj["uv"][2], 16.0f),
                            json_float_or(fj["uv"][3], 16.0f)
                        };
                    } else {
                        face.uv = compute_default_uv(elem.from, elem.to, *dir);
                    }
                    face.raw_texture = json_string_field(fj, "texture");
                    face.texture = face.raw_texture;
                    if (fj.contains("cullface") && fj["cullface"].is_string()) {
                        face.cullface = parse_direction(fj["cullface"].get<std::string>());
                    }
                    face.rotation = json_int_field(fj, "rotation", 0);
                    face.tintindex = json_int_field(fj, "tintindex", -1);
                    elem.faces[static_cast<std::size_t>(*dir)] = std::move(face);
                }
            }
            model->elements.push_back(std::move(elem));
        }
    }

    // 5. Resolve all #texture references from preserved raw_texture across inherited and own faces,
    //    and resolve OBJ material names via .mtl map_Kd -> #textures -> normalized resource IDs.
    for (auto& elem : model->elements) {
        for (auto& face_opt : elem.faces) {
            if (face_opt.has_value()) {
                if (face_opt->raw_texture.empty() && !face_opt->texture.empty() &&
                    face_opt->texture.front() != '#') {
                    // Already resolved by a composite child with its own private #texture scope
                    continue;
                }
                const std::string_view src_ref =
                    !face_opt->raw_texture.empty() ? std::string_view(face_opt->raw_texture)
                                                   : std::string_view(face_opt->texture);
                auto [resolved_tex, is_forced_translucent] = resolve_texture_ref(
                    src_ref, model->textures, model->force_translucent_textures);
                face_opt->texture = std::move(resolved_tex);
                face_opt->force_translucent = is_forced_translucent;
            }
        }
    }
    // Resolve #indirections and normalize resource IDs inside model->textures (preserving model->raw_textures
    // untouched so child models can override #variables cleanly), and propagate force_translucent across aliases.
    for (auto& [tk, tv] : model->textures) {
        if (!tv.empty()) {
            auto [rt, ft] = resolve_texture_ref(tv, model->raw_textures, model->force_translucent_textures);
            if (ft) {
                model->force_translucent_textures.insert(tk);
            }
            if (!rt.empty() && rt.front() != '#') {
                tv = std::move(rt);
            }
        }
    }

    model->is_full_opaque_cube = compute_is_full_opaque_cube(*model);
    std::shared_ptr<const BlockModel> const_model = std::move(model);
    model_cache_.emplace(model_id, const_model);
    return const_model;
    } catch (const std::exception& e) {
        return io::make_error("Invalid model JSON " + vfs_path + ": " + e.what());
    }
}

// Cross-version vanilla block ID aliases so opening an older world (e.g. 1.20.1 `minecraft:grass`)
// with a newer client.jar (1.21+/26.x `minecraft:short_grass`), or vice versa, resolves seamlessly.
std::string_view cross_version_blockstate_alias(std::string_view block_id) noexcept {
    if (block_id == "minecraft:grass")       return "minecraft:short_grass";
    if (block_id == "minecraft:short_grass") return "minecraft:grass";
    if (block_id == "minecraft:chain")       return "minecraft:iron_chain";
    if (block_id == "minecraft:iron_chain")  return "minecraft:chain";
    if (block_id == "minecraft:grass_path")  return "minecraft:dirt_path";
    if (block_id == "minecraft:dirt_path")   return "minecraft:grass_path";
    if (block_id == "minecraft:sign")        return "minecraft:oak_sign";
    if (block_id == "minecraft:wall_sign")   return "minecraft:oak_wall_sign";
    if (block_id == "minecraft:standing_sign") return "minecraft:oak_sign";
    if (block_id == "minecraft:potted_grass") return "minecraft:potted_short_grass";
    if (block_id == "minecraft:potted_short_grass") return "minecraft:potted_grass";
    return {};
}

std::shared_ptr<const ModelResolver::ParsedBlockState> ModelResolver::load_blockstate_locked(
    std::string_view raw_block_id) {
    const std::string block_id = normalize_resource_id(raw_block_id);
    if (auto it = blockstate_cache_.find(block_id); it != blockstate_cache_.end()) {
        return it->second;
    }

    std::string vfs_path = resource_location_to_vfs_path(block_id, "assets", "blockstates", ".json");
    auto text_res = vfs_.read_string(vfs_path);
    if (!text_res) {
        if (const std::string_view alias = cross_version_blockstate_alias(block_id); !alias.empty()) {
            const std::string alias_path = resource_location_to_vfs_path(alias, "assets", "blockstates", ".json");
            text_res = vfs_.read_string(alias_path);
        }
    }
    if (!text_res) {
        blockstate_cache_.emplace(block_id, nullptr);
        return nullptr;
    }

    try {
    nlohmann::json j = nlohmann::json::parse(text_res.value());
    if (!j.is_object()) {
        blockstate_cache_.emplace(block_id, nullptr);
        return nullptr;
    }

    auto parsed = std::make_shared<ParsedBlockState>();
    std::set<std::string> relevant;

    if (j.contains("multipart") && j["multipart"].is_array()) {
        parsed->is_multipart = true;
        for (const auto& part : j["multipart"]) {
            if (!part.is_object() || !part.contains("apply")) {
                continue;
            }
            ParsedBlockState::MultipartRule rule;
            if (part.contains("when")) {
                rule.when = parse_when_condition(part["when"], relevant);
            }
            rule.apply = parse_variant_list(part["apply"]);
            if (rule.apply.size() > 1) {
                parsed->has_weighted_variants = true;
            }
            if (!rule.apply.empty()) {
                parsed->multipart.push_back(std::move(rule));
            }
        }
    } else if (j.contains("variants") && j["variants"].is_object()) {
        for (auto it = j["variants"].begin(); it != j["variants"].end(); ++it) {
            ParsedBlockState::VariantRule rule;
            rule.required_props = parse_variant_key(it.key());
            for (const auto& [k, v] : rule.required_props) {
                (void)v;
                relevant.insert(k);
            }
            rule.options = parse_variant_list(it.value());
            if (rule.options.size() > 1) {
                parsed->has_weighted_variants = true;
            }
            if (!rule.options.empty()) {
                parsed->variants.push_back(std::move(rule));
            }
        }
    }

    parsed->relevant_properties.assign(relevant.begin(), relevant.end());
    blockstate_cache_.emplace(block_id, parsed);
    return parsed;
    } catch (...) {
        blockstate_cache_.emplace(block_id, nullptr);
        return nullptr;
    }
}

ResolvedBlockAppearance ModelResolver::resolve(
    std::string_view raw_block_id,
    const std::map<std::string, std::string>& properties,
    std::uint64_t position_hash) {
    std::lock_guard lock(mutex_);
    const std::string block_id = normalize_resource_id(raw_block_id);
    const auto bs = load_blockstate_locked(block_id);
    if (!bs) {
        ResolvedBlockAppearance missing;
        missing.is_missing_fallback = true;
        return missing;
    }

    // Build projection key using ONLY properties referenced by this block's blockstate JSON
    std::string cache_key = block_id;
    for (const auto& prop_name : bs->relevant_properties) {
        cache_key.push_back('|');
        cache_key.append(prop_name);
        cache_key.push_back('=');
        if (auto it = properties.find(prop_name); it != properties.end()) {
            cache_key.append(it->second);
        }
    }

    if (!bs->has_weighted_variants) {
        if (auto it = appearance_cache_.find(cache_key); it != appearance_cache_.end()) {
            return it->second;
        }
    }

    ResolvedBlockAppearance result;
    bool model_load_failed = false;
    auto attach_variant = [&](const ModelVariantRef& ref) {
        auto model_res = load_model_locked(ref.model_id, 0);
        if (!model_res) {
            model_load_failed = true;
            return;
        }
        AppliedModelPart part;
        part.model = std::move(model_res.value());
        part.rot_x = ref.x;
        part.rot_y = ref.y;
        part.rot_z = ref.z;
        part.uvlock = ref.uvlock;
        if (part.model->is_full_opaque_cube) {
            result.is_full_opaque_cube = true;
        }
        result.parts.push_back(std::move(part));
    };

    if (bs->is_multipart) {
        auto eval_multipart = [&](const std::map<std::string, std::string>& props_map) {
            std::uint64_t part_idx = 0;
            for (const auto& rule : bs->multipart) {
                if (rule.when.evaluate(props_map, block_id)) {
                    const auto& chosen = pick_weighted_variant(
                        rule.apply, position_hash ^ (part_idx * 0x9E3779B97F4A7C15ULL));
                    attach_variant(chosen);
                }
                ++part_idx;
            }
        };

        eval_multipart(properties);

        // If a multipart block (e.g. pink_petals, leaf_litter, wildflowers) was placed with omitted
        // default properties, synthesize standard Minecraft defaults ONLY for omitted keys.
        if (result.parts.empty() && !model_load_failed && !bs->relevant_properties.empty()) {
            std::map<std::string, std::string> filled = properties;
            bool added_any = false;
            for (const auto& key : bs->relevant_properties) {
                if (filled.find(key) != filled.end()) {
                    continue;
                }
                if (key == "facing") {
                    filled.emplace(key, "north");
                    added_any = true;
                } else if (key == "flower_amount" || key == "segment_amount" || key == "candles" ||
                           key == "pickles" || key == "eggs" || key == "layers") {
                    filled.emplace(key, "1");
                    added_any = true;
                } else if (key == "age" || key == "level" || key == "power" || key == "stage") {
                    filled.emplace(key, "0");
                    added_any = true;
                } else if (key == "axis") {
                    filled.emplace(key, "y");
                    added_any = true;
                } else if (key == "half") {
                    filled.emplace(key, "lower");
                    added_any = true;
                } else if (key == "part") {
                    filled.emplace(key, "foot");
                    added_any = true;
                } else if (key == "up" && properties.empty()) {
                    filled.emplace(key, "true");
                    added_any = true;
                }
            }
            if (added_any) {
                eval_multipart(filled);
            }
        }
    } else {
        const ParsedBlockState::VariantRule* matched = nullptr;
        int best_score = -1000000;
        for (const auto& rule : bs->variants) {
            bool exact = true;
            bool compatible = true;
            int score = 0;
            for (const auto& [rk, rv] : rule.required_props) {
                auto it = properties.find(rk);
                if (it == properties.end()) {
                    exact = false;
                    score += is_block_default_property_value(block_id, rk, rv) ? 2 : -1;
                } else if (it->second != rv) {
                    exact = false;
                    compatible = false;
                    break;
                } else {
                    score += 10;
                }
            }
            if (exact) {
                matched = &rule;
                break;
            }
            if (compatible && score > best_score) {
                best_score = score;
                matched = &rule;
            }
        }
        if (matched != nullptr) {
            attach_variant(pick_weighted_variant(matched->options, position_hash));
        }
    }

    // Valid multipart blocks (e.g., walls with up=false and all sides=none) legitimately match 0 parts
    if (result.parts.empty() && (!bs->is_multipart || model_load_failed)) {
        result.is_missing_fallback = true;
    }

    if (!bs->has_weighted_variants) {
        constexpr std::size_t kMaxAppearanceCacheEntries = 65536;
        if (appearance_cache_.size() < kMaxAppearanceCacheEntries) {
            appearance_cache_.emplace(std::move(cache_key), result);
        }
    }
    return result;
}

std::vector<std::string> ModelResolver::get_relevant_properties(std::string_view block_id) {
    std::lock_guard lock(mutex_);
    const auto bs = load_blockstate_locked(block_id);
    if (!bs) {
        return {};
    }
    return bs->relevant_properties;
}

std::vector<std::string> ModelResolver::list_block_ids() const {
    const auto files = vfs_.list_paths("assets/", ".json");
    std::vector<std::string> ids;
    for (const auto& p : files) {
        // Match "assets/<ns>/blockstates/<name>.json"
        const std::string_view sv(p);
        const auto after_assets = sv.substr(7);
        const auto slash = after_assets.find('/');
        if (slash == std::string_view::npos) {
            continue;
        }
        const auto ns = after_assets.substr(0, slash);
        const auto rest = after_assets.substr(slash + 1);
        if (!rest.starts_with("blockstates/")) {
            continue;
        }
        auto name = rest.substr(12);
        if (name.size() <= 5) {
            continue;
        }
        name.remove_suffix(5); // strip ".json"
        ids.push_back(std::string(ns) + ":" + std::string(name));
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

std::size_t ModelResolver::cached_model_count() const {
    std::lock_guard lock(mutex_);
    return model_cache_.size();
}

std::size_t ModelResolver::cached_appearance_count() const {
    std::lock_guard lock(mutex_);
    return appearance_cache_.size();
}

} // namespace mmep::assets
