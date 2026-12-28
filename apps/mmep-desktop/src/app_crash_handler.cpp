// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_crash_handler.hpp"

#include "mmep/io/path_utf8.hpp"

#include <atomic>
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
#elif defined(__linux__) || defined(__APPLE__)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mmep::desktop {
namespace {

#ifdef _WIN32
wchar_t g_crash_dir_w[1024]{};
wchar_t g_crash_dmp_w[1100]{};
wchar_t g_crash_log_w[1100]{};
std::atomic_flag g_win_crash_entered = ATOMIC_FLAG_INIT;
std::atomic<bool> g_win_crash_done{false};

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

struct WinDumpWorkerArgs {
    EXCEPTION_POINTERS* ex = nullptr;
    DWORD crashing_tid = 0;
    const char* reason_label = "Windows SEH";
    BOOL ok = FALSE;
    DWORD last_err = 0;
};

DWORD WINAPI mmep_win_dump_worker(LPVOID param) noexcept {
    auto* args = static_cast<WinDumpWorkerArgs*>(param);
    if (args == nullptr) {
        return 1;
    }
    // Write crash.log header on the dedicated helper thread's fresh stack so EXCEPTION_STACK_OVERFLOW
    // never overflows again inside snprintf / CreateFileW!
    char header[512]{};
    if (args->ex != nullptr && args->ex->ExceptionRecord != nullptr) {
        const unsigned long code = static_cast<unsigned long>(args->ex->ExceptionRecord->ExceptionCode);
        const void* addr = args->ex->ExceptionRecord->ExceptionAddress;
        std::snprintf(
            header,
            sizeof(header),
            "=== MMEP Crash (%s) ===\nCommit: %s\nExceptionCode: 0x%08lX\nAddress: %p\n",
            args->reason_label != nullptr ? args->reason_label : "Windows SEH",
            MMEP_GIT_COMMIT_HASH,
            code,
            addr);
    } else {
        std::snprintf(
            header,
            sizeof(header),
            "=== MMEP Crash (%s) ===\nCommit: %s\n",
            args->reason_label != nullptr ? args->reason_label : "Windows SEH",
            MMEP_GIT_COMMIT_HASH);
    }
    write_crash_text_win(header);

    if (g_crash_dmp_w[0] == L'\0') {
        return 1;
    }
    HANDLE dump_file = CreateFileW(
        g_crash_dmp_w,
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (dump_file == INVALID_HANDLE_VALUE) {
        args->ok = FALSE;
        args->last_err = GetLastError();
        return 1;
    }
    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = args->crashing_tid;
    mei.ExceptionPointers = args->ex;
    mei.ClientPointers = FALSE;
    args->ok = MiniDumpWriteDump(
        GetCurrentProcess(),
        GetCurrentProcessId(),
        dump_file,
        static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo),
        args->ex != nullptr ? &mei : nullptr,
        nullptr,
        nullptr);
    if (!args->ok) {
        args->last_err = GetLastError();
    }
    CloseHandle(dump_file);
    if (!args->ok) {
        DeleteFileW(g_crash_dmp_w);
    }
    if (args->ok) {
        write_crash_text_win("MiniDump written to crash.dmp\n");
    } else {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "MiniDumpWriteDump failed (GetLastError=%lu)\n",
                      static_cast<unsigned long>(args->last_err));
        write_crash_text_win(buf);
    }
    return args->ok ? 0 : 1;
}

void write_minidump_from_helper_thread(EXCEPTION_POINTERS* ex, const char* reason_label) noexcept {
    WinDumpWorkerArgs args{};
    args.ex = ex;
    args.crashing_tid = GetCurrentThreadId();
    args.reason_label = reason_label;
    // Run crash.log + MiniDumpWriteDump on a dedicated thread with a fresh stack so stack overflows succeed safely.
    HANDLE th = CreateThread(nullptr, 0, mmep_win_dump_worker, &args, 0, nullptr);
    if (th != nullptr) {
        WaitForSingleObject(th, 10000);
        CloseHandle(th);
    } else {
        (void)mmep_win_dump_worker(&args);
    }
    g_win_crash_done.store(true, std::memory_order_release);
}

LONG WINAPI mmep_unhandled_exception_filter(EXCEPTION_POINTERS* ex) noexcept {
    if (g_win_crash_entered.test_and_set(std::memory_order_acq_rel)) {
        // Wait briefly for the first crashing thread to finish flushing crash.dmp instead of killing it mid-write!
        for (int i = 0; i < 100 && !g_win_crash_done.load(std::memory_order_acquire); ++i) {
            Sleep(50);
        }
        return EXCEPTION_EXECUTE_HANDLER;
    }
    write_minidump_from_helper_thread(ex, "Windows SEH");
    return EXCEPTION_EXECUTE_HANDLER;
}

