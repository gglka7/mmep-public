// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/session_lock.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace mmep::world {
namespace {

void encode_be64_now_ms(std::uint8_t out[8]) noexcept {
    const auto ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    for (int i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>((ms >> (56U - static_cast<unsigned>(i * 8))) & 0xFFU);
}

} // namespace

struct SessionLock::Impl {
    std::filesystem::path lock_path;
    std::array<std::uint8_t, 8> token{};
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif
    void close_lock() noexcept {
#ifdef _WIN32
        if (handle != INVALID_HANDLE_VALUE) { CloseHandle(handle); handle = INVALID_HANDLE_VALUE; }
#else
        if (fd >= 0) { ::flock(fd, LOCK_UN); ::close(fd); fd = -1; }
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
    std::array<std::uint8_t, 8> disk_token{};
#ifdef _WIN32
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(impl_->handle, zero, nullptr, FILE_BEGIN)) {
        return io::make_error("Failed seeking session.lock during ownership verification");
    }
    DWORD read_bytes = 0;
    if (!ReadFile(impl_->handle, disk_token.data(), 8, &read_bytes, nullptr) || read_bytes != 8) {
        return io::make_error("session.lock was truncated or modified externally");
    }
#else
    // Read from the path on disk (catches unlink+recreate takeover by another process!)
    std::ifstream in(impl_->lock_path, std::ios::binary);
    if (!in) {
        return io::make_error("session.lock disappeared from world directory (external takeover or unmount)");
    }
    in.read(reinterpret_cast<char*>(disk_token.data()), 8);
    if (in.gcount() != 8) {
        return io::make_error("session.lock was truncated or modified externally");
    }
#endif
    if (disk_token != impl_->token) {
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
    HANDLE h = CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return io::make_error("World locked (session.lock): " + lock_path.string());
    encode_be64_now_ms(lock.impl_->token.data());
    DWORD w = 0; SetFilePointer(h, 0, nullptr, FILE_BEGIN); WriteFile(h, lock.impl_->token.data(), 8, &w, nullptr);
    SetEndOfFile(h); FlushFileBuffers(h);
    lock.impl_->handle = h;
    return lock;
#else
    const int fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) return io::make_error("Cannot open session.lock: " + std::string(std::strerror(errno)));
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return io::make_error("World locked (flock)"); }
    struct flock fl{}; fl.l_type = F_WRLCK; fl.l_whence = SEEK_SET;
    if (::fcntl(fd, F_SETLK, &fl) != 0) { ::flock(fd, LOCK_UN); ::close(fd); return io::make_error("World locked (fcntl)"); }
    encode_be64_now_ms(lock.impl_->token.data());
    if (::ftruncate(fd, 0) == 0) {
        const auto w = ::pwrite(fd, lock.impl_->token.data(), lock.impl_->token.size(), 0);
        (void)w;
        ::fsync(fd);
    }
    lock.impl_->fd = fd;
    return lock;
#endif
}

bool SessionLock::is_locked(const std::filesystem::path& world_dir) {
    const auto lock_path = world_dir / "session.lock";
    std::error_code ec;
    if (!std::filesystem::exists(lock_path, ec) || ec) return false;
#ifdef _WIN32
    HANDLE h = CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    CloseHandle(h);
    return false;
#else
    const int fd = ::open(lock_path.c_str(), O_RDWR);
    if (fd < 0) return true;
    bool locked = false;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        locked = true;
    } else {
        struct flock fl{}; fl.l_type = F_WRLCK; fl.l_whence = SEEK_SET;
        if (::fcntl(fd, F_GETLK, &fl) == 0 && fl.l_type != F_UNLCK) locked = true;
        ::flock(fd, LOCK_UN);
    }
    ::close(fd);
    return locked;
#endif
}

} // namespace mmep::world
