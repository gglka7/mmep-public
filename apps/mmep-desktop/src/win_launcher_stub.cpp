// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
//
// Lightweight native Windows GUI launcher wrapper for mmep-desktop.exe.
// Compiles with a preset CLI flag (e.g. --backend=vulkan, --safe-mode, --gpu-debug)
// so Windows users can double-click a helper .exe without opening a terminal.

#ifndef _WIN32
#error "win_launcher_stub.cpp is Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

#ifndef MMEP_LAUNCH_FLAG
#define MMEP_LAUNCH_FLAG L""
#endif

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int) {
    wchar_t self_path[32768] = {};
    const DWORD n = GetModuleFileNameW(nullptr, self_path, static_cast<DWORD>(sizeof(self_path) / sizeof(wchar_t)));
    if (n == 0 || n >= static_cast<DWORD>(sizeof(self_path) / sizeof(wchar_t))) {
        MessageBoxW(nullptr, L"Failed to resolve launcher path.", L"MMEP Launcher", MB_OK | MB_ICONERROR);
        return 1;
    }

    std::wstring dir(self_path, n);
    const std::size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        dir.resize(slash + 1);
    } else {
        dir.clear();
    }

    const std::wstring target_exe = dir + L"mmep-desktop.exe";
    const DWORD attrs = GetFileAttributesW(target_exe.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        const std::wstring msg =
            L"mmep-desktop.exe was not found next to this launcher:\n" + target_exe +
            L"\n\nPlease extract the entire portable ZIP archive into one folder.";
        MessageBoxW(nullptr, msg.c_str(), L"MMEP Launcher", MB_OK | MB_ICONERROR);
        return 1;
    }

    std::wstring cmdline = L"\"" + target_exe + L"\"";
    const std::wstring preset_flag = MMEP_LAUNCH_FLAG;
    if (!preset_flag.empty()) {
        cmdline += L" ";
        cmdline += preset_flag;
    }
    if (lpCmdLine != nullptr && lpCmdLine[0] != L'\0') {
        cmdline += L" ";
        cmdline += lpCmdLine;
    }
    if (cmdline.size() >= 32767) {
        MessageBoxW(nullptr, L"Command line exceeds Windows 32767 character limit.", L"MMEP Launcher", MB_OK | MB_ICONERROR);
        return 1;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(
        target_exe.c_str(),
        cmdline.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        nullptr,
        &si,
        &pi);
    if (!ok) {
        const DWORD err = GetLastError();
        const std::wstring msg =
            L"Failed to launch mmep-desktop.exe (Win32 error " + std::to_wstring(err) + L").";
        MessageBoxW(nullptr, msg.c_str(), L"MMEP Launcher", MB_OK | MB_ICONERROR);
        return 1;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
