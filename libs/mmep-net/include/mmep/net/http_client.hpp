// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace mmep::net {

using ProgressCallback = std::function<void(std::uint64_t downloaded_bytes, std::uint64_t total_bytes)>;

struct HttpOptions {
    std::string user_agent = "MMEP/0.0.1 (Minecraft World Editor & Exporter)";
    long timeout_seconds = 120;
    long connect_timeout_seconds = 15;
    bool force_ipv4 = false;
    const std::atomic<bool>* cancel_flag = nullptr;
};

// Requests immediate cancellation of all in-flight libcurl transfers (e.g. during application shutdown).
void set_global_http_cancel(bool cancelled) noexcept;
[[nodiscard]] bool is_global_http_cancelled() noexcept;

struct HttpResponse {
    long status_code = 0;
    std::string body;
};

[[nodiscard]] io::Result<std::string> http_get_string(
    std::string_view url,
    const HttpOptions& options = {});

// Performs HTTP GET without FAILONERROR so callers can distinguish 200 / 204 / 404 / 429 / 5xx.
[[nodiscard]] io::Result<HttpResponse> http_get_response(
    std::string_view url,
    const HttpOptions& options = {},
    std::size_t max_bytes = 16ULL * 1024ULL * 1024ULL);

// Downloads a file atomically via <target>.mmep.tmp -> rename.
[[nodiscard]] io::Result<std::uint64_t> http_download_file(
    std::string_view url,
    const std::filesystem::path& target_path,
    const ProgressCallback& on_progress = {},
    const HttpOptions& options = {});

} // namespace mmep::net
