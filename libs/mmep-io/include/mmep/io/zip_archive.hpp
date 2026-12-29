// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mmep::io {

class ZipArchive {
public:
    ZipArchive();
    ~ZipArchive();
    ZipArchive(ZipArchive&&) noexcept;
    ZipArchive& operator=(ZipArchive&&) noexcept;
    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;

    [[nodiscard]] static Result<ZipArchive> open_file(const std::filesystem::path& path);
    [[nodiscard]] static Result<ZipArchive> open_memory(std::span<const std::uint8_t> bytes);

    [[nodiscard]] std::size_t entry_count() const noexcept;
    [[nodiscard]] std::vector<std::string> list_entries() const;
    [[nodiscard]] bool contains(std::string_view entry_name) const noexcept;
    [[nodiscard]] bool has_prefix(std::string_view prefix) const noexcept;

    [[nodiscard]] Result<std::vector<std::uint8_t>> read_entry(
        std::string_view entry_name,
        std::size_t max_bytes = 256ULL * 1024ULL * 1024ULL) const;

    [[nodiscard]] Result<std::string> read_entry_string(
        std::string_view entry_name,
        std::size_t max_bytes = 64ULL * 1024ULL * 1024ULL) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Utility to build ZIP archives in memory (used for tests, bug reports, and pack writers).
// When compress == false, writes uncompressed STORE entries (level 0, instant & lossless).
[[nodiscard]] Result<std::vector<std::uint8_t>> create_zip_in_memory(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& entries,
    bool compress = true);

} // namespace mmep::io
