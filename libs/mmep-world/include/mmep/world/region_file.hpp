// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include "mmep/world/coords.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <vector>

namespace mmep::world {

inline constexpr std::uint8_t kChunkCompGzip = 1;
inline constexpr std::uint8_t kChunkCompZlib = 2;
inline constexpr std::uint8_t kChunkCompUncompressed = 3;
inline constexpr std::uint8_t kChunkCompLz4 = 4;
inline constexpr std::uint8_t kChunkCompExternalFlag = 0x80;
inline constexpr std::size_t kMaxInlineChunkCompressedBytes = 255ULL * 4096ULL - 5ULL;

struct RawChunkPayload {
    std::uint8_t compression_id = kChunkCompZlib;
    std::uint32_t timestamp = 0;
    std::vector<std::uint8_t> uncompressed_nbt;
};

struct RegionChunkKey {
    int local_x = 0, local_z = 0;
    [[nodiscard]] friend bool operator==(const RegionChunkKey&, const RegionChunkKey&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const RegionChunkKey&, const RegionChunkKey&) noexcept = default;
};

[[nodiscard]] std::filesystem::path external_mcc_path(
    const std::filesystem::path& region_path, RegionPos region_pos, int local_cx, int local_cz);

[[nodiscard]] std::optional<RegionPos> parse_region_filename(const std::filesystem::path& path);

struct RegionFileEntry {
    RegionPos pos;
    std::filesystem::path path;
};

// Lists valid r.X.Z.mca files in region_dir without opening them (O(N_regions) directory scan for 1:1 megaworlds).
[[nodiscard]] std::vector<RegionFileEntry> list_region_files(
    const std::filesystem::path& region_dir);

[[nodiscard]] io::Result<std::vector<RegionChunkKey>> list_region_chunks(
    const std::filesystem::path& region_path);

[[nodiscard]] io::Result<std::optional<RawChunkPayload>> read_region_chunk(
    const std::filesystem::path& region_path, RegionPos region_pos, int local_cx, int local_cz);

// Keeps a single .mca file handle and its 8 KiB location/timestamp table open across many chunk reads
// (avoids 10x NTFS CreateFileW overhead when scanning 40k+ chunks for 2D maps or megaworld streaming).
class RegionFileReader {
public:
    RegionFileReader() = default;
    [[nodiscard]] io::Result<bool> open(const std::filesystem::path& region_path, RegionPos region_pos);
    [[nodiscard]] bool is_open() const noexcept { return opened_; }
    [[nodiscard]] io::Result<std::optional<RawChunkPayload>> read_chunk(int local_cx, int local_cz);
    void close() noexcept;

private:
    std::filesystem::path region_path_;
    RegionPos region_pos_{};
    std::ifstream stream_;
    std::uint64_t file_size_ = 0;
    std::array<std::uint8_t, 8192> header_{};
    bool opened_ = false;
};

[[nodiscard]] io::Result<bool> write_region_chunks_atomic(
    const std::filesystem::path& region_path,
    RegionPos region_pos,
    const std::map<RegionChunkKey, std::optional<RawChunkPayload>>& updates);

} // namespace mmep::world
