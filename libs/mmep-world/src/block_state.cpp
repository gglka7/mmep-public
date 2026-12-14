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
