// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {

[[nodiscard]] inline std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    for (std::size_t i = 0; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        out[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    return out;
}

// Replaces any malformed UTF-8 byte sequences with U+FFFD so JSON serialization never throws type_error.
[[nodiscard]] inline std::string dump_json_safe(const nlohmann::json& j, int indent = 2) {
    return j.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
}

[[nodiscard]] inline bool parse_i32_exact(std::string_view sv, std::int32_t& out) noexcept {
    if (sv.empty()) return false;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return ec == std::errc{} && ptr == sv.data() + sv.size();
}

[[nodiscard]] inline bool parse_u32_exact(std::string_view sv, std::uint32_t& out) noexcept {
    if (sv.empty() || sv[0] == '-' || sv[0] == '+') return false;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return ec == std::errc{} && ptr == sv.data() + sv.size();
}

[[nodiscard]] inline bool parse_u64_exact(std::string_view sv, std::uint64_t& out) noexcept {
    if (sv.empty() || sv[0] == '-' || sv[0] == '+') return false;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return ec == std::errc{} && ptr == sv.data() + sv.size();
}

[[nodiscard]] inline bool parse_f32_exact(std::string_view sv, float& out) noexcept {
    if (sv.empty()) return false;
    // Reject leading/trailing whitespace so parse is strict
    const unsigned char first = static_cast<unsigned char>(sv.front());
    const unsigned char last = static_cast<unsigned char>(sv.back());
    if (first <= 0x20U || last <= 0x20U) return false;
    std::string buf(sv);
    char* end = nullptr;
    const double d = std::strtod(buf.c_str(), &end);
    if (end != buf.c_str() + buf.size()) return false;
    if (!std::isfinite(d) || std::fabs(d) > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    out = static_cast<float>(d);
    return std::isfinite(out);
}

// Fail-closed containment check: returns true if `candidate` equals or lies inside `dir`,
// OR if either path cannot be canonicalized safely. Prevents read-only CLI commands from
// ever overwriting files inside a source world directory.
[[nodiscard]] inline bool is_path_inside_dir(
    const std::filesystem::path& candidate,
    const std::filesystem::path& dir) {
    if (candidate.empty() || dir.empty()) {
        return true;
    }
    std::error_code ec1;
    std::error_code ec2;
    const auto canon_dir = std::filesystem::weakly_canonical(dir, ec1).lexically_normal();
    const auto canon_cand = std::filesystem::weakly_canonical(candidate, ec2).lexically_normal();
    if (ec1 || ec2 || canon_dir.empty() || canon_cand.empty()) {
        return true; // Fail-closed on resolution errors
    }
    auto norm_part = [](const std::filesystem::path& p) -> std::string {
        std::string s = io::path_to_utf8(p);
#if defined(_WIN32) || defined(__APPLE__)
        s = to_lower_ascii(s);
#endif
        return s;
    };
    if (norm_part(canon_dir.root_name()) != norm_part(canon_cand.root_name()) ||
        norm_part(canon_dir.root_directory()) != norm_part(canon_cand.root_directory())) {
        return false;
    }
    auto collect_parts = [&](const std::filesystem::path& p) {
        std::vector<std::string> parts;
        for (const auto& part : p) {
            const std::string s = norm_part(part);
            if (s.empty() || s == ".") continue;
            parts.push_back(s);
        }
        return parts;
    };
    const auto dir_parts = collect_parts(canon_dir);
    const auto cand_parts = collect_parts(canon_cand);
    if (dir_parts.empty()) {
        return true;
    }
    if (cand_parts.size() < dir_parts.size()) {
        return false;
    }
    for (std::size_t i = 0; i < dir_parts.size(); ++i) {
        if (cand_parts[i] != dir_parts[i]) {
            return false;
        }
    }
    return true;
}

// Maps Minecraft world DataVersion to the corresponding resource-pack pack_format
// so AssetVfs activates version-appropriate pack.mcmeta overlays in CLI commands.
[[nodiscard]] inline int infer_pack_format_from_data_version(std::int32_t data_version) noexcept {
    if (data_version >= 4700) return 64; // 26.x
    if (data_version >= 4300) return 55; // 1.21.5+
    if (data_version >= 4080) return 42; // 1.21.2-1.21.4
    if (data_version >= 3837) return 32; // 1.20.5-1.21.1
    if (data_version >= 3463) return 15; // 1.20-1.20.4
    if (data_version >= 2975) return 9;  // 1.19
    if (data_version >= 2724) return 7;  // 1.17-1.18
    if (data_version >= 1901) return 5;  // 1.14-1.16
    if (data_version >= 1444) return 4;  // 1.13
    if (data_version > 0)     return 3;  // pre-1.13
    return 46;
}

} // namespace mmep::cli
