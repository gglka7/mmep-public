// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_crash_handler.hpp"

#include "mmep/io/path_utf8.hpp"

#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>

#include "mmep_version_gen.hpp"
#ifndef MMEP_GIT_COMMIT_HASH
#define MMEP_GIT_COMMIT_HASH "unknown"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <cstdlib>
#elif defined(__linux__)
#include <csignal>
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mmep::desktop {
namespace {

#ifdef _WIN32
wchar_t g_crash_dir_w[1024]{};
wchar_t g_crash_dmp_w[1100]{};
wchar_t g_crash_log_w[1100]{};

void write_crash_text_win(const char* text) noexcept {
    if (g_crash_log_w[0] == L'\0' || text == nullptr) {
        return;
    }
    HANDLE h = CreateFileW(
        g_crash_log_w,
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    SetFilePointer(h, 0, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(h);
}

LONG WINAPI mmep_unhandled_exception_filter(EXCEPTION_POINTERS* ex) noexcept {
    char header[512]{};
    const unsigned long code = (ex != nullptr && ex->ExceptionRecord != nullptr)
        ? static_cast<unsigned long>(ex->ExceptionRecord->ExceptionCode)
        : 0UL;
    const void* addr = (ex != nullptr && ex->ExceptionRecord != nullptr)
        ? ex->ExceptionRecord->ExceptionAddress
        : nullptr;
    std::snprintf(
        header,
        sizeof(header),
        "=== MMEP Crash (Windows SEH) ===\nCommit: %s\nExceptionCode: 0x%08lX\nAddress: %p\n",
        MMEP_GIT_COMMIT_HASH,
        code,
        addr);
    write_crash_text_win(header);

    if (g_crash_dmp_w[0] != L'\0') {
        HANDLE dump_file = CreateFileW(
            g_crash_dmp_w,
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (dump_file != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei{};
            mei.ThreadId = GetCurrentThreadId();
            mei.ExceptionPointers = ex;
            mei.ClientPointers = FALSE;
            MiniDumpWriteDump(
                GetCurrentProcess(),
                GetCurrentProcessId(),
                dump_file,
                static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo),
                ex != nullptr ? &mei : nullptr,
                nullptr,
                nullptr);
            CloseHandle(dump_file);
            write_crash_text_win("MiniDump written to crash.dmp\n");
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void mmep_terminate_handler() noexcept {
    write_crash_text_win("=== MMEP Crash (std::terminate) ===\nCommit: " MMEP_GIT_COMMIT_HASH "\n");
    std::abort();
}

void mmep_purecall_handler() noexcept {
    write_crash_text_win("=== MMEP Crash (purecall) ===\nCommit: " MMEP_GIT_COMMIT_HASH "\n");
    std::abort();
}

#elif defined(__linux__)
char g_crash_log_path[1024]{};

void safe_write_str(int fd, const char* s) noexcept {
    if (fd < 0 || s == nullptr) {
        return;
    }
    std::size_t len = 0;
    while (s[len] != '\0') {
        ++len;
    }
    const ssize_t ignored = ::write(fd, s, len);
    (void)ignored;
}

void safe_write_int(int fd, int value) noexcept {
    char buf[32]{};
    int pos = 0;
    unsigned int u = 0;
    if (value < 0) {
        buf[pos++] = '-';
        u = static_cast<unsigned int>(-(value + 1)) + 1U;
    } else {
        u = static_cast<unsigned int>(value);
    }
    char rev[16]{};
    int rlen = 0;
    do {
        rev[rlen++] = static_cast<char>('0' + (u % 10U));
        u /= 10U;
    } while (u > 0 && rlen < static_cast<int>(sizeof(rev)));
    while (rlen > 0) {
        buf[pos++] = rev[--rlen];
    }
    const ssize_t ignored = ::write(fd, buf, static_cast<std::size_t>(pos));
    (void)ignored;
}

void mmep_posix_signal_handler(int sig) noexcept {
    if (g_crash_log_path[0] != '\0') {
        const int fd = ::open(g_crash_log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            safe_write_str(fd, "\n=== MMEP Crash (POSIX signal) ===\nCommit: ");
            safe_write_str(fd, MMEP_GIT_COMMIT_HASH);
            safe_write_str(fd, "\nSignal: ");
            safe_write_int(fd, sig);
            safe_write_str(fd, "\nBacktrace:\n");
            void* frames[64]{};
            const int n = ::backtrace(frames, 64);
            ::backtrace_symbols_fd(frames, n, fd);
            ::close(fd);
        }
    }
    ::raise(sig);
}
#endif

} // namespace

void install_crash_handlers(const std::filesystem::path& log_dir) {
    if (log_dir.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(log_dir, ec);

#ifdef _WIN32
    const std::wstring dir_w = log_dir.wstring();
    const std::wstring dmp_w = (log_dir / L"crash.dmp").wstring();
    const std::wstring log_w = (log_dir / L"crash.log").wstring();
    if (dir_w.size() + 1 < std::size(g_crash_dir_w)) {
        std::wmemcpy(g_crash_dir_w, dir_w.c_str(), dir_w.size() + 1);
    }
    if (dmp_w.size() + 1 < std::size(g_crash_dmp_w)) {
        std::wmemcpy(g_crash_dmp_w, dmp_w.c_str(), dmp_w.size() + 1);
    }
    if (log_w.size() + 1 < std::size(g_crash_log_w)) {
        std::wmemcpy(g_crash_log_w, log_w.c_str(), log_w.size() + 1);
    }
    SetUnhandledExceptionFilter(mmep_unhandled_exception_filter);
    std::set_terminate(mmep_terminate_handler);
    _set_purecall_handler(mmep_purecall_handler);
#elif defined(__linux__)
    const std::string log_utf8 = mmep::io::path_to_utf8(log_dir / "crash.log");
    if (log_utf8.size() + 1 < sizeof(g_crash_log_path)) {
        std::memcpy(g_crash_log_path, log_utf8.c_str(), log_utf8.size() + 1);
    }
    struct sigaction sa{};
    sa.sa_handler = mmep_posix_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    static constexpr int kSignals[] = {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS};
    for (int sig : kSignals) {
        sigaction(sig, &sa, nullptr);
    }
#endif
}

bool has_previous_crash_artifact(const std::filesystem::path& log_dir) noexcept {
    if (log_dir.empty()) {
        return false;
    }
    std::error_code ec;
    const auto log_p = log_dir / "crash.log";
    if (std::filesystem::is_regular_file(log_p, ec) && !ec &&
        std::filesystem::file_size(log_p, ec) > 0 && !ec) {
        return true;
    }
    ec.clear();
    const auto dmp_p = log_dir / "crash.dmp";
    if (std::filesystem::is_regular_file(dmp_p, ec) && !ec &&
        std::filesystem::file_size(dmp_p, ec) > 0 && !ec) {
        return true;
    }
    return false;
}

} // namespace mmep::desktop
