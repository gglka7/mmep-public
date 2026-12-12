// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/chunk_section.hpp"
#include <algorithm>

namespace mmep::world {

ChunkSection::ChunkSection() = default;
std::shared_ptr<ChunkSection> ChunkSection::clone_mutable() const { return std::make_shared<ChunkSection>(*this); }

RuntimeStateId ChunkSection::get_block(int lx, int ly, int lz) const noexcept {
    if (block_palette_.empty()) return kAirStateId;
    if (block_palette_.size() == 1) return block_palette_[0];
    const std::size_t idx = section_block_index(lx, ly, lz);
    if (!block_indices8_.empty()) return block_palette_[block_indices8_[idx]];
    if (!block_indices16_.empty()) return block_palette_[block_indices16_[idx]];
    return block_palette_[0];
}

void ChunkSection::materialize_block_storage() {
    if (!block_indices8_.empty() || !block_indices16_.empty()) return;
    if (block_palette_.size() <= 256) block_indices8_.assign(kBlockCount, 0);
    else block_indices16_.assign(kBlockCount, 0);
}

std::uint16_t ChunkSection::find_or_add_block_palette(RuntimeStateId state) {
    for (std::size_t i = 0; i < block_palette_.size(); ++i) {
        if (block_palette_[i] == state) return static_cast<std::uint16_t>(i);
    }
    if (block_palette_.size() == 1) {
        materialize_block_storage();
    } else if (block_palette_.size() == 256 && !block_indices8_.empty()) {
        block_indices16_.resize(kBlockCount);
        for (std::size_t i = 0; i < kBlockCount; ++i) block_indices16_[i] = block_indices8_[i];
        block_indices8_.clear();
        block_indices8_.shrink_to_fit();
    }
    const auto idx = static_cast<std::uint16_t>(block_palette_.size());
    block_palette_.push_back(state);
    return idx;
}

void ChunkSection::set_block(int lx, int ly, int lz, RuntimeStateId state) {
    has_block_states_ = true;
    if (block_palette_.size() == 1 && block_palette_[0] == state) return;
    const std::uint16_t p = find_or_add_block_palette(state);
    const std::size_t idx = section_block_index(lx, ly, lz);
    if (!block_indices8_.empty()) block_indices8_[idx] = static_cast<std::uint8_t>(p);
    else block_indices16_[idx] = p;
}

void ChunkSection::fill_blocks(RuntimeStateId state) {
    has_block_states_ = true;
    block_palette_.assign(1, state);
    block_indices8_.clear(); block_indices8_.shrink_to_fit();
    block_indices16_.clear(); block_indices16_.shrink_to_fit();
}

void ChunkSection::load_blocks_from_palette(std::vector<RuntimeStateId> palette, const std::vector<std::uint16_t>& indices) {
    has_block_states_ = true;
    block_indices8_.clear();
    block_indices16_.clear();
    if (palette.empty()) { block_palette_.assign(1, kAirStateId); return; }
    block_palette_ = std::move(palette);
    if (block_palette_.size() == 1) return;
    const std::size_t n = std::min(kBlockCount, indices.size());
    if (block_palette_.size() <= 256) {
        block_indices8_.resize(kBlockCount, 0);
        for (std::size_t i = 0; i < n; ++i) block_indices8_[i] = static_cast<std::uint8_t>(indices[i]);
    } else {
        block_indices16_.resize(kBlockCount, 0);
        std::copy_n(indices.begin(), n, block_indices16_.begin());
    }
}

std::vector<std::uint16_t> ChunkSection::export_block_indices() const {
    if (block_palette_.size() <= 1) return {};
    if (!block_indices8_.empty()) {
        std::vector<std::uint16_t> out(kBlockCount, 0);
        for (std::size_t i = 0; i < kBlockCount; ++i) out[i] = block_indices8_[i];
        return out;
    }
    return block_indices16_;
}

BiomeId ChunkSection::get_biome(int lx, int ly, int lz) const noexcept {
    if (biome_palette_.empty()) return kDefaultBiomeId;
    if (biome_palette_.size() == 1) return biome_palette_[0];
    const std::size_t idx = (biome_res_ == BiomeResolution::PerBlock16x16x16)
        ? section_block_index(lx, ly, lz)
        : biome_4x4x4_index(lx >> 2, ly >> 2, lz >> 2);
    if (!biome_indices8_.empty()) return biome_palette_[biome_indices8_[idx]];
    if (!biome_indices16_.empty()) return biome_palette_[biome_indices16_[idx]];
    return biome_palette_[0];
}

void ChunkSection::materialize_biome_storage() {
    if (!biome_indices8_.empty() || !biome_indices16_.empty()) return;
    const std::size_t cnt = (biome_res_ == BiomeResolution::PerBlock16x16x16) ? kBlockCount : kBiome4x4x4Count;
    if (biome_palette_.size() <= 256) biome_indices8_.assign(cnt, 0);
    else biome_indices16_.assign(cnt, 0);
}

std::uint16_t ChunkSection::find_or_add_biome_palette(BiomeId biome) {
    for (std::size_t i = 0; i < biome_palette_.size(); ++i) {
        if (biome_palette_[i] == biome) return static_cast<std::uint16_t>(i);
    }
    if (biome_palette_.size() == 1) {
        materialize_biome_storage();
    } else if (biome_palette_.size() == 256 && !biome_indices8_.empty()) {
        biome_indices16_.resize(biome_indices8_.size());
        for (std::size_t i = 0; i < biome_indices8_.size(); ++i) biome_indices16_[i] = biome_indices8_[i];
        biome_indices8_.clear();
        biome_indices8_.shrink_to_fit();
    }
    const auto idx = static_cast<std::uint16_t>(biome_palette_.size());
    biome_palette_.push_back(biome);
    return idx;
}

void ChunkSection::set_biome(int lx, int ly, int lz, BiomeId biome) {
    has_biomes_ = true;
    if (biome_palette_.size() == 1 && biome_palette_[0] == biome) return;
    const std::uint16_t p = find_or_add_biome_palette(biome);
    const std::size_t idx = (biome_res_ == BiomeResolution::PerBlock16x16x16)
        ? section_block_index(lx, ly, lz)
        : biome_4x4x4_index(lx >> 2, ly >> 2, lz >> 2);
    if (!biome_indices8_.empty()) biome_indices8_[idx] = static_cast<std::uint8_t>(p);
    else biome_indices16_[idx] = p;
}

void ChunkSection::fill_biomes(BiomeId biome, BiomeResolution res) {
    has_biomes_ = true;
    biome_res_ = res;
    biome_palette_.assign(1, biome);
    biome_indices8_.clear(); biome_indices8_.shrink_to_fit();
    biome_indices16_.clear(); biome_indices16_.shrink_to_fit();
}

void ChunkSection::load_biomes_from_palette(BiomeResolution res, std::vector<BiomeId> palette, const std::vector<std::uint16_t>& indices) {
    has_biomes_ = true;
    biome_res_ = res;
    biome_indices8_.clear();
    biome_indices16_.clear();
    if (palette.empty()) { biome_palette_.assign(1, kDefaultBiomeId); return; }
    biome_palette_ = std::move(palette);
    if (biome_palette_.size() == 1) return;
    const std::size_t cnt = (res == BiomeResolution::PerBlock16x16x16) ? kBlockCount : kBiome4x4x4Count;
    const std::size_t n = std::min(cnt, indices.size());
    if (biome_palette_.size() <= 256) {
        biome_indices8_.resize(cnt, 0);
        for (std::size_t i = 0; i < n; ++i) biome_indices8_[i] = static_cast<std::uint8_t>(indices[i]);
    } else {
        biome_indices16_.resize(cnt, 0);
        std::copy_n(indices.begin(), n, biome_indices16_.begin());
    }
}

std::vector<std::uint16_t> ChunkSection::export_biome_indices() const {
    if (biome_palette_.size() <= 1) return {};
    if (!biome_indices8_.empty()) {
        std::vector<std::uint16_t> out(biome_indices8_.size());
        for (std::size_t i = 0; i < biome_indices8_.size(); ++i) out[i] = biome_indices8_[i];
        return out;
    }
    return biome_indices16_;
}

std::size_t ChunkSection::approximate_memory_bytes() const noexcept {
    return sizeof(ChunkSection) +
           block_palette_.capacity() * sizeof(RuntimeStateId) +
           block_indices8_.capacity() + block_indices16_.capacity() * sizeof(std::uint16_t) +
           biome_palette_.capacity() * sizeof(BiomeId) +
           biome_indices8_.capacity() + biome_indices16_.capacity() * sizeof(std::uint16_t);
}

} // namespace mmep::world
