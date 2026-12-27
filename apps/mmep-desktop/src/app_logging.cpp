// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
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
#include <malloc.h>
#include <psapi.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#ifdef __GLIBC__
#include <malloc.h>
#endif
#endif

#include "mmep_version_gen.hpp"
#ifndef MMEP_GIT_COMMIT_HASH
#define MMEP_GIT_COMMIT_HASH "unknown"
#endif

namespace mmep::desktop {
namespace {

std::string read_env_utf8(const char* name) {
    return mmep::io::get_env_utf8(name);
}

std::atomic<std::uint64_t> g_probe_seq{1};

bool is_directory_writable_for_logs(const std::filesystem::path& dir) noexcept {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec || !std::filesystem::is_directory(dir, ec) || ec) {
        return false;
    }
#ifdef _WIN32
    const auto pid = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
    const auto seq = g_probe_seq.fetch_add(1, std::memory_order_relaxed);
    const std::filesystem::path probe =
        dir / (".mmep_write_probe." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp");
    {
        std::ofstream ofs(probe, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) {
            return false;
        }
    }
    std::filesystem::remove(probe, ec);
    return true;
}

spdlog::filename_t to_spdlog_filename(const std::filesystem::path& p) {
#if defined(_WIN32) && defined(SPDLOG_WCHAR_FILENAMES)
    return p.wstring();
#else
    return mmep::io::path_to_utf8(p);
#endif
}

std::filesystem::path resolve_default_log_path() {
    if (const std::string env_path = read_env_utf8("MMEP_LOG_FILE"); !env_path.empty()) {
        return mmep::io::path_from_utf8(env_path);
    }

    // По умолчанию пытаемся хранить логи рядом с приложением (<exe_dir>/logs/mmep-desktop.log),
    // чтобы тестерам было легко сразу найти и переслать лог. Если папка read-only
    // (Program Files, AppImage, Defender CFA) — тихо переходим в пользовательскую папку.
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        const std::filesystem::path exe_dir = mmep::io::path_from_utf8(base);
        const std::filesystem::path portable_logs = exe_dir / "logs";
        if (is_directory_writable_for_logs(portable_logs)) {
            return portable_logs / "mmep-desktop.log";
        }
    }

#ifdef _WIN32
    if (const std::string local_app = read_env_utf8("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "logs" / "mmep-desktop.log";
    }
#elif defined(__APPLE__)
    if (const std::string home = read_env_utf8("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / "Library" / "Logs" / "MMEP" / "mmep-desktop.log";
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
        // Сохраняем копию лога прошлой сессии (mmep-desktop.prev.log) перед запуском ротируемого синка
        if (std::filesystem::is_regular_file(log_path, ec) && !ec &&
            std::filesystem::file_size(log_path, ec) > 0 && !ec) {
            const std::filesystem::path prev_path = log_path.parent_path() / "mmep-desktop.prev.log";
            std::filesystem::copy_file(
                log_path, prev_path, std::filesystem::copy_options::overwrite_existing, ec);
            ec.clear();
        }
        // 3 ротируемых файла по 5 МиБ
        constexpr std::size_t kMaxFileSize = 5ULL * 1024ULL * 1024ULL;
        constexpr std::size_t kMaxFiles = 3;
        auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            to_spdlog_filename(log_path),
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
                to_spdlog_filename(fallback),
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
            "=== MMEP Desktop v0.0.1 ({}) started | Log: {} | System RAM: {} MiB | Soft RSS budget: {} MiB ===",
            MMEP_GIT_COMMIT_HASH,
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
#elif defined(__APPLE__)
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return static_cast<std::uint64_t>(info.resident_size);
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
#elif defined(__APPLE__)
    std::uint64_t mem_bytes = 0;
    std::size_t len = sizeof(mem_bytes);
    if (::sysctlbyname("hw.memsize", &mem_bytes, &len, nullptr, 0) == 0) {
        return mem_bytes;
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

void configure_allocator_for_streaming() noexcept {
#if defined(__GLIBC__)
    // Предотвращаем динамический рост mmap_threshold до 32 МиБ на 16 воркерах,
    // из-за которого glibc удерживает гигабайты освобождённых буферов мешинга в RSS.
    ::mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    ::mallopt(M_TRIM_THRESHOLD, 256 * 1024);
    ::mallopt(M_ARENA_MAX, 4);
#endif
}

void release_unused_heap_memory() noexcept {
#if defined(__GLIBC__)
    (void)::malloc_trim(0);
#elif defined(_WIN32)
    (void)::_heapmin();
#endif
}

} // namespace mmep::desktop
