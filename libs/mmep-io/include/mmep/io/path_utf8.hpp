// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace mmep::io {

[[nodiscard]] inline std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

[[nodiscard]] inline std::filesystem::path path_from_utf8(std::string_view utf8) {
    std::u8string u8(
        reinterpret_cast<const char8_t*>(utf8.data()),
        reinterpret_cast<const char8_t*>(utf8.data() + utf8.size()));
    return std::filesystem::path(std::move(u8));
}

} // namespace mmep::io
