// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/path_utf8.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <cwchar>
#endif

namespace mmep::io {

std::vector<std::string> get_cli_args_utf8(int argc, char** argv) {
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv != nullptr && wargc > 0) {
        std::vector<std::string> out;
        out.reserve(static_cast<std::size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            const wchar_t* ws = wargv[i];
            if (ws == nullptr || ws[0] == L'\0') {
                out.emplace_back();
                continue;
            }
            const int wlen = static_cast<int>(std::wcslen(ws));
            const int utf8_len = WideCharToMultiByte(
                CP_UTF8, 0, ws, wlen, nullptr, 0, nullptr, nullptr);
            if (utf8_len > 0) {
                std::string s(static_cast<std::size_t>(utf8_len), '\0');
                WideCharToMultiByte(
                    CP_UTF8, 0, ws, wlen, s.data(), utf8_len, nullptr, nullptr);
                out.push_back(std::move(s));
            } else {
                out.emplace_back();
            }
        }
        LocalFree(wargv);
        return out;
    }
    if (wargv != nullptr) {
        LocalFree(wargv);
    }
#endif
    std::vector<std::string> out;
    if (argc > 0 && argv != nullptr) {
        out.reserve(static_cast<std::size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            out.emplace_back(argv[i] != nullptr ? argv[i] : "");
        }
    }
    return out;
}

void init_console_utf8() noexcept {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

} // namespace mmep::io
