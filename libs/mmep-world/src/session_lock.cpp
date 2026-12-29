// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "mmep/world/session_lock.hpp"
#include "mmep/io/path_utf8.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mmep::world {
namespace {

// Minecraft Java Edition (1.16 - 26.4+) writes UTF-8 snowman U+2603 ("☃") to session.lock.
inline constexpr std::array<std::uint8_t, 3> kSnowmanToken = {0xE2, 0x98, 0x83};

#ifndef _WIN32
// Process-local registry of currently held POSIX session.lock inodes.
// Closing ANY fd to a file drops all process-wide F_SETLK locks on that inode, so
// SessionLock::is_locked() MUST check this registry via stat() before ever calling open().
std::mutex& posix_active_locks_mutex() {
    static std::mutex mtx;
    return mtx;
}

std::map<std::pair<dev_t, ino_t>, std::size_t>& posix_active_locks() {
    static std::map<std::pair<dev_t, ino_t>, std::size_t> locks;
    return locks;
}

void unregister_posix_active_lock(dev_t dev, ino_t ino) noexcept {
    try {
        std::lock_guard lock(posix_active_locks_mutex());
        auto& locks = posix_active_locks();
        if (auto it = locks.find({dev, ino}); it != locks.end()) {
            if (it->second <= 1) {
                locks.erase(it);
            } else {
                --it->second;
            }
        }
    } catch (...) {
    }
}

int try_acquire_record_lock(int fd, bool& used_ofd) noexcept {
    struct flock fl{};
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    fl.l_pid = 0;
#ifdef F_OFD_SETLK
    if (::fcntl(fd, F_OFD_SETLK, &fl) == 0) {
        used_ofd = true;
        return 0;
    }
    if (errno != EINVAL) {
        return -1;
    }
#endif
    used_ofd = false;
    fl.l_pid = 0;
    return ::fcntl(fd, F_SETLK, &fl);
}

bool is_record_locked_by_any(int fd) noexcept {
    struct flock fl{};
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    fl.l_pid = 0;
#ifdef F_OFD_GETLK
    if (::fcntl(fd, F_OFD_GETLK, &fl) == 0) {
        return fl.l_type != F_UNLCK;
    }
    if (errno != EINVAL) {
        return true;
    }
#endif
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    fl.l_pid = 0;
    if (::fcntl(fd, F_GETLK, &fl) == 0) {
        return fl.l_type != F_UNLCK;
    }
    return true;
}
#endif

} // namespace

struct SessionLock::Impl {
    std::filesystem::path lock_path;
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
    bool used_ofd = false;
    dev_t dev = 0;
    ino_t ino = 0;
#endif
    void close_lock() noexcept {
#ifdef _WIN32
        if (handle != INVALID_HANDLE_VALUE) {
            OVERLAPPED ov{};
            UnlockFileEx(handle, 0, MAXDWORD, MAXDWORD, &ov);
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
#else
        if (fd >= 0) {
            unregister_posix_active_lock(dev, ino);
            struct flock fl{};
            fl.l_type = F_UNLCK;
            fl.l_whence = SEEK_SET;
            fl.l_start = 0;
            fl.l_len = 0;
            fl.l_pid = 0;
#ifdef F_OFD_SETLK
            if (used_ofd) {
                (void)::fcntl(fd, F_OFD_SETLK, &fl);
            } else {
                (void)::fcntl(fd, F_SETLK, &fl);
            }
#else
            (void)::fcntl(fd, F_SETLK, &fl);
#endif
#ifndef __APPLE__
            (void)::flock(fd, LOCK_UN);
#endif
            (void)::close(fd);
            fd = -1;
            used_ofd = false;
            dev = 0;
            ino = 0;
        }
#endif
    }
    ~Impl() { close_lock(); }
};

SessionLock::SessionLock() : impl_(std::make_unique<Impl>()) {}
SessionLock::~SessionLock() = default;
SessionLock::SessionLock(SessionLock&&) noexcept = default;
SessionLock& SessionLock::operator=(SessionLock&&) noexcept = default;
void SessionLock::release() noexcept { if (impl_) impl_->close_lock(); }
bool SessionLock::holds_lock() const noexcept {
    if (!impl_) return false;
#ifdef _WIN32
    return impl_->handle != INVALID_HANDLE_VALUE;
#else
    return impl_->fd >= 0;
#endif
}

io::Result<bool> SessionLock::verify_still_owned() const {
    if (!holds_lock() || impl_->lock_path.empty()) {
        return io::make_error("Session lock is no longer held");
    }
    std::array<std::uint8_t, 3> disk_token{};
#ifdef _WIN32
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(impl_->handle, &file_size) || file_size.QuadPart != 3) {
        return io::make_error("session.lock was truncated or modified externally");
    }
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(impl_->handle, zero, nullptr, FILE_BEGIN)) {
        return io::make_error("Failed seeking session.lock during ownership verification");
    }
    DWORD read_bytes = 0;
    if (!ReadFile(impl_->handle, disk_token.data(), 3, &read_bytes, nullptr) || read_bytes != 3) {
        return io::make_error("session.lock was truncated or modified externally");
    }
