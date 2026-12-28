// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::net {

using ProgressCallback = std::function<void(std::uint64_t downloaded_bytes, std::uint64_t total_bytes)>;
using TempFileVerifyCallback = std::function<bool(const std::filesystem::path& tmp_path)>;

struct HttpOptions {
    std::string user_agent = "MMEP/0.0.1 (Minecraft World Editor & Exporter)";
    long timeout_seconds = 120;
    long connect_timeout_seconds = 15;
    bool force_ipv4 = false;
    std::size_t max_response_bytes = 32ULL * 1024ULL * 1024ULL;
    std::uint64_t max_download_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    const std::atomic<bool>* cancel_flag = nullptr;
    // Optional allowlist of lowercase hostnames enforced on initial URL AND every redirect hop.
    std::vector<std::string> allowed_hosts;
    // Optional integrity check executed on the temporary file BEFORE atomic rename over target_path.
    TempFileVerifyCallback verify_before_commit;
};

// Strict HTTPS URL validator: rejects non-HTTPS schemes, userinfo (@), control/whitespace chars,
// raw IP literals, localhost, link-local and private/internal hostnames.
[[nodiscard]] bool is_safe_https_url(std::string_view url) noexcept;

// Checks that `url` passes is_safe_https_url() and its lowercase host matches an entry in `allowed_hosts`.
[[nodiscard]] bool is_url_host_allowed(
    std::string_view url,
    std::span<const std::string_view> allowed_hosts) noexcept;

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

// Downloads a file atomically via unique temp file -> optional verify_before_commit -> rename.
[[nodiscard]] io::Result<std::uint64_t> http_download_file(
    std::string_view url,
    const std::filesystem::path& target_path,
    const ProgressCallback& on_progress = {},
    const HttpOptions& options = {});

} // namespace mmep::net
