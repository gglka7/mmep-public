// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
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
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace mmep::desktop {
namespace {

std::string read_env_utf8(const char* name) {
#ifdef _MSC_VER
    char* buf = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr) {
        std::string val(buf);
        std::free(buf);
        return val;
    }
    return {};
#else
    const char* v = std::getenv(name);
    return (v != nullptr) ? std::string(v) : std::string{};
#endif
}

std::filesystem::path resolve_default_log_path() {
    if (const std::string env_path = read_env_utf8("MMEP_LOG_FILE"); !env_path.empty()) {
        return mmep::io::path_from_utf8(env_path);
    }

    // Если рядом с бинарником создана папка logs/ или маркер portable.mode — пишем логи локально
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        std::error_code ec;
        const std::filesystem::path exe_dir = mmep::io::path_from_utf8(base);
        if (std::filesystem::is_directory(exe_dir / "logs", ec) ||
            std::filesystem::exists(exe_dir / "portable.mode", ec)) {
            return exe_dir / "logs" / "mmep-desktop.log";
        }
    }

#ifdef _WIN32
    if (const std::string local_app = read_env_utf8("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "logs" / "mmep-desktop.log";
    }
#else
    if (const std::string xdg_state = read_env_utf8("XDG_STATE_HOME"); !xdg_state.empty()) {
        return mmep::io::path_from_utf8(xdg_state) / "mmep" / "logs" / "mmep-desktop.log";
    }
    if (const std::string home = read_env_utf8("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".local" / "state" / "mmep" / "logs" / "mmep-desktop.log";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-desktop.log";
}

} // namespace

std::filesystem::path init_desktop_logging(const std::filesystem::path& explicit_log_path) {
    const std::filesystem::path log_path =
        explicit_log_path.empty() ? resolve_default_log_path() : explicit_log_path;

    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());

    std::filesystem::path active_path;
    try {
        std::error_code ec;
        if (log_path.has_parent_path()) {
            std::filesystem::create_directories(log_path.parent_path(), ec);
        }
        // 3 ротируемых файла по 5 МиБ
        constexpr std::size_t kMaxFileSize = 5ULL * 1024ULL * 1024ULL;
        constexpr std::size_t kMaxFiles = 3;
        auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            mmep::io::path_to_utf8(log_path),
            kMaxFileSize,
            kMaxFiles);
        sinks.push_back(std::move(file_sink));
        active_path = log_path;
    } catch (...) {
        // Если путь недоступен на запись — пробуем временную папку
        try {
            const std::filesystem::path fallback =
                std::filesystem::temp_directory_path() / "mmep-desktop.log";
            auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
                mmep::io::path_to_utf8(fallback),
                5ULL * 1024ULL * 1024ULL,
                2);
            sinks.push_back(std::move(file_sink));
            active_path = fallback;
        } catch (...) {
            // Продолжаем только с консольным выводом
        }
    }

    auto logger = std::make_shared<spdlog::logger>("mmep", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::info);
    // Буферизируем info-логи (сброс раз в 3 сек и немедленно на warn/err), чтобы не изнашивать SSD
    logger->flush_on(spdlog::level::warn);
    logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
    spdlog::set_default_logger(std::move(logger));
    spdlog::flush_every(std::chrono::seconds(3));

    if (!active_path.empty()) {
        const std::uint64_t total_ram_mb = get_system_total_ram_bytes() / (1024ULL * 1024ULL);
        const std::uint64_t safe_budget_mb = compute_safe_rss_budget_bytes() / (1024ULL * 1024ULL);
        spdlog::info(
            "=== MMEP Desktop v0.0.1 started | Log: {} | System RAM: {} MiB | Soft RSS budget: {} MiB ===",
            mmep::io::path_to_utf8(active_path),
            total_ram_mb,
            safe_budget_mb);
    }

    return active_path;
}

std::uint64_t get_process_rss_bytes() noexcept {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<std::uint64_t>(pmc.WorkingSetSize);
    }
    return 0ULL;
#else
    std::ifstream f("/proc/self/statm");
    if (!f) {
        return 0ULL;
    }
    std::uint64_t total_pages = 0;
    std::uint64_t rss_pages = 0;
    if (!(f >> total_pages >> rss_pages)) {
        return 0ULL;
    }
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        return 0ULL;
    }
    return rss_pages * static_cast<std::uint64_t>(page_size);
#endif
}

std::uint64_t get_system_total_ram_bytes() noexcept {
#ifdef _WIN32
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) {
        return static_cast<std::uint64_t>(st.ullTotalPhys);
    }
    return 0ULL;
#else
    std::ifstream f("/proc/meminfo");
    if (!f) {
        return 0ULL;
    }
    std::string key;
    std::uint64_t kb = 0;
    std::string unit;
    while (f >> key >> kb >> unit) {
        if (key == "MemTotal:") {
            return kb * 1024ULL;
        }
    }
    return 0ULL;
#endif
}

std::uint64_t compute_safe_rss_budget_bytes() noexcept {
    constexpr std::uint64_t kMinBudget = 1536ULL * 1024ULL * 1024ULL; // 1.5 GiB
    constexpr std::uint64_t kMaxBudget = 4096ULL * 1024ULL * 1024ULL; // 4.0 GiB
    const std::uint64_t total = get_system_total_ram_bytes();
    if (total == 0) {
        return 2560ULL * 1024ULL * 1024ULL; // 2.5 GiB fallback
    }
    // Держим мягкий потолок <= 30% от всей физической RAM (на 16 ГиБ ~ 4.0 ГиБ cap, на 8 ГиБ ~ 2.4 ГиБ),
    // чтобы система и браузер пользователя никогда не попадали под OOM-killer.
    const std::uint64_t target = (total * 30ULL) / 100ULL;
    return std::clamp(target, kMinBudget, kMaxBudget);
}

} // namespace mmep::desktop
