// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#ifdef __linux__
#include <linux/fs.h>
#elif defined(__APPLE__)
#include <sys/clonefile.h>
#endif
#include <unistd.h>
#endif

namespace mmep::io {
namespace {

std::atomic<std::uint64_t> g_tmp_counter{0};
std::atomic<std::uint64_t> g_session_bytes_written{0};

std::uint64_t current_process_id() noexcept {
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

std::filesystem::path make_temp_sibling(const std::filesystem::path& target) {
    const std::uint64_t seq = g_tmp_counter.fetch_add(1, std::memory_order_relaxed);
    auto tmp = target;
    tmp += ".mmep." + std::to_string(current_process_id()) + "." + std::to_string(seq) + ".tmp";
    return tmp;
}

#if defined(__linux__) && defined(FICLONE)
std::mutex g_no_reflink_dev_mutex;
std::set<std::pair<dev_t, dev_t>> g_no_reflink_dev_pairs;

bool is_reflink_known_unsupported(dev_t src_dev, dev_t dst_dev) {
    std::lock_guard lock(g_no_reflink_dev_mutex);
    return g_no_reflink_dev_pairs.contains({src_dev, dst_dev});
}

void mark_reflink_unsupported(dev_t src_dev, dev_t dst_dev) {
    std::lock_guard lock(g_no_reflink_dev_mutex);
    g_no_reflink_dev_pairs.insert({src_dev, dst_dev});
}
#endif

} // namespace

std::filesystem::path make_unique_temp_sibling(const std::filesystem::path& target) {
    return make_temp_sibling(target);
}

Result<bool> rename_file_atomic_durable(
    const std::filesystem::path& tmp,
    const std::filesystem::path& target) {
    if (tmp.empty() || target.empty()) {
        return make_error("Source or target path for atomic rename is empty");
    }
#ifdef _WIN32
    DWORD move_err = 0;
    bool moved = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        move_err = GetLastError();
        if (move_err != ERROR_SHARING_VIOLATION && move_err != ERROR_ACCESS_DENIED) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5 << attempt));
    }
    if (!moved) {
        DeleteFileW(tmp.c_str());
        return make_error("Atomic MoveFileExW failed (" + std::to_string(move_err) + ") for " + path_to_utf8(target));
    }
    return true;
#else
    std::error_code ec;
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        return make_error("Atomic rename failed for '" + path_to_utf8(target) + "': " + ec.message());
    }
    const auto parent = target.parent_path();
    const auto sync_dir = parent.empty() ? std::filesystem::path(".") : parent;
    const int dir_fd = ::open(sync_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd >= 0) {
        (void)::fsync(dir_fd);
        ::close(dir_fd);
    }
    return true;
#endif
}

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

    std::filesystem::path tmp;

#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 16; ++attempt) {
        tmp = make_temp_sibling(target);
        h = CreateFileW(
            tmp.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            break;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) {
            break;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        return make_error("Cannot create unique temporary file for write: " + path_to_utf8(tmp));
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

    // Retry MoveFileExW transiently on ERROR_SHARING_VIOLATION / ERROR_ACCESS_DENIED (Windows Defender scan)
    DWORD move_err = 0;
    bool moved = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        move_err = GetLastError();
        if (move_err != ERROR_SHARING_VIOLATION && move_err != ERROR_ACCESS_DENIED) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5 << attempt));
    }
    if (!moved) {
        DeleteFileW(tmp.c_str());
        return make_error("Atomic MoveFileExW failed (" + std::to_string(move_err) + ") for " + path_to_utf8(target));
    }
    add_session_bytes_written(written_total);
    return true;
#else
    int fd = -1;
    for (int attempt = 0; attempt < 16; ++attempt) {
        tmp = make_temp_sibling(target);
        fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0) {
            break;
        }
        if (errno != EEXIST) {
            break;
        }
    }
    if (fd < 0) {
        return make_error(
            "Cannot create unique temporary file '" + path_to_utf8(tmp) + "': " + std::strerror(errno));
    }

    std::size_t written_total = 0;
    while (written_total < data.size()) {
        // Chunk POSIX ::write() to 1 GiB so macOS XNU never fails with EINVAL for buffers > INT_MAX.
        constexpr std::size_t kMaxPosixWriteChunk = 0x40000000ULL;
        const std::size_t to_write = std::min(data.size() - written_total, kMaxPosixWriteChunk);
        const ssize_t n = ::write(fd, data.data() + written_total, to_write);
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
    const int dir_fd = ::open(sync_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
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
    // Validate source exists and is a regular file BEFORE touching or deleting dst!
    if (!std::filesystem::is_regular_file(src, ec) || ec) {
        return make_error("Source file does not exist or is not a regular file: " + path_to_utf8(src));
    }

    const auto parent = dst.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return make_error("Failed creating destination directory: " + ec.message());
        }
    }

    // Never unlink src if dst already refers to the exact same file/inode!
    const bool dst_existed = std::filesystem::exists(dst, ec) && !ec;
    if (dst_existed) {
        std::error_code eq_ec;
        if (std::filesystem::equivalent(src, dst, eq_ec) && !eq_ec) {
            return true;
        }
    }

