// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_bug_report.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "mmep_version_gen.hpp"
#ifndef MMEP_GIT_COMMIT_HASH
#define MMEP_GIT_COMMIT_HASH "unknown"
#endif

namespace mmep::desktop {
namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool is_ident_char(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

// Case-insensitive substring replacement; when whole_token is true, only replaces bounded tokens
// so short usernames like "dev" or "bin" never mangle words like "device" or "binary".
void replace_all_icase(
    std::string& s,
    std::string_view needle,
    std::string_view replacement,
    bool whole_token = false) {
    if (needle.empty() || s.size() < needle.size()) {
        return;
    }
    const std::string lower_needle = to_lower_ascii(needle);
    std::string lower_s = to_lower_ascii(s);

    std::size_t pos = 0;
    while ((pos = lower_s.find(lower_needle, pos)) != std::string::npos) {
        if (whole_token) {
            const bool left_ident =
                (pos > 0) && is_ident_char(static_cast<unsigned char>(s[pos - 1]));
            const bool right_ident =
                (pos + needle.size() < s.size()) &&
                is_ident_char(static_cast<unsigned char>(s[pos + needle.size()]));
            if (left_ident || right_ident) {
                pos += needle.size();
                continue;
            }
        }
        s.replace(pos, needle.size(), replacement);
        lower_s.replace(pos, needle.size(), replacement.size(), '\0');
        pos += replacement.size();
    }
}

void scrub_path_token(std::string& text, const std::string& raw, std::string_view placeholder) {
    if (raw.empty()) {
        return;
    }
    replace_all_icase(text, raw, placeholder, false);
    std::string fwd = raw;
    std::replace(fwd.begin(), fwd.end(), '\\', '/');
    if (fwd != raw) {
        replace_all_icase(text, fwd, placeholder, false);
    }
    std::string back = raw;
    std::replace(back.begin(), back.end(), '/', '\\');
    if (back != raw && back != fwd) {
        replace_all_icase(text, back, placeholder, false);
    }
}

void scrub_generic_user_paths(std::string& text) {
    try {
        static const std::regex kUnixHomeRe(R"((/(?:home|Users)/)[^/\s"'<>|:;]+)", std::regex::ECMAScript);
        text = std::regex_replace(text, kUnixHomeRe, "$1<USER>");
        static const std::regex kWinHomeRe(R"(([A-Za-z]:[/\\]Users[/\\])[^/\\\s"'<>|:;]+)", std::regex::ECMAScript | std::regex::icase);
        text = std::regex_replace(text, kWinHomeRe, "$1<USER>");
    } catch (...) {
        // Fallback safely if std::regex fails on malformed platform locale
    }
}

std::string timestamp_slug() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &tt);
#else
    localtime_r(&tt, &tm_buf);
#endif
    char out[32]{};
    std::strftime(out, sizeof(out), "%Y%m%d-%H%M%S", &tm_buf);
    return std::string(out);
}

std::string platform_name() {
#ifdef _WIN32
    return "Windows";
#elif defined(__linux__)
    return "Linux";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Unknown";
#endif
}

std::vector<std::uint8_t> string_to_bytes(const std::string& s) {
    return std::vector<std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(s.data()),
        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

std::optional<std::vector<std::uint8_t>> read_file_bytes_capped(
    const std::filesystem::path& path,
    std::uint64_t max_bytes) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return std::nullopt;
    }
    const std::uint64_t fsz = std::filesystem::file_size(path, ec);
    if (ec || fsz == 0) {
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::uint64_t to_read = fsz;
    if (fsz > max_bytes) {
        // Keep the most recent tail for oversized logs
        in.seekg(static_cast<std::streamoff>(fsz - max_bytes), std::ios::beg);
        to_read = max_bytes;
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(to_read));
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
    const auto got = static_cast<std::size_t>(in.gcount());
    buf.resize(got);
    return buf;
}

void try_append_sanitized_log(
    const std::filesystem::path& path,
    const std::string& zip_name,
    const std::vector<std::string>& extra_private_strings,
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& entries) {
    auto bytes = read_file_bytes_capped(path, 8ULL * 1024ULL * 1024ULL);
    if (!bytes.has_value()) {
        return;
    }
    std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    text = sanitize_bug_report_text(std::move(text), extra_private_strings);
    entries.emplace_back(zip_name, string_to_bytes(text));
}

} // namespace

std::string sanitize_bug_report_text(
    std::string text,
    const std::vector<std::string>& extra_private_strings) {
    // 1. Scrub full directory paths from environment variables (longest first to avoid partial leftovers)
    std::vector<std::pair<std::string, std::string>> path_vars;
    auto collect_path_env = [&](const char* env_name, const char* placeholder) {
        const std::string val = mmep::io::get_env_utf8(env_name);
        if (val.size() >= 2) {
            path_vars.emplace_back(val, placeholder);
        }
    };
    collect_path_env("LOCALAPPDATA", "<LOCALAPPDATA>");
    collect_path_env("APPDATA", "<APPDATA>");
    collect_path_env("USERPROFILE", "<HOME>");
    collect_path_env("HOME", "<HOME>");
    collect_path_env("TEMP", "<TEMP>");
    collect_path_env("TMP", "<TEMP>");

    std::sort(path_vars.begin(), path_vars.end(), [](const auto& a, const auto& b) {
        return a.first.size() > b.first.size();
    });
    for (const auto& [val, ph] : path_vars) {
        scrub_path_token(text, val, ph);
    }

    // 2. Scrub generic OS home directory paths even for 1-2 char logins or alternate accounts
    scrub_generic_user_paths(text);

    // 3. Scrub caller-provided private tokens (world folders/names, player names) longest first
    std::vector<std::string> extras = extra_private_strings;
    std::sort(extras.begin(), extras.end(), [](const std::string& a, const std::string& b) {
        return a.size() > b.size();
    });
    for (const auto& tok : extras) {
        if (tok.empty()) continue;
        const bool looks_like_path =
            (tok.find('/') != std::string::npos || tok.find('\\') != std::string::npos);
        if (looks_like_path) {
            scrub_path_token(text, tok, "<WORLD_PATH>");
        } else if (tok.size() >= 3) {
            replace_all_icase(text, tok, "<PRIVATE>", true);
        }
    }

    // 4. Scrub host / domain / user names with whole-token matching so short logins never mangle words
    auto scrub_ident_env = [&](const char* env_name, const char* placeholder) {
        const std::string val = mmep::io::get_env_utf8(env_name);
        if (val.empty()) return;
        // Always scrub path-delimited forms even for 1-2 char logins
        replace_all_icase(text, "/" + val + "/", std::string("/") + placeholder + "/", false);
        replace_all_icase(text, "\\" + val + "\\", std::string("\\") + placeholder + "\\", false);
        if (val.size() >= 3) {
            replace_all_icase(text, val, placeholder, true);
        }
    };
    scrub_ident_env("COMPUTERNAME", "<HOST>");
    scrub_ident_env("HOSTNAME", "<HOST>");
    scrub_ident_env("USERDOMAIN", "<DOMAIN>");
    scrub_ident_env("USERNAME", "<USER>");
    scrub_ident_env("USER", "<USER>");
    scrub_ident_env("LOGNAME", "<USER>");

    return text;
}

mmep::io::Result<std::filesystem::path> create_bug_report_zip(
    const BugReportInput& input,
    const std::filesystem::path& explicit_output_path) {
    // Flush buffered log entries so the last few seconds before the report are never lost.
    if (auto lg = spdlog::default_logger(); lg != nullptr) {
        lg->flush();
    }

    const std::filesystem::path log_dir = !input.log_dir.empty()
        ? input.log_dir
        : (input.active_log_path.empty() ? std::filesystem::path{} : input.active_log_path.parent_path());

    bool local_minidump_exists = false;
    if (!log_dir.empty()) {
        std::error_code ec;
        const auto dmp_p = log_dir / "crash.dmp";
        local_minidump_exists =
            std::filesystem::is_regular_file(dmp_p, ec) && !ec &&
            std::filesystem::file_size(dmp_p, ec) > 0 && !ec;
    }

    std::ostringstream oss;
    oss << "MMEP Bug Report Diagnostics\n"
        << "===========================\n"
        << "Version: 0.0.1\n"
        << "Commit: " << MMEP_GIT_COMMIT_HASH << "\n"
        << "Platform: " << platform_name() << "\n"
        << "Video driver: " << input.video_driver << "\n"
        << "Display scale: " << input.display_scale << "\n"
        << "GPU backend: " << input.gpu_driver << "\n"
        << "GPU driver info: " << input.gpu_driver_info << "\n"
        << "GPU device: " << input.gpu_device_name << " ("
        << (input.gpu_vram_bytes / (1024ULL * 1024ULL)) << " MiB VRAM)\n"
        << "RAM RSS / Total: " << (input.rss_bytes / (1024ULL * 1024ULL)) << " / "
        << (input.total_ram_bytes / (1024ULL * 1024ULL)) << " MiB\n"
        << "Configured VRAM cap: " << input.max_gpu_vram_mb << " MiB | Workers: " << input.worker_threads << "\n"
        << "Safe mode: " << (input.safe_mode ? "yes" : "no")
        << " | Atlas mipmaps: " << (input.use_mipmaps ? "on" : "off") << "\n"
        << "Active client JAR: " << (input.client_jar_label.empty() ? "(none)" : input.client_jar_label) << "\n"
        << "Active world DataVersion: " << input.world_data_version
        << " | Dimension: " << (input.world_dimension_id.empty() ? "(none)" : input.world_dimension_id) << "\n";
    if (local_minidump_exists && !input.include_raw_minidump) {
        oss << "Raw crash.dmp: present locally but omitted by default for privacy\n";
    }
    oss << "\n";

    oss << "Enabled Mods (" << input.enabled_mods.size() << "):\n";
    for (const auto& [name, sz] : input.enabled_mods) {
        oss << "  - " << name << " (" << sz << " bytes)\n";
    }
    oss << "\nEnabled Resource Packs (" << input.enabled_resource_packs.size() << "):\n";
    for (const auto& [name, sz] : input.enabled_resource_packs) {
        oss << "  - " << name << " (" << sz << " bytes)\n";
    }
    const std::size_t miss_limit = std::min<std::size_t>(input.missing_blocks.size(), 100ULL);
    oss << "\nUnresolved/Missing Blocks (top " << miss_limit << " of " << input.missing_blocks.size() << "):\n";
    for (std::size_t i = 0; i < miss_limit; ++i) {
        oss << "  - " << input.missing_blocks[i].first << " x" << input.missing_blocks[i].second << "\n";
    }

    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> entries;
    entries.emplace_back(
        "diagnostics.txt",
        string_to_bytes(sanitize_bug_report_text(oss.str(), input.extra_private_strings)));

    if (!input.active_log_path.empty()) {
        try_append_sanitized_log(
            input.active_log_path, "mmep-desktop.log", input.extra_private_strings, entries);
    }
    if (!log_dir.empty()) {
        try_append_sanitized_log(
            log_dir / "mmep-desktop.prev.log", "mmep-desktop.prev.log", input.extra_private_strings, entries);
        try_append_sanitized_log(
            log_dir / "crash.log", "crash.log", input.extra_private_strings, entries);
        if (input.include_raw_minidump) {
            std::error_code ec;
            const auto dmp_p = log_dir / "crash.dmp";
            if (std::filesystem::is_regular_file(dmp_p, ec) && !ec) {
                const std::uint64_t fsz = std::filesystem::file_size(dmp_p, ec);
                if (!ec && fsz > 0 && fsz <= 16ULL * 1024ULL * 1024ULL) {
                    if (auto dmp = read_file_bytes_capped(dmp_p, 16ULL * 1024ULL * 1024ULL)) {
                        entries.emplace_back("crash.dmp", std::move(*dmp));
                    }
                }
            }
        }
    }

    auto zip_res = mmep::io::create_zip_in_memory(entries);
    if (!zip_res) {
        return zip_res.error();
    }

    std::filesystem::path out_path = explicit_output_path;
    if (out_path.empty()) {
        const std::filesystem::path target_dir =
            log_dir.empty() ? std::filesystem::temp_directory_path() : log_dir;
        out_path = target_dir / ("mmep-bug-report-" + timestamp_slug() + ".zip");
    }
    auto wr = mmep::io::write_file_atomic_durable(out_path, zip_res.value());
    if (!wr) {
        return wr.error();
    }
    return out_path;
}

} // namespace mmep::desktop
