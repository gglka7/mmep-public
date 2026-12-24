// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <filesystem>

namespace mmep::desktop {

// Installs async-signal-safe (Linux) / SEH MiniDump (Windows) crash handlers
// that write crash.log (and crash.dmp on Windows) into log_dir.
void install_crash_handlers(const std::filesystem::path& log_dir);

// Returns true if a crash.log or crash.dmp file already exists in log_dir
// (e.g. left over from a previous crashed session).
[[nodiscard]] bool has_previous_crash_artifact(const std::filesystem::path& log_dir) noexcept;

} // namespace mmep::desktop
