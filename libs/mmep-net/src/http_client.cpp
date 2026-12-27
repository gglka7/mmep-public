// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/http_client.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <curl/curl.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <limits>
#include <memory>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace mmep::net {
namespace {

std::atomic<bool> g_http_shutdown_cancel{false};
std::atomic<std::uint64_t> g_tmp_seq{1};

constexpr int kMaxSafeRedirects = 8;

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

bool extract_https_host_lower(std::string_view url, std::string& host_out) noexcept {
    host_out.clear();
    if (!url.starts_with("https://") || url.size() <= 8) {
        return false;
    }
    for (unsigned char c : url) {
        if (c <= 0x20U || c == 0x7FU || c == '\\') {
            return false;
        }
    }

    const std::string_view rest = url.substr(8);
    const std::size_t auth_end = rest.find_first_of("/?#");
    const std::string_view authority = (auth_end == std::string_view::npos) ? rest : rest.substr(0, auth_end);
    if (authority.empty()) {
        return false;
    }
    // Reject credentials / userinfo (prevents https://trusted@127.0.0.1 SSRF tricks)
    if (authority.find('@') != std::string_view::npos) {
        return false;
    }
    // Reject raw IPv6 literals ([::1], [fe80::...], [::ffff:127.0.0.1], etc.)
    if (authority.front() == '[' || authority.find('[') != std::string_view::npos ||
        authority.find(']') != std::string_view::npos) {
        return false;
    }

    std::string_view host = authority;
    if (const std::size_t colon = authority.rfind(':'); colon != std::string_view::npos) {
        // Reject multiple colons (unbracketed IPv6)
        if (authority.find(':') != colon) {
            return false;
        }
        const std::string_view port = authority.substr(colon + 1);
        if (port.empty() || port.size() > 5) {
            return false;
        }
        unsigned long port_val = 0;
        for (unsigned char ch : port) {
            if (ch < '0' || ch > '9') {
                return false;
            }
            port_val = port_val * 10UL + static_cast<unsigned long>(ch - '0');
        }
        if (port_val == 0 || port_val > 65535UL) {
            return false;
        }
        host = authority.substr(0, colon);
    }

    if (host.empty() || host.size() > 253) {
        return false;
    }

    try {
        host_out.reserve(host.size());
        for (unsigned char c : host) {
            const bool ok =
                (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '.';
            if (!ok) {
                return false;
            }
            host_out.push_back(static_cast<char>(std::tolower(c)));
        }
    } catch (...) {
        return false;
    }

    while (!host_out.empty() && host_out.back() == '.') {
        host_out.pop_back();
    }
    if (host_out.empty() || host_out.front() == '.' || host_out.find("..") != std::string::npos) {
        return false;
    }

    // Reject single-label hosts (localhost, intranet, decimal/hex IP encodings like 2130706433 or 0x7f000001)
    const std::size_t last_dot = host_out.rfind('.');
    if (last_dot == std::string::npos) {
        return false;
    }

    // Reject reserved local/internal TLDs
    const std::string_view tld = std::string_view(host_out).substr(last_dot + 1);
    if (tld.size() < 2 || tld == "localhost" || tld == "local" || tld == "internal" ||
        tld == "localdomain" || tld == "home" || tld == "lan" || tld == "arpa") {
        return false;
    }

    // Reject dotted numeric IPv4 literals (decimal/octal/hex TLD) — all DNS TLDs contain at least one letter
    bool tld_has_alpha = false;
    for (char ch : tld) {
        if (ch >= 'a' && ch <= 'z') {
            tld_has_alpha = true;
            break;
        }
    }
    if (!tld_has_alpha) {
        return false;
    }

    // Reject hex-encoded dotted IPv4 like 0x7f.0.0.1
    bool all_labels_hex_or_num = true;
    std::size_t pos = 0;
    while (pos < host_out.size()) {
        std::size_t dot = host_out.find('.', pos);
        if (dot == std::string::npos) dot = host_out.size();
        const std::string_view lbl = std::string_view(host_out).substr(pos, dot - pos);
        if (lbl.empty() || lbl.front() == '-' || lbl.back() == '-') {
            return false;
        }
        bool is_num_lbl = true;
        if (lbl.starts_with("0x") && lbl.size() > 2) {
            for (char c : lbl.substr(2)) {
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                    is_num_lbl = false;
                    break;
                }
            }
        } else {
            for (char c : lbl) {
                if (c < '0' || c > '9') {
                    is_num_lbl = false;
                    break;
                }
            }
        }
        if (!is_num_lbl) {
            all_labels_hex_or_num = false;
        }
        pos = (dot < host_out.size()) ? (dot + 1) : dot;
    }
    if (all_labels_hex_or_num) {
        return false;
    }

    return true;
}

struct BoundedStringWriteState {
    std::string* out = nullptr;
    std::size_t max_bytes = 16ULL * 1024ULL * 1024ULL;
    bool overflowed = false;
    bool failed = false;
};

std::size_t write_to_bounded_string_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) noexcept {
    auto* st = static_cast<BoundedStringWriteState*>(userdata);
    if (st == nullptr || st->out == nullptr) {
        return 0;
    }
    try {
        if (size > 0 && nmemb > std::numeric_limits<std::size_t>::max() / size) {
            st->overflowed = true;
            return 0;
        }
        const std::size_t total = size * nmemb;
        if (total > st->max_bytes || st->out->size() > st->max_bytes - total) {
            st->overflowed = true;
            return 0;
        }
        st->out->append(ptr, total);
        return total;
    } catch (...) {
        st->failed = true;
        return 0;
    }
}

