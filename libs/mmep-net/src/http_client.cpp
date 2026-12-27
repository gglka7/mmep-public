// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/http_client.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <curl/curl.h>

#include <atomic>
#include <fstream>
#include <memory>

namespace mmep::net {
namespace {

std::atomic<bool> g_http_shutdown_cancel{false};

struct CurlGlobalInit {
    CurlGlobalInit() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobalInit() { curl_global_cleanup(); }
};

void ensure_curl_initialized() {
    static CurlGlobalInit guard;
    (void)guard;
}

struct CurlDeleter {
    void operator()(CURL* h) const noexcept {
        if (h != nullptr) {
            curl_easy_cleanup(h);
        }
    }
};

using CurlPtr = std::unique_ptr<CURL, CurlDeleter>;

std::size_t write_to_string_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, total);
    return total;
}

struct FileWriteState {
    std::ofstream* stream = nullptr;
    std::uint64_t bytes_written = 0;
};

std::size_t write_to_file_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* st = static_cast<FileWriteState*>(userdata);
    st->stream->write(ptr, static_cast<std::streamsize>(total));
    if (!(*st->stream)) {
        return 0;
    }
    st->bytes_written += total;
    return total;
}

struct XferContext {
    const ProgressCallback* progress = nullptr;
    const std::atomic<bool>* cancel_flag = nullptr;
};

int xfer_progress_cb(
    void* clientp,
    curl_off_t dltotal,
    curl_off_t dlnow,
    curl_off_t ultotal,
    curl_off_t ulnow) {
    (void)ultotal;
    (void)ulnow;
    const auto* ctx = static_cast<const XferContext*>(clientp);
    if (g_http_shutdown_cancel.load(std::memory_order_relaxed)) {
        return 1;
    }
    if (ctx != nullptr) {
        if (ctx->cancel_flag != nullptr && ctx->cancel_flag->load(std::memory_order_relaxed)) {
            return 1;
        }
        if (ctx->progress != nullptr && *(ctx->progress)) {
            const auto now_u = (dlnow > 0) ? static_cast<std::uint64_t>(dlnow) : 0ULL;
            const auto tot_u = (dltotal > 0) ? static_cast<std::uint64_t>(dltotal) : 0ULL;
            (*(ctx->progress))(now_u, tot_u);
        }
    }
    return 0;
}

void apply_common_options(CURL* curl, std::string_view url, const HttpOptions& options) {
    const std::string url_str(url);
    curl_easy_setopt(curl, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, options.user_agent.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, options.connect_timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, options.timeout_seconds);
    if (options.force_ipv4) {
        curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    }
}

} // namespace

void set_global_http_cancel(bool cancelled) noexcept {
    g_http_shutdown_cancel.store(cancelled, std::memory_order_relaxed);
}

bool is_global_http_cancelled() noexcept {
    return g_http_shutdown_cancel.load(std::memory_order_relaxed);
}

struct BoundedStringWriteState {
    std::string* out = nullptr;
    std::size_t max_bytes = 16ULL * 1024ULL * 1024ULL;
    bool overflowed = false;
};

std::size_t write_to_bounded_string_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* st = static_cast<BoundedStringWriteState*>(userdata);
    if (st->out->size() + total > st->max_bytes) {
        st->overflowed = true;
        return 0;
    }
    st->out->append(ptr, total);
    return total;
}

io::Result<std::string> http_get_string(std::string_view url, const HttpOptions& options) {
    if (g_http_shutdown_cancel.load(std::memory_order_relaxed) ||
        (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed))) {
        return io::make_error("HTTP request cancelled");
    }
    ensure_curl_initialized();
    CurlPtr curl(curl_easy_init());
    if (!curl) {
        return io::make_error("curl_easy_init failed");
    }

    std::string response;
    XferContext xfer{nullptr, options.cancel_flag};
    apply_common_options(curl.get(), url, options);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_to_string_cb);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &xfer);

    const CURLcode rc = curl_easy_perform(curl.get());
    if (rc != CURLE_OK) {
        return io::make_error(
            "HTTP GET failed (" + std::string(url) + "): " + curl_easy_strerror(rc));
    }
    return response;
}

io::Result<HttpResponse> http_get_response(
    std::string_view url,
    const HttpOptions& options,
    std::size_t max_bytes) {
    if (g_http_shutdown_cancel.load(std::memory_order_relaxed) ||
        (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed))) {
        return io::make_error("HTTP request cancelled");
    }
    ensure_curl_initialized();
    CurlPtr curl(curl_easy_init());
    if (!curl) {
        return io::make_error("curl_easy_init failed");
    }

    HttpResponse resp{};
    BoundedStringWriteState wst{&resp.body, max_bytes, false};
    XferContext xfer{nullptr, options.cancel_flag};
    apply_common_options(curl.get(), url, options);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_to_bounded_string_cb);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &wst);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &xfer);

    const CURLcode rc = curl_easy_perform(curl.get());
    if (wst.overflowed) {
        return io::make_error("HTTP response exceeded maximum allowed size (" + std::string(url) + ")");
    }
    if (rc != CURLE_OK) {
        return io::make_error(
            "HTTP GET failed (" + std::string(url) + "): " + curl_easy_strerror(rc));
    }
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &resp.status_code);
    return resp;
}

io::Result<std::uint64_t> http_download_file(
    std::string_view url,
    const std::filesystem::path& target_path,
    const ProgressCallback& on_progress,
    const HttpOptions& options) {
    if (g_http_shutdown_cancel.load(std::memory_order_relaxed) ||
        (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed))) {
        return io::make_error("HTTP download cancelled");
    }
    ensure_curl_initialized();
    CurlPtr curl(curl_easy_init());
    if (!curl) {
        return io::make_error("curl_easy_init failed");
    }

    std::error_code ec;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
        if (ec) {
            return io::make_error("Failed creating download directory: " + ec.message());
        }
    }

    auto tmp_path = target_path;
    tmp_path += ".mmep.tmp";

    FileWriteState st;
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return io::make_error("Cannot open temporary file for download: " + io::path_to_utf8(tmp_path));
        }
        st.stream = &out;

        XferContext xfer{on_progress ? &on_progress : nullptr, options.cancel_flag};
        apply_common_options(curl.get(), url, options);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_to_file_cb);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &st);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &xfer);

        const CURLcode rc = curl_easy_perform(curl.get());
        out.flush();
        if (rc != CURLE_OK || !out) {
            out.close();
            std::filesystem::remove(tmp_path, ec);
            return io::make_error(
                "HTTP download failed (" + std::string(url) + "): " + curl_easy_strerror(rc));
        }
    }

    std::filesystem::rename(tmp_path, target_path, ec);
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return io::make_error("Failed finalizing downloaded file: " + ec.message());
    }
    io::add_session_bytes_written(st.bytes_written);
    return st.bytes_written;
}

} // namespace mmep::net