void mmep_terminate_handler() noexcept {
    if (!g_win_crash_entered.test_and_set(std::memory_order_acq_rel)) {
        write_minidump_from_helper_thread(nullptr, "std::terminate");
    } else {
        for (int i = 0; i < 100 && !g_win_crash_done.load(std::memory_order_acquire); ++i) {
            Sleep(50);
        }
    }
    std::abort();
}

void mmep_purecall_handler() noexcept {
    if (!g_win_crash_entered.test_and_set(std::memory_order_acq_rel)) {
        write_minidump_from_helper_thread(nullptr, "purecall");
    } else {
        for (int i = 0; i < 100 && !g_win_crash_done.load(std::memory_order_acquire); ++i) {
            Sleep(50);
        }
    }
    std::abort();
}

#elif defined(__linux__) || defined(__APPLE__)
char g_crash_log_path[1024]{};
alignas(16) unsigned char g_alt_signal_stack[65536]{};
std::atomic_flag g_posix_crash_entered = ATOMIC_FLAG_INIT;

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

const char* signal_name_safe(int sig) noexcept {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGABRT: return "SIGABRT";
        case SIGFPE:  return "SIGFPE";
        case SIGILL:  return "SIGILL";
        case SIGBUS:  return "SIGBUS";
        default:      return "UNKNOWN";
    }
}

void mmep_posix_signal_handler(int sig) noexcept {
    // Strictly async-signal-safe: NEVER call backtrace()/dlopen()/malloc() here
    // (those deadlock if the crash happened inside malloc/Mesa/Vulkan/ld.so).
    if (g_posix_crash_entered.test_and_set(std::memory_order_acq_rel)) {
        ::_exit(128 + (sig & 0x7F));
    }
    if (g_crash_log_path[0] != '\0') {
        const int fd = ::open(g_crash_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            safe_write_str(fd, "\n=== MMEP Crash (POSIX signal) ===\nCommit: ");
            safe_write_str(fd, MMEP_GIT_COMMIT_HASH);
            safe_write_str(fd, "\nSignal: ");
            safe_write_int(fd, sig);
            safe_write_str(fd, " (");
            safe_write_str(fd, signal_name_safe(sig));
            safe_write_str(fd, ")\n");
            ::close(fd);
        }
    }

    // Unblock signal so re-raising invokes the restored default handler immediately.
    sigset_t unblock_set{};
    sigemptyset(&unblock_set);
    sigaddset(&unblock_set, sig);
    (void)::sigprocmask(SIG_UNBLOCK, &unblock_set, nullptr);
    ::raise(sig);
    ::_exit(128 + (sig & 0x7F));
}
#endif

} // namespace

void install_crash_handlers(const std::filesystem::path& log_dir) {
    std::error_code ec;
    std::filesystem::path resolved_dir = log_dir;
    if (resolved_dir.empty()) {
        resolved_dir = std::filesystem::current_path(ec);
        if (ec || resolved_dir.empty()) {
            return;
        }
    }
    std::filesystem::create_directories(resolved_dir, ec);

#ifdef _WIN32
    const std::wstring dir_w = resolved_dir.wstring();
    const std::wstring dmp_w = (resolved_dir / L"crash.dmp").wstring();
    const std::wstring log_w = (resolved_dir / L"crash.log").wstring();
    if (dir_w.size() + 1 < std::size(g_crash_dir_w)) {
        std::wmemcpy(g_crash_dir_w, dir_w.c_str(), dir_w.size() + 1);
    }
    if (dmp_w.size() + 1 < std::size(g_crash_dmp_w)) {
        std::wmemcpy(g_crash_dmp_w, dmp_w.c_str(), dmp_w.size() + 1);
    }
    if (log_w.size() + 1 < std::size(g_crash_log_w)) {
        std::wmemcpy(g_crash_log_w, log_w.c_str(), log_w.size() + 1);
    }
    ULONG stack_guarantee = 32768;
    (void)SetThreadStackGuarantee(&stack_guarantee);
    SetUnhandledExceptionFilter(mmep_unhandled_exception_filter);
    std::set_terminate(mmep_terminate_handler);
    _set_purecall_handler(mmep_purecall_handler);
#elif defined(__linux__) || defined(__APPLE__)
    const std::string log_utf8 = mmep::io::path_to_utf8(resolved_dir / "crash.log");
    if (log_utf8.size() + 1 < sizeof(g_crash_log_path)) {
        std::memcpy(g_crash_log_path, log_utf8.c_str(), log_utf8.size() + 1);
    }
    stack_t alt_ss{};
    alt_ss.ss_sp = g_alt_signal_stack;
    alt_ss.ss_size = sizeof(g_alt_signal_stack);
    alt_ss.ss_flags = 0;
    const bool has_alt_stack = (::sigaltstack(&alt_ss, nullptr) == 0);

    struct sigaction sa{};
    sa.sa_handler = mmep_posix_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND | (has_alt_stack ? SA_ONSTACK : 0);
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