struct FileWriteState {
    std::ofstream* stream = nullptr;
    std::uint64_t bytes_written = 0;
    std::uint64_t max_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    bool overflowed = false;
    bool failed = false;
};

std::size_t write_to_file_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) noexcept {
    auto* st = static_cast<FileWriteState*>(userdata);
    if (st == nullptr || st->stream == nullptr) {
        return 0;
    }
    try {
        if (size > 0 && nmemb > std::numeric_limits<std::size_t>::max() / size) {
            st->overflowed = true;
            return 0;
        }
        const std::size_t total = size * nmemb;
        if (total > st->max_bytes || st->bytes_written > st->max_bytes - total) {
            st->overflowed = true;
            return 0;
        }
        st->stream->write(ptr, static_cast<std::streamsize>(total));
        if (!(*st->stream)) {
            st->failed = true;
            return 0;
        }
        st->bytes_written += total;
        return total;
    } catch (...) {
        st->failed = true;
        return 0;
    }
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
    curl_off_t ulnow) noexcept {
    (void)ultotal;
    (void)ulnow;
    try {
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
    } catch (...) {
        return 1;
    }
}

bool is_redirect_status(long code) noexcept {
    return code == 301L || code == 302L || code == 303L || code == 307L || code == 308L;
}

void apply_common_options(CURL* curl, const std::string& url_str, const HttpOptions& options) {
    curl_easy_setopt(curl, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, options.user_agent.c_str());
    // Follow redirects manually so EVERY redirect target is validated against is_safe_https_url().
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 0L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, options.connect_timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, options.timeout_seconds);
    if (options.force_ipv4) {
        curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    }
}

std::filesystem::path make_unique_tmp_path(const std::filesystem::path& target_path) {
    const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    std::filesystem::path tmp = target_path;
    tmp += "." + std::to_string(pid) + "." + std::to_string(seq) + ".mmep.tmp";
    return tmp;
}

} // namespace

bool is_safe_https_url(std::string_view url) noexcept {
    std::string host;
    return extract_https_host_lower(url, host);
}

bool is_url_host_allowed(
    std::string_view url,
    std::span<const std::string_view> allowed_hosts) noexcept {
    std::string host;
    if (!extract_https_host_lower(url, host)) {
        return false;
    }
    for (std::string_view allowed : allowed_hosts) {
        if (host == allowed) {
            return true;
        }
    }
    return false;
}

void set_global_http_cancel(bool cancelled) noexcept {
    g_http_shutdown_cancel.store(cancelled, std::memory_order_relaxed);
}

bool is_global_http_cancelled() noexcept {
    return g_http_shutdown_cancel.load(std::memory_order_relaxed);
}

io::Result<HttpResponse> http_get_response(
    std::string_view url,
    const HttpOptions& options,
    std::size_t max_bytes) {
    if (g_http_shutdown_cancel.load(std::memory_order_relaxed) ||
        (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed))) {
        return io::make_error("HTTP request cancelled");
    }
    if (!is_safe_https_url(url)) {
        return io::make_error("Rejected unsafe or non-HTTPS URL: " + std::string(url));
    }
    ensure_curl_initialized();

    std::string current_url(url);
    for (int hop = 0; hop <= kMaxSafeRedirects; ++hop) {
        CurlPtr curl(curl_easy_init());
        if (!curl) {
            return io::make_error("curl_easy_init failed");
        }

        HttpResponse resp{};
        BoundedStringWriteState wst{&resp.body, max_bytes, false, false};
        XferContext xfer{nullptr, options.cancel_flag};
        apply_common_options(curl.get(), current_url, options);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_to_bounded_string_cb);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &wst);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &xfer);

        const CURLcode rc = curl_easy_perform(curl.get());
        if (wst.overflowed) {
            return io::make_error("HTTP response exceeded maximum allowed size (" + current_url + ")");
        }
        if (wst.failed) {
            return io::make_error("HTTP response buffer allocation failed (" + current_url + ")");
        }
        if (rc != CURLE_OK) {
            return io::make_error(
                "HTTP GET failed (" + current_url + "): " + curl_easy_strerror(rc));
        }

        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &resp.status_code);
        if (is_redirect_status(resp.status_code)) {
            char* redir_url = nullptr;
            curl_easy_getinfo(curl.get(), CURLINFO_REDIRECT_URL, &redir_url);
            if (redir_url == nullptr || redir_url[0] == '\0') {
                return resp;
            }
            if (hop == kMaxSafeRedirects) {
                return io::make_error("HTTP redirect limit exceeded (" + std::string(url) + ")");
            }
            const std::string next_url(redir_url);
            if (!is_safe_https_url(next_url)) {
                return io::make_error("Rejected unsafe HTTP redirect target: " + next_url);
            }
            current_url = next_url;
            continue;
        }
        return resp;
    }
    return io::make_error("HTTP redirect limit exceeded (" + std::string(url) + ")");
}

