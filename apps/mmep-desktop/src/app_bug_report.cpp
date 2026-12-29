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

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#elif defined(__linux__)
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <unistd.h>
#endif

#include "mmep_version_gen.hpp"
#ifndef MMEP_GIT_COMMIT_HASH
#define MMEP_GIT_COMMIT_HASH "unknown"
#endif

namespace mmep::desktop {
namespace {

// Locale-independent ASCII + UTF-8 Cyrillic case folding (preserves exact byte length for in-place find/replace)
std::string to_lower_fold(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (std::size_t i = 0; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else if (c == 0xD0U && i + 1 < sv.size()) {
            const unsigned char c2 = static_cast<unsigned char>(sv[i + 1]);
            if (c2 >= 0x90U && c2 <= 0x9FU) {
                // Cyrillic А..П (U+0410..U+041F) -> а..п (D0 B0..BF)
                out.push_back(static_cast<char>(0xD0U));
                out.push_back(static_cast<char>(c2 + 0x20U));
                ++i;
            } else if (c2 >= 0xA0U && c2 <= 0xAFU) {
                // Cyrillic Р..Я (U+0420..U+042F) -> р..я (D1 80..8F)
                out.push_back(static_cast<char>(0xD1U));
                out.push_back(static_cast<char>(c2 - 0x20U));
                ++i;
            } else if (c2 == 0x81U) {
                // Cyrillic Ё (U+0401) -> ё (D1 91)
                out.push_back(static_cast<char>(0xD1U));
                out.push_back(static_cast<char>(0x91U));
                ++i;
            } else {
                out.push_back(static_cast<char>(c));
            }
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool is_ident_char(unsigned char c) noexcept {
    // Exclude '_' so identifiers like world_secretname_backup still scrub private tokens cleanly
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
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
    const std::string lower_needle = to_lower_fold(needle);
    std::string lower_s = to_lower_fold(s);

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
        // First pass: allow spaces in usernames when terminated by a path separator (/ or \)
        static const std::regex kUnixHomeWithSlashRe(R"((/(?:home|Users)/)[^/"'<>|:;\r\n]+/)", std::regex::ECMAScript);
        text = std::regex_replace(text, kUnixHomeWithSlashRe, "$1<USER>/");
        static const std::regex kUnixHomeRe(R"((/(?:home|Users)/)[^/\s"'<>|:;]+)", std::regex::ECMAScript);
        text = std::regex_replace(text, kUnixHomeRe, "$1<USER>");

        static const std::regex kWinHomeWithSepRe(R"(([A-Za-z]:[/\\]Users[/\\])[^/\\"'<>|:;\r\n]+([/\\]))", std::regex::ECMAScript | std::regex::icase);
        text = std::regex_replace(text, kWinHomeWithSepRe, "$1<USER>$2");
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

std::string detect_cpu_model_name() {
#ifdef _WIN32
    wchar_t buf[256]{};
    DWORD sz = sizeof(buf);
    if (RegGetValueW(
            HKEY_LOCAL_MACHINE,
            L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
            L"ProcessorNameString",
            RRF_RT_REG_SZ,
            nullptr,
            buf,
            &sz) == ERROR_SUCCESS) {
        std::string utf8 = mmep::io::path_to_utf8(std::filesystem::path(buf));
        while (!utf8.empty() && std::isspace(static_cast<unsigned char>(utf8.front()))) utf8.erase(utf8.begin());
        while (!utf8.empty() && std::isspace(static_cast<unsigned char>(utf8.back()))) utf8.pop_back();
        if (!utf8.empty()) return utf8;
    }
    return "Unknown";
#elif defined(__linux__)
    std::ifstream in("/proc/cpuinfo");
    std::string line;
    while (std::getline(in, line)) {
        if (line.starts_with("model name") || line.starts_with("Model") || line.starts_with("Hardware")) {
            if (const auto colon = line.find(':'); colon != std::string::npos) {
                std::string val = line.substr(colon + 1);
                while (!val.empty() && std::isspace(static_cast<unsigned char>(val.front()))) val.erase(val.begin());
                while (!val.empty() && std::isspace(static_cast<unsigned char>(val.back()))) val.pop_back();
                if (!val.empty()) return val;
            }
        }
    }
    return "Unknown";
#elif defined(__APPLE__)
    char brand[256]{};
    std::size_t blen = sizeof(brand);
    if (::sysctlbyname("machdep.cpu.brand_string", brand, &blen, nullptr, 0) == 0 && brand[0] != '\0') {
        return std::string(brand);
    }
    return "Apple Silicon";
#else
    return "Unknown";
#endif
}

std::string detect_storage_media_type(const std::filesystem::path& probe_path) {
    if (probe_path.empty()) {
        return "Unknown";
    }
#ifdef _WIN32
    wchar_t root_path[MAX_PATH]{};
    if (!GetVolumePathNameW(probe_path.c_str(), root_path, MAX_PATH)) {
        return "Unknown";
    }
    const UINT drive_type = GetDriveTypeW(root_path);
    if (drive_type == DRIVE_REMOTE) return "Network";
    if (drive_type == DRIVE_RAMDISK) return "RAMDisk";
    if (root_path[0] == L'\0' || root_path[1] != L':') {
        return "Unknown";
    }
    wchar_t vol_dev[16]{L'\\', L'\\', L'.', L'\\', root_path[0], L':', L'\0'};
    HANDLE h = CreateFileW(
        vol_dev,
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return "Unknown";
    }
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    q.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR desc{};
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(
        h,
        IOCTL_STORAGE_QUERY_PROPERTY,
        &q,
        sizeof(q),
        &desc,
        sizeof(desc),
        &returned,
        nullptr);
    CloseHandle(h);
    if (ok && returned >= sizeof(desc)) {
        return desc.IncursSeekPenalty ? "HDD (rotational)" : "SSD/NVMe";
    }
    return "Unknown";
#elif defined(__linux__)
    struct stat st{};
    if (::stat(probe_path.c_str(), &st) != 0) {
        return "Unknown";
    }
    const unsigned int maj = major(st.st_dev);
    const unsigned int min = minor(st.st_dev);
    const std::filesystem::path dev_sys =
        "/sys/dev/block/" + std::to_string(maj) + ":" + std::to_string(min);
    std::error_code ec;
    const auto resolved = std::filesystem::canonical(dev_sys, ec);
    if (ec) {
        return "Unknown";
    }
    const std::string resolved_str = resolved.string();
    std::filesystem::path cur = resolved;
    for (int depth = 0; depth < 4 && !cur.empty(); ++depth) {
        const auto rot_file = cur / "queue" / "rotational";
        if (std::filesystem::is_regular_file(rot_file, ec) && !ec) {
            std::ifstream rf(rot_file);
            int rot = -1;
            if (rf >> rot) {
                if (rot == 1) return "HDD (rotational)";
                if (resolved_str.find("/nvme") != std::string::npos) return "NVMe SSD";
                return "SSD";
            }
            break;
        }
        cur = cur.parent_path();
    }
    return "Unknown";
#elif defined(__APPLE__)
    return "Apple SSD / APFS";
#else
    return "Unknown";
#endif
}

std::string cpu_arch_name() {
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
    return "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64";
#else
    return "unknown";
#endif
}

std::string platform_name() {
#ifdef _WIN32
    return "Windows (" + cpu_arch_name() + ")";
#elif defined(__linux__)
    return "Linux (" + cpu_arch_name() + ")";
#elif defined(__APPLE__)
    return "macOS (" + cpu_arch_name() + ")";
#else
    return "Unknown (" + cpu_arch_name() + ")";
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
    collect_path_env("TMPDIR", "<TEMP>");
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
    auto scrub_ident_val = [&](const std::string& val, const char* placeholder) {
        if (val.empty()) return;
        replace_all_icase(text, "/" + val + "/", std::string("/") + placeholder + "/", false);
        replace_all_icase(text, "\\" + val + "\\", std::string("\\") + placeholder + "\\", false);
        if (val.size() >= 3) {
            replace_all_icase(text, val, placeholder, true);
        }
    };
    auto scrub_ident_env = [&](const char* env_name, const char* placeholder) {
        scrub_ident_val(mmep::io::get_env_utf8(env_name), placeholder);
    };
    scrub_ident_env("COMPUTERNAME", "<HOST>");
    scrub_ident_env("HOSTNAME", "<HOST>");
#ifndef _WIN32
    {
        char hbuf[256]{};
        if (::gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0] != '\0') {
            hbuf[sizeof(hbuf) - 1] = '\0';
            const std::string full_host(hbuf);
            scrub_ident_val(full_host, "<HOST>");
            if (const std::size_t dot = full_host.find('.'); dot != std::string::npos && dot >= 3) {
                scrub_ident_val(full_host.substr(0, dot), "<HOST>");
            }
        }
    }
#endif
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

    const std::string cpu_name = input.cpu_model.empty() ? detect_cpu_model_name() : input.cpu_model;
    const std::string storage_kind = input.storage_type.empty()
        ? detect_storage_media_type(log_dir.empty() ? input.active_log_path : log_dir)
        : input.storage_type;

    std::ostringstream oss;
    oss << "MMEP Bug Report Diagnostics\n"
        << "===========================\n"
        << "Version: 0.0.1\n"
        << "Commit: " << MMEP_GIT_COMMIT_HASH << "\n"
        << "Platform: " << platform_name() << "\n"
        << "CPU: " << cpu_name << "\n"
        << "Storage: " << storage_kind << "\n"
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

    std::vector<std::string> added_names;
    auto already_added = [&](const std::string& zname) -> bool {
        return std::find(added_names.begin(), added_names.end(), zname) != added_names.end();
    };

    if (!input.active_log_path.empty()) {
        const std::size_t before_sz = entries.size();
        try_append_sanitized_log(
            input.active_log_path, "mmep-desktop.log", input.extra_private_strings, entries);
        if (entries.size() > before_sz) {
            added_names.push_back("mmep-desktop.log");
        }
    }
    if (!log_dir.empty()) {
        auto add_named_log = [&](const std::filesystem::path& p, const std::string& zname) {
            if (already_added(zname)) return;
            const std::size_t before_sz = entries.size();
            try_append_sanitized_log(p, zname, input.extra_private_strings, entries);
            if (entries.size() > before_sz) {
                added_names.push_back(zname);
            }
        };
        add_named_log(log_dir / "mmep-desktop.prev.log", "mmep-desktop.prev.log");
        add_named_log(log_dir / "crash.log", "crash.log");

        // Pack ALL remaining *.log files from log_dir into the single unified bug-report ZIP
        std::error_code dec;
        if (std::filesystem::is_directory(log_dir, dec) && !dec) {
            std::vector<std::filesystem::path> extra_logs;
            for (auto it = std::filesystem::directory_iterator(
                     log_dir, std::filesystem::directory_options::skip_permission_denied, dec);
                 !dec && it != std::filesystem::directory_iterator();
                 it.increment(dec)) {
                std::error_code fec;
                if (it->is_symlink(fec) || fec || !it->is_regular_file(fec) || fec) continue;
                const std::string ext = to_lower_fold(mmep::io::path_to_utf8(it->path().extension()));
                if (ext == ".log") {
                    extra_logs.push_back(it->path());
                }
            }
            std::sort(extra_logs.begin(), extra_logs.end());
            for (const auto& lp : extra_logs) {
                if (added_names.size() >= 32) break;
                const std::string fname = mmep::io::path_to_utf8(lp.filename());
                if (fname.empty() || fname == "." || fname == "..") continue;
                add_named_log(lp, fname);
            }
        }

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

    // Build uncompressed (STORE / method 0) unified ZIP archive with diagnostics + all logs
    auto zip_res = mmep::io::create_zip_in_memory(entries, false);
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
