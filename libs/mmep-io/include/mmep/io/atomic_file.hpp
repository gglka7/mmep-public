// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstdint>
#include <filesystem>
#include <span>

namespace mmep::io {

// Generates a unique sibling temporary file path (PID + monotonic sequence).
[[nodiscard]] std::filesystem::path make_unique_temp_sibling(const std::filesystem::path& target);

// Atomically replaces target with tmp (with Windows Defender retry on sharing violation
// and best-effort parent directory fsync on POSIX). Removes tmp on failure.
[[nodiscard]] Result<bool> rename_file_atomic_durable(
    const std::filesystem::path& tmp,
    const std::filesystem::path& target);

// Writes bytes to a sibling temporary file, flushes OS buffers to disk (fsync / FlushFileBuffers),
// atomically replaces target, and syncs the parent directory on POSIX.
// On any error, the temporary file is removed and the original target remains untouched.
[[nodiscard]] Result<bool> write_file_atomic_durable(
    const std::filesystem::path& target,
    std::span<const std::uint8_t> data);

// Zero-write-amplification file clone helper: tries CoW reflink (Linux FICLONE) -> hardlink
// (when allow_hardlink is true) -> standard file copy fallback.
// Safe for files subsequently overwritten via atomic temp+rename (which breaks hardlinks cleanly).
[[nodiscard]] Result<bool> clone_or_link_file(
    const std::filesystem::path& src,
    const std::filesystem::path& dst,
    bool allow_hardlink = true,
    bool* used_zero_copy = nullptr);

// Lock-free telemetry of bytes written to disk by MMEP during the current process session.
[[nodiscard]] std::uint64_t session_bytes_written() noexcept;
void add_session_bytes_written(std::uint64_t bytes) noexcept;
void reset_session_bytes_written() noexcept;

} // namespace mmep::io
