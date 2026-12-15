// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include <filesystem>
#include <memory>

namespace mmep::world {

class SessionLock {
public:
    SessionLock();
    ~SessionLock();
    SessionLock(SessionLock&&) noexcept;
    SessionLock& operator=(SessionLock&&) noexcept;
    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;

    [[nodiscard]] static io::Result<SessionLock> acquire(const std::filesystem::path& world_dir);
    [[nodiscard]] static bool is_locked(const std::filesystem::path& world_dir);

    void release() noexcept;
    [[nodiscard]] bool holds_lock() const noexcept;
    // Verifies the lock descriptor is still active and session.lock on disk still matches our token
    // (detects external takeover by a running Minecraft client or another tool before overwriting .mca).
    [[nodiscard]] io::Result<bool> verify_still_owned() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mmep::world