#if defined(__linux__) && defined(FICLONE)
    {
        // Fast-path when device pair is already known not to support FICLONE (e.g. ext4):
        // skip creating and unlinking an empty dst inode when hardlink is allowed!
        if (allow_hardlink) {
            struct stat s_st{};
            struct stat p_st{};
            const auto p_dir = parent.empty() ? std::filesystem::path(".") : parent;
            if (::stat(src.c_str(), &s_st) == 0 && ::stat(p_dir.c_str(), &p_st) == 0 &&
                is_reflink_known_unsupported(s_st.st_dev, p_st.st_dev)) {
                const auto tmp_link = make_temp_sibling(dst);
                std::filesystem::create_hard_link(src, tmp_link, ec);
                if (!ec) {
                    std::filesystem::rename(tmp_link, dst, ec);
                    if (!ec) {
                        if (used_zero_copy != nullptr) {
                            *used_zero_copy = true;
                        }
                        return true;
                    }
                    std::error_code rm_ec;
                    std::filesystem::remove(tmp_link, rm_ec);
                }
            }
        }
        const int src_fd = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
        if (src_fd >= 0) {
            struct stat src_st{};
            const bool have_src_stat = (::fstat(src_fd, &src_st) == 0);
            const auto tmp_dst = dst_existed ? make_temp_sibling(dst) : dst;
            const int dst_fd = ::open(tmp_dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (dst_fd >= 0) {
                struct stat dst_st{};
                const bool have_dst_stat = (::fstat(dst_fd, &dst_st) == 0);

                // 1. Try true CoW reflink (btrfs/XFS/bcachefs) unless device pair is known unsupported.
                // Note: EINVAL on btrfs can be per-file chattr +C (NODATACOW), so only cache EOPNOTSUPP/ENOSYS/EXDEV.
                const bool skip_ficlone =
                    have_src_stat && have_dst_stat && is_reflink_known_unsupported(src_st.st_dev, dst_st.st_dev);
                if (!skip_ficlone) {
                    const int rc = ::ioctl(dst_fd, FICLONE, src_fd);
                    if (rc == 0) {
                        ::close(dst_fd);
                        ::close(src_fd);
                        if (tmp_dst != dst) {
                            std::filesystem::rename(tmp_dst, dst, ec);
                            if (ec) {
                                std::error_code rm_ec;
                                std::filesystem::remove(tmp_dst, rm_ec);
                                return make_error("Failed finalizing reflink target: " + ec.message());
                            }
                        }
                        if (used_zero_copy != nullptr) {
                            *used_zero_copy = true;
                        }
                        return true;
                    }
                    const int ferr = errno;
                    if (have_src_stat && have_dst_stat &&
                        (ferr == EOPNOTSUPP || ferr == ENOTSUP || ferr == ENOSYS || ferr == EXDEV)) {
                        mark_reflink_unsupported(src_st.st_dev, dst_st.st_dev);
                    }
                }

                // 2. If hardlink is explicitly allowed, clean up temp dst and try atomic hardlink+rename
                if (allow_hardlink) {
                    ::close(dst_fd);
                    ::close(src_fd);
                    std::error_code rm_ec;
                    std::filesystem::remove(tmp_dst, rm_ec);
                    const auto hl_path = dst_existed ? make_temp_sibling(dst) : dst;
                    std::filesystem::create_hard_link(src, hl_path, ec);
                    if (!ec) {
                        if (hl_path != dst) {
                            std::filesystem::rename(hl_path, dst, ec);
                        }
                        if (!ec) {
                            if (used_zero_copy != nullptr) {
                                *used_zero_copy = true;
                            }
                            return true;
                        }
                        std::filesystem::remove(hl_path, rm_ec);
                    }
                    ec.clear();
                } else if (have_src_stat) {
                    // 3. Kernel-space copy_file_range cascade (fast server-side/VFS copy on ext4/NFS/SMB/btrfs+C)
                    std::uint64_t remaining = (src_st.st_size > 0) ? static_cast<std::uint64_t>(src_st.st_size) : 0ULL;
                    std::uint64_t copied = 0;
                    bool cfr_ok = true;
                    while (remaining > 0) {
                        const std::size_t chunk = static_cast<std::size_t>(
                            remaining > 0x40000000ULL ? 0x40000000ULL : remaining);
                        const ssize_t n = ::copy_file_range(src_fd, nullptr, dst_fd, nullptr, chunk, 0);
                        if (n < 0) {
                            if (errno == EINTR) {
                                continue;
                            }
                            cfr_ok = false;
                            break;
                        }
                        if (n == 0) {
                            break;
                        }
                        copied += static_cast<std::uint64_t>(n);
                        remaining -= static_cast<std::uint64_t>(n);
                    }
                    const int close_rc = ::close(dst_fd);
                    ::close(src_fd);
                    if (cfr_ok && close_rc == 0 && remaining == 0) {
                        if (tmp_dst != dst) {
                            std::filesystem::rename(tmp_dst, dst, ec);
                            if (ec) {
                                std::error_code rm_ec;
                                std::filesystem::remove(tmp_dst, rm_ec);
                                return make_error("Failed finalizing copy_file_range target: " + ec.message());
                            }
                        }
                        add_session_bytes_written(copied);
                        return true;
                    }
                    std::error_code rm_ec;
                    std::filesystem::remove(tmp_dst, rm_ec);
                } else {
                    ::close(dst_fd);
                    ::close(src_fd);
                    std::error_code rm_ec;
                    std::filesystem::remove(tmp_dst, rm_ec);
                }
            } else {
                ::close(src_fd);
            }
        }
    }
#elif defined(__APPLE__)
    // Try true APFS zero-write CoW clonefile() into temp sibling then atomic rename if dst exists
    {
        const auto cl_dst = dst_existed ? make_temp_sibling(dst) : dst;
        if (::clonefile(src.c_str(), cl_dst.c_str(), 0) == 0) {
            if (cl_dst == dst || (std::filesystem::rename(cl_dst, dst, ec), !ec)) {
                if (used_zero_copy != nullptr) {
                    *used_zero_copy = true;
                }
                return true;
            }
            std::error_code rm_ec;
            std::filesystem::remove(cl_dst, rm_ec);
            ec.clear();
        }
    }
    if (allow_hardlink) {
        const auto hl_dst = dst_existed ? make_temp_sibling(dst) : dst;
        std::filesystem::create_hard_link(src, hl_dst, ec);
        if (!ec) {
            if (hl_dst == dst || (std::filesystem::rename(hl_dst, dst, ec), !ec)) {
                if (used_zero_copy != nullptr) {
                    *used_zero_copy = true;
                }
                return true;
            }
            std::error_code rm_ec;
            std::filesystem::remove(hl_dst, rm_ec);
        }
        ec.clear();
    }
#else
    if (allow_hardlink) {
        if (dst_existed) {
            const auto hl_dst = make_temp_sibling(dst);
            std::filesystem::create_hard_link(src, hl_dst, ec);
            if (!ec) {
                std::filesystem::rename(hl_dst, dst, ec);
                if (!ec) {
                    if (used_zero_copy != nullptr) {
                        *used_zero_copy = true;
                    }
                    return true;
                }
                std::error_code rm_ec;
                std::filesystem::remove(hl_dst, rm_ec);
            }
            ec.clear();
        } else {
            std::filesystem::create_hard_link(src, dst, ec);
            if (!ec) {
                if (used_zero_copy != nullptr) {
                    *used_zero_copy = true;
                }
                return true;
            }
            ec.clear();
        }
    }
#endif

#ifdef _WIN32
    // Retry CopyFileW on transient ERROR_SHARING_VIOLATION (Windows Defender / indexer)
    DWORD copy_err = 0;
    bool copied_ok = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            copied_ok = true;
            break;
        }
        copy_err = GetLastError();
        if (copy_err != ERROR_SHARING_VIOLATION && copy_err != ERROR_ACCESS_DENIED) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5 << attempt));
    }
    if (!copied_ok) {
        return make_error(
            "Failed copying file '" + path_to_utf8(src) + "' (Win32 error " + std::to_string(copy_err) + ")");
    }
#else
    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return make_error("Failed copying file '" + path_to_utf8(src) + "': " + ec.message());
    }
#endif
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
