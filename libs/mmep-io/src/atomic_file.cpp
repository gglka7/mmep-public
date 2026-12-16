// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
#include <unistd.h>
#endif

namespace mmep::io {
namespace {

std::atomic<std::uint64_t> g_tmp_counter{0};
std::atomic<std::uint64_t> g_session_bytes_written{0};

std::filesystem::path make_temp_sibling(const std::filesystem::path& target) {
    const std::uint64_t seq = g_tmp_counter.fetch_add(1, std::memory_order_relaxed);
    auto tmp = target;
    tmp += ".mmep." + std::to_string(seq) + ".tmp";
    return tmp;
}

} // namespace

Result<bool> write_file_atomic_durable(
    const std::filesystem::path& target,
    std::span<const std::uint8_t> data) {
    if (target.empty()) {
        return make_error("Target path for atomic write is empty");
    }

    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return make_error("Failed creating parent directory: " + ec.message());
        }
    }

    const auto tmp = make_temp_sibling(target);

#ifdef _WIN32
    HANDLE h = CreateFileW(
        tmp.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return make_error("Cannot open temporary file for write: " + path_to_utf8(tmp));
    }

    std::size_t written_total = 0;
    while (written_total < data.size()) {
        const std::size_t rem = data.size() - written_total;
        const DWORD chunk = static_cast<DWORD>(rem > 0x40000000ULL ? 0x40000000ULL : rem);
        DWORD written = 0;
        if (!WriteFile(h, data.data() + written_total, chunk, &written, nullptr) || written == 0) {
            const DWORD err = GetLastError();
            CloseHandle(h);
            DeleteFileW(tmp.c_str());
            return make_error("WriteFile failed (" + std::to_string(err) + ") for " + path_to_utf8(target));
        }
        written_total += written;
    }

    if (!FlushFileBuffers(h)) {
        const DWORD err = GetLastError();
        CloseHandle(h);
        DeleteFileW(tmp.c_str());
        return make_error("FlushFileBuffers failed (" + std::to_string(err) + ") for " + path_to_utf8(target));
    }
    CloseHandle(h);

    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tmp.c_str());
        return make_error("Atomic MoveFileExW failed (" + std::to_string(err) + ") for " + path_to_utf8(target));
    }
    add_session_bytes_written(written_total);
    return true;
#else
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return make_error(
            "Cannot open temporary file '" + path_to_utf8(tmp) + "': " + std::strerror(errno));
    }

    std::size_t written_total = 0;
    while (written_total < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written_total, data.size() - written_total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int err = errno;
            ::close(fd);
            std::filesystem::remove(tmp, ec);
            return make_error(
                "Write failed for '" + path_to_utf8(target) + "': " + std::strerror(err));
        }
        written_total += static_cast<std::size_t>(n);
    }

    if (::fsync(fd) != 0) {
        const int err = errno;
        ::close(fd);
        std::filesystem::remove(tmp, ec);
        return make_error(
            "fsync failed for '" + path_to_utf8(target) + "': " + std::strerror(err));
    }
    if (::close(fd) != 0) {
        const int err = errno;
        std::filesystem::remove(tmp, ec);
        return make_error(
            "close failed for '" + path_to_utf8(target) + "': " + std::strerror(err));
    }

    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        return make_error("Atomic rename failed for '" + path_to_utf8(target) + "': " + ec.message());
    }

    // Best-effort sync of parent directory so the rename entry itself survives power loss
    const auto sync_dir = parent.empty() ? std::filesystem::path(".") : parent;
    const int dir_fd = ::open(sync_dir.c_str(), O_RDONLY | O_DIRECTORY);
    if (dir_fd >= 0) {
        (void)::fsync(dir_fd);
        ::close(dir_fd);
    }

    add_session_bytes_written(written_total);
    return true;
#endif
}

Result<bool> clone_or_link_file(
    const std::filesystem::path& src,
    const std::filesystem::path& dst,
    bool allow_hardlink,
    bool* used_zero_copy) {
    if (used_zero_copy != nullptr) {
        *used_zero_copy = false;
    }

    std::error_code ec;
    const auto parent = dst.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return make_error("Failed creating destination directory: " + ec.message());
        }
    }

    // Remove existing destination entry first so reflink/hardlink can replace atomically
    if (std::filesystem::exists(dst, ec)) {
        std::filesystem::remove(dst, ec);
    }

#if defined(__linux__) && defined(FICLONE)
    {
        const int src_fd = ::open(src.c_str(), O_RDONLY);
        if (src_fd >= 0) {
            const int dst_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (dst_fd >= 0) {
                const int rc = ::ioctl(dst_fd, FICLONE, src_fd);
                ::close(dst_fd);
                ::close(src_fd);
                if (rc == 0) {
                    if (used_zero_copy != nullptr) {
                        *used_zero_copy = true;
                    }
                    return true;
                }
                std::error_code rm_ec;
                std::filesystem::remove(dst, rm_ec);
            } else {
                ::close(src_fd);
            }
        }
    }
#endif

    if (allow_hardlink) {
        std::filesystem::create_hard_link(src, dst, ec);
        if (!ec) {
            if (used_zero_copy != nullptr) {
                *used_zero_copy = true;
            }
            return true;
        }
        ec.clear();
    }

    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return make_error("Failed copying file '" + path_to_utf8(src) + "': " + ec.message());
    }
    const auto sz = std::filesystem::file_size(dst, ec);
    if (!ec) {
        add_session_bytes_written(sz);
    }
    return true;
}

std::uint64_t session_bytes_written() noexcept {
    return g_session_bytes_written.load(std::memory_order_relaxed);
}

void add_session_bytes_written(std::uint64_t bytes) noexcept {
    g_session_bytes_written.fetch_add(bytes, std::memory_order_relaxed);
}

void reset_session_bytes_written() noexcept {
    g_session_bytes_written.store(0, std::memory_order_relaxed);
}

} // namespace mmep::io
