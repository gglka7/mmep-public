// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstdint>
#include <filesystem>
#include <span>

namespace mmep::io {

// Writes bytes to a sibling temporary file, flushes OS buffers to disk (fsync / FlushFileBuffers),
// atomically replaces target, and syncs the parent directory on POSIX.
// On any error, the temporary file is removed and the original target remains untouched.
[[nodiscard]] Result<bool> write_file_atomic_durable(
    const std::filesystem::path& target,
    std::span<const std::uint8_t> data);

} // namespace mmep::io