io::Result<std::string> http_get_string(std::string_view url, const HttpOptions& options) {
    auto resp = http_get_response(url, options, options.max_response_bytes);
    if (!resp) {
        return resp.error();
    }
    if (resp.value().status_code < 200L || resp.value().status_code >= 300L) {
        return io::make_error(
            "HTTP GET failed (" + std::string(url) + "): HTTP status " +
            std::to_string(resp.value().status_code));
    }
    return std::move(resp.value().body);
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
    if (!is_safe_https_url(url)) {
        return io::make_error("Rejected unsafe or non-HTTPS download URL: " + std::string(url));
    }
    ensure_curl_initialized();

    std::error_code ec;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
        if (ec) {
            return io::make_error("Failed creating download directory: " + ec.message());
        }
    }

    const std::filesystem::path tmp_path = make_unique_tmp_path(target_path);
    std::string current_url(url);
    FileWriteState st;
    st.max_bytes = options.max_download_bytes;

    for (int hop = 0; hop <= kMaxSafeRedirects; ++hop) {
        CurlPtr curl(curl_easy_init());
        if (!curl) {
            std::filesystem::remove(tmp_path, ec);
            return io::make_error("curl_easy_init failed");
        }

        long status_code = 0;
        std::string next_redirect;
        st.bytes_written = 0;
        st.overflowed = false;
        st.failed = false;

        {
            std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                return io::make_error("Cannot open temporary file for download: " + io::path_to_utf8(tmp_path));
            }
            st.stream = &out;

            XferContext xfer{on_progress ? &on_progress : nullptr, options.cancel_flag};
            apply_common_options(curl.get(), current_url, options);
            if (options.max_download_bytes > 0 &&
                options.max_download_bytes <= static_cast<std::uint64_t>(std::numeric_limits<curl_off_t>::max())) {
                curl_easy_setopt(
                    curl.get(),
                    CURLOPT_MAXFILESIZE_LARGE,
                    static_cast<curl_off_t>(options.max_download_bytes));
            }
            curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_to_file_cb);
            curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &st);
            curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
            curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &xfer);

            const CURLcode rc = curl_easy_perform(curl.get());
            out.flush();
            if (st.overflowed) {
                out.close();
                std::filesystem::remove(tmp_path, ec);
                return io::make_error("Downloaded file exceeded maximum allowed size (" + current_url + ")");
            }
            if (rc != CURLE_OK || st.failed || !out) {
                out.close();
                std::filesystem::remove(tmp_path, ec);
                return io::make_error(
                    "HTTP download failed (" + current_url + "): " + curl_easy_strerror(rc));
            }
            curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status_code);
            if (is_redirect_status(status_code)) {
                char* redir_url = nullptr;
                curl_easy_getinfo(curl.get(), CURLINFO_REDIRECT_URL, &redir_url);
                if (redir_url != nullptr && redir_url[0] != '\0') {
                    next_redirect = redir_url;
                }
            }
        }

        if (is_redirect_status(status_code) && !next_redirect.empty()) {
            if (hop == kMaxSafeRedirects) {
                std::filesystem::remove(tmp_path, ec);
                return io::make_error("HTTP redirect limit exceeded (" + std::string(url) + ")");
            }
            if (!is_safe_https_url(next_redirect)) {
                std::filesystem::remove(tmp_path, ec);
                return io::make_error("Rejected unsafe HTTP redirect target: " + next_redirect);
            }
            current_url = std::move(next_redirect);
            continue;
        }

        if (status_code < 200L || status_code >= 300L) {
            std::filesystem::remove(tmp_path, ec);
            return io::make_error(
                "HTTP download failed (" + current_url + "): HTTP status " + std::to_string(status_code));
        }
        break;
    }

    // Verify integrity on temporary file BEFORE replacing target_path (prevents cache poisoning)
    if (options.verify_before_commit) {
        if (!options.verify_before_commit(tmp_path)) {
            std::filesystem::remove(tmp_path, ec);
            return io::make_error("Integrity verification failed before commit for: " + io::path_to_utf8(target_path));
        }
    }

    // Retry briefly on Windows in case AV/indexer holds a transient lock on target_path
    for (int attempt = 0; attempt < 4; ++attempt) {
        ec.clear();
        std::filesystem::rename(tmp_path, target_path, ec);
        if (!ec) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25 * (attempt + 1)));
    }
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return io::make_error("Failed finalizing downloaded file: " + ec.message());
    }
    io::add_session_bytes_written(st.bytes_written);
    return st.bytes_written;
}

} // namespace mmep::net
