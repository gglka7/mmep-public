// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/block_state.hpp"
#include <mutex>
#include <stdexcept>

namespace mmep::world {

std::string BlockState::display_key() const {
    std::string key = id;
    if (!properties.empty()) {
        key.push_back('[');
        bool first = true;
        for (const auto& [k, v] : properties) {
            if (!first) key.push_back(',');
            first = false;
            key.append(k);
            key.push_back('=');
            key.append(v);
        }
        key.push_back(']');
    }
    return key;
}

std::string BlockState::canonical_key() const {
    std::string key = display_key();
    if (compact_string_form) key.append("#c");
    return key;
}

bool BlockState::is_air() const noexcept {
    return id == "minecraft:air" || id == "minecraft:cave_air" || id == "minecraft:void_air";
}

BlockState BlockState::from_canonical_key(std::string_view key) {
    BlockState st{};
    if (key.ends_with("#c")) {
        st.compact_string_form = true;
        key.remove_suffix(2);
    }
    const auto lb = key.find('[');
    if (lb == std::string_view::npos) {
        st.id = key.empty() ? std::string("minecraft:air") : std::string(key);
        return st;
    }
    st.id = std::string(key.substr(0, lb));
    const auto rb = key.rfind(']');
    if (rb != std::string_view::npos && rb > lb + 1) {
        std::string_view props = key.substr(lb + 1, rb - lb - 1);
        while (!props.empty()) {
            const auto comma = props.find(',');
            const std::string_view pair =
                (comma == std::string_view::npos) ? props : props.substr(0, comma);
            if (const auto eq = pair.find('='); eq != std::string_view::npos && eq > 0) {
                st.properties.emplace(std::string(pair.substr(0, eq)), std::string(pair.substr(eq + 1)));
            }
            if (comma == std::string_view::npos) {
                break;
            }
            props.remove_prefix(comma + 1);
        }
    }
    if (st.id.empty()) {
        st.id = "minecraft:air";
    }
    return st;
}

io::Result<std::string> normalize_and_validate_resource_id(std::string_view raw) {
    while (!raw.empty() &&
           (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' || raw.front() == '\n')) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() &&
           (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) {
        raw.remove_suffix(1);
    }
    if (raw.empty()) {
        return io::make_error("Empty resource ID");
    }

    std::string lowered;
    lowered.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c >= 'A' && c <= 'Z') {
            lowered.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            lowered.push_back(static_cast<char>(c));
        }
    }

    const auto colon = lowered.find(':');
    std::string ns;
    std::string path;
    if (colon == std::string::npos) {
        ns = "minecraft";
        path = std::move(lowered);
    } else {
        if (lowered.find(':', colon + 1) != std::string::npos) {
            return io::make_error("Invalid resource ID (multiple ':' characters): " + lowered);
        }
        ns = lowered.substr(0, colon);
        path = lowered.substr(colon + 1);
    }

    if (ns.empty() || path.empty()) {
        return io::make_error("Invalid resource ID (empty namespace or path): " + std::string(raw));
    }

    auto valid_ns_char = [](unsigned char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    };
    auto valid_path_char = [&](unsigned char c) noexcept {
        return valid_ns_char(c) || c == '/';
    };

    for (unsigned char c : ns) {
        if (!valid_ns_char(c)) {
            return io::make_error("Invalid character in namespace of resource ID: " + std::string(raw));
        }
    }
    for (unsigned char c : path) {
        if (!valid_path_char(c)) {
            return io::make_error("Invalid character in path of resource ID: " + std::string(raw));
        }
    }

    return ns + ":" + path;
}

BlockStateInterner::BlockStateInterner() {
    BlockState air;
    air.id = "minecraft:air";
    (void)intern(std::move(air));
}

RuntimeStateId BlockStateInterner::intern(BlockState state) {
    const std::string key = state.canonical_key();
    {
        std::shared_lock lock(mutex_);
        if (auto it = key_to_id_.find(key); it != key_to_id_.end()) return it->second;
    }
    std::unique_lock lock(mutex_);
    if (auto it = key_to_id_.find(key); it != key_to_id_.end()) return it->second;
    const auto new_id = static_cast<RuntimeStateId>(states_.size());
    states_.push_back(std::move(state));
    key_to_id_.emplace(key, new_id);
    return new_id;
}

RuntimeStateId BlockStateInterner::intern_simple(std::string_view block_id) {
    BlockState st;
    st.id = std::string(block_id);
    return intern(std::move(st));
}

const BlockState& BlockStateInterner::get(RuntimeStateId id) const {
    std::shared_lock lock(mutex_);
    if (id >= states_.size()) throw std::out_of_range("RuntimeStateId out of range");
    return states_[id];
}

std::size_t BlockStateInterner::size() const noexcept {
    std::shared_lock lock(mutex_);
    return states_.size();
}

BiomeInterner::BiomeInterner() { (void)intern("minecraft:plains"); }

BiomeId BiomeInterner::intern(std::string_view biome_id) {
    const std::string key(biome_id);
    {
        std::shared_lock lock(mutex_);
        if (auto it = id_map_.find(key); it != id_map_.end()) return it->second;
    }
    std::unique_lock lock(mutex_);
    if (auto it = id_map_.find(key); it != id_map_.end()) return it->second;
    const auto new_id = static_cast<BiomeId>(biomes_.size());
    biomes_.push_back(key);
    id_map_.emplace(key, new_id);
    return new_id;
}

const std::string& BiomeInterner::get(BiomeId id) const {
    std::shared_lock lock(mutex_);
    if (id >= biomes_.size()) throw std::out_of_range("BiomeId out of range");
    return biomes_[id];
}

std::size_t BiomeInterner::size() const noexcept {
    std::shared_lock lock(mutex_);
    return biomes_.size();
}

} // namespace mmep::world