#else
    // IMPORTANT: Never open/close a second fd to session.lock on POSIX (closing any fd to the same
    // inode drops process-wide F_SETLK locks). Use fstat(fd) vs stat(path) to detect unlink+recreate
    // takeover, and pread(fd) to detect in-place overwrites without opening any extra descriptor.
    struct stat fd_st{};
    if (::fstat(impl_->fd, &fd_st) != 0) {
        return io::make_error("session.lock descriptor became invalid");
    }
    struct stat path_st{};
    if (::stat(impl_->lock_path.c_str(), &path_st) != 0) {
        return io::make_error("session.lock disappeared from world directory (external takeover or unmount)");
    }
    if (fd_st.st_dev != path_st.st_dev || fd_st.st_ino != path_st.st_ino ||
        fd_st.st_dev != impl_->dev || fd_st.st_ino != impl_->ino) {
        return io::make_error(
            "session.lock was replaced by another process (e.g. running Minecraft) — aborting save to prevent world corruption");
    }
    if (fd_st.st_size != static_cast<off_t>(kSnowmanToken.size())) {
        return io::make_error("session.lock was truncated or modified externally");
    }
    const ssize_t nread = ::pread(impl_->fd, disk_token.data(), disk_token.size(), 0);
    if (nread != static_cast<ssize_t>(kSnowmanToken.size())) {
        return io::make_error("session.lock could not be verified");
    }
#endif
    if (disk_token != kSnowmanToken) {
        return io::make_error(
            "session.lock was overwritten by another process (e.g. running Minecraft) — aborting save to prevent world corruption");
    }
    return true;
}

io::Result<SessionLock> SessionLock::acquire(const std::filesystem::path& world_dir) {
    const auto lock_path = world_dir / "session.lock";
    SessionLock lock;
    lock.impl_->lock_path = lock_path;
#ifdef _WIN32
    // Match OpenJDK DirectoryLock (FILE_SHARE_READ | FILE_SHARE_WRITE + LockFileEx mandatory lock)
    // so Minecraft cleanly detects the locked world instead of hitting an unexpected sharing error,
    // and MMEP never overwrites session.lock before acquiring the exclusive lock.
    HANDLE h = CreateFileW(
        lock_path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return io::make_error("World locked (session.lock): " + io::path_to_utf8(lock_path));
    }
    OVERLAPPED ov{};
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &ov)) {
        CloseHandle(h);
        return io::make_error("World locked (session.lock held by another process): " + io::path_to_utf8(lock_path));
    }
    LARGE_INTEGER zero{};
    SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
    DWORD written = 0;
    if (!WriteFile(h, kSnowmanToken.data(), static_cast<DWORD>(kSnowmanToken.size()), &written, nullptr) ||
        written != kSnowmanToken.size() || !SetEndOfFile(h) || !FlushFileBuffers(h)) {
        UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
        CloseHandle(h);
        return io::make_error("Failed writing session.lock token");
    }
    lock.impl_->handle = h;
    return lock;
