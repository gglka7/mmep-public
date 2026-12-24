// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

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

// Reads an environment variable losslessly as UTF-8 on all platforms
// (uses _wdupenv_s on Windows to preserve Cyrillic/Unicode usernames & paths).
[[nodiscard]] inline std::string get_env_utf8(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return {};
    }
#ifdef _WIN32
    std::wstring wname;
    for (const char* p = name; *p != '\0'; ++p) {
        wname.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
    }
    wchar_t* wbuf = nullptr;
    std::size_t wlen = 0;
    if (_wdupenv_s(&wbuf, &wlen, wname.c_str()) == 0 && wbuf != nullptr) {
        std::filesystem::path p(wbuf);
        std::free(wbuf);
        return path_to_utf8(p);
    }
    return {};
#else
    const char* v = std::getenv(name);
    return (v != nullptr) ? std::string(v) : std::string{};
#endif
}

// Returns process command-line arguments encoded as UTF-8 on all platforms.
// On Windows uses GetCommandLineW() + CommandLineToArgvW() so Cyrillic/Unicode
// CLI paths never degrade through the legacy ANSI code page (even under Wine/older Windows).
[[nodiscard]] std::vector<std::string> get_cli_args_utf8(int argc, char** argv);

// Switches the attached Windows console to UTF-8 code page (no-op on POSIX).
void init_console_utf8() noexcept;

} // namespace mmep::io