#else
    // Serialize acquire() / is_locked() against the process-local active inode registry so
    // macOS / POSIX F_SETLK fallback NEVER calls open()+close() on an inode already locked by
    // this process (POSIX close() drops ALL process-wide F_SETLK locks on that inode!).
    std::lock_guard reg_lock(posix_active_locks_mutex());
    struct stat pre_st{};
    if (::stat(lock_path.c_str(), &pre_st) == 0) {
        const auto& active = posix_active_locks();
        if (auto it = active.find({pre_st.st_dev, pre_st.st_ino});
            it != active.end() && it->second > 0) {
            return io::make_error("World locked (session.lock already held by this process)");
        }
    }
    const int fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        return io::make_error("Cannot open session.lock: " + std::string(std::strerror(errno)));
    }
    // Acquire POSIX/OFD record lock first — interoperates with OpenJDK FileChannel.tryLock()
    // (F_SETLK64 on Linux, F_SETLK on macOS).
    bool used_ofd = false;
    if (try_acquire_record_lock(fd, used_ofd) != 0) {
        ::close(fd);
        return io::make_error("World locked (session.lock held by another process)");
    }
#ifndef __APPLE__
    // On Linux, fcntl() and flock() use separate lock tables, so taking flock() as well blocks
    // non-Java tools that use flock(). On macOS (Darwin/XNU), fcntl(F_SETLK) and flock() share
    // the same vnode lock table with distinct lock owners, so calling flock() after fcntl(F_SETLK)
    // on the same fd conflicts with ourselves (EAGAIN) — and F_SETLK already interoperates with
    // both fcntl() and flock() on macOS!
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return io::make_error("World locked (flock)");
    }
#endif
    // Write UTF-8 "☃" ONLY after acquiring the exclusive lock so we never disturb a running MC <=1.15.
    if (::ftruncate(fd, 0) != 0 ||
        ::pwrite(fd, kSnowmanToken.data(), kSnowmanToken.size(), 0) !=
            static_cast<ssize_t>(kSnowmanToken.size()) ||
        ::fsync(fd) != 0) {
#ifndef __APPLE__
        ::flock(fd, LOCK_UN);
#endif
        ::close(fd);
        return io::make_error("Failed writing session.lock token");
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
#ifndef __APPLE__
        ::flock(fd, LOCK_UN);
#endif
        ::close(fd);
        return io::make_error("Failed stating session.lock");
    }
    lock.impl_->fd = fd;
    lock.impl_->used_ofd = used_ofd;
    lock.impl_->dev = st.st_dev;
    lock.impl_->ino = st.st_ino;
    ++posix_active_locks()[{st.st_dev, st.st_ino}];
    return lock;
#endif
}

bool SessionLock::is_locked(const std::filesystem::path& world_dir) {
    const auto lock_path = world_dir / "session.lock";
    std::error_code ec;
    if (!std::filesystem::exists(lock_path, ec) || ec) return false;
#ifdef _WIN32
    // Strictly read-only inspection: never open GENERIC_WRITE or acquire an exclusive lock!
    HANDLE h = CreateFileW(
        lock_path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION;
    }
    OVERLAPPED ov{};
    // Non-blocking shared lock fails immediately if another process holds an exclusive lock.
    const BOOL ok = LockFileEx(h, LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &ov);
    if (ok) {
        UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
    }
    CloseHandle(h);
    return !ok;
#else
    std::lock_guard reg_lock(posix_active_locks_mutex());
    struct stat st{};
    if (::stat(lock_path.c_str(), &st) == 0) {
        const auto& active = posix_active_locks();
        if (auto it = active.find({st.st_dev, st.st_ino});
            it != active.end() && it->second > 0) {
            return true;
        }
    } else if (errno == ENOENT) {
        return false;
    }
    // Strictly read-only inspection: O_RDONLY works on chmod 0444 / RO filesystems and supports F_GETLK / LOCK_SH.
    const int fd = ::open(lock_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT || errno == EROFS) {
            return false;
        }
        return false;
    }
    bool locked = is_record_locked_by_any(fd);
#ifndef __APPLE__
    if (!locked) {
        if (::flock(fd, LOCK_SH | LOCK_NB) != 0) {
            if (errno == EWOULDBLOCK || errno == EAGAIN) {
                locked = true;
            }
        } else {
            (void)::flock(fd, LOCK_UN);
        }
    }
#endif
    ::close(fd);
    return locked;
#endif
}

} // namespace mmep::world
