// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/http_client.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <curl/curl.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <thread>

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
        if (port_val != 443UL) {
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
    std::FILE* file = nullptr;
    std::uint64_t bytes_written = 0;
    std::uint64_t max_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    bool overflowed = false;
    bool failed = false;
};

std::size_t write_to_file_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) noexcept {
    auto* st = static_cast<FileWriteState*>(userdata);
    if (st == nullptr || st->file == nullptr) {
        return 0;
    }
    if (size > 0 && nmemb > std::numeric_limits<std::size_t>::max() / size) {
        st->overflowed = true;
        return 0;
    }
    const std::size_t total = size * nmemb;
    if (total > st->max_bytes || st->bytes_written > st->max_bytes - total) {
        st->overflowed = true;
        return 0;
    }
    if (total > 0 && std::fwrite(ptr, 1, total, st->file) != total) {
        st->failed = true;
        return 0;
    }
    st->bytes_written += total;
    return total;
}

std::FILE* open_exclusive_temp_file(const std::filesystem::path& tmp_path) noexcept {
#ifdef _WIN32
    return _wfopen(tmp_path.c_str(), L"wb");
#else
    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return nullptr;
    }
    std::FILE* f = ::fdopen(fd, "wb");
    if (f == nullptr) {
        ::close(fd);
        return nullptr;
    }
    return f;
#endif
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

bool is_public_ipv4_host_order(std::uint32_t ip) noexcept {
    const std::uint32_t a = (ip >> 24) & 0xFFU;
    const std::uint32_t b = (ip >> 16) & 0xFFU;
    const std::uint32_t c = (ip >> 8) & 0xFFU;
    if (a == 0U || a == 10U || a == 127U) return false;                     // 0/8, 10/8, 127/8
    if (a == 100U && (b >= 64U && b <= 127U)) return false;                 // 100.64/10 CGNAT
    if (a == 169U && b == 254U) return false;                               // 169.254/16 link-local / IMDS
    if (a == 172U && (b >= 16U && b <= 31U)) return false;                  // 172.16/12
    if (a == 192U && b == 0U && (c == 0U || c == 2U)) return false;         // 192.0.0/24, 192.0.2/24
    if (a == 192U && b == 168U) return false;                               // 192.168/16
    if (a == 198U && (b == 18U || b == 19U)) return false;                  // 198.18/15 benchmark
    if (a == 198U && b == 51U && c == 100U) return false;                   // 198.51.100/24
    if (a == 203U && b == 0U && c == 113U) return false;                    // 203.0.113/24
    if (a >= 224U) return false;                                            // 224/4 multicast, 240/4 reserved, broadcast
    return true;
}

bool is_public_routable_sockaddr(const struct sockaddr* sa) noexcept {
    if (sa == nullptr) {
        return false;
    }
    if (sa->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const struct sockaddr_in*>(sa);
        const std::uint32_t ip = ntohl(sin->sin_addr.s_addr);
        return is_public_ipv4_host_order(ip);
    }
    if (sa->sa_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(sa);
        std::uint8_t b[16]{};
        std::memcpy(b, &sin6->sin6_addr, 16);
        bool all_zero_prefix10 = true;
        for (int i = 0; i < 10; ++i) {
            if (b[i] != 0) {
                all_zero_prefix10 = false;
                break;
            }
        }
        // :: (unspecified), ::1 (loopback), ::/96 IPv4-compatible
        if (all_zero_prefix10 && b[10] == 0 && b[11] == 0) {
            return false;
        }
        // ::ffff:0:0/96 IPv4-mapped IPv6
        if (all_zero_prefix10 && b[10] == 0xFFU && b[11] == 0xFFU) {
            const std::uint32_t v4 =
                (static_cast<std::uint32_t>(b[12]) << 24) |
                (static_cast<std::uint32_t>(b[13]) << 16) |
                (static_cast<std::uint32_t>(b[14]) << 8) |
                static_cast<std::uint32_t>(b[15]);
            return is_public_ipv4_host_order(v4);
        }
        // 64:ff9b::/96 NAT64 well-known prefix
        if (b[0] == 0x00U && b[1] == 0x64U && b[2] == 0xFFU && b[3] == 0x9BU &&
            b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0 &&
            b[8] == 0 && b[9] == 0 && b[10] == 0 && b[11] == 0) {
            const std::uint32_t v4 =
                (static_cast<std::uint32_t>(b[12]) << 24) |
                (static_cast<std::uint32_t>(b[13]) << 16) |
                (static_cast<std::uint32_t>(b[14]) << 8) |
                static_cast<std::uint32_t>(b[15]);
            return is_public_ipv4_host_order(v4);
        }
        if ((b[0] & 0xFEU) == 0xFCU) return false;                          // fc00::/7 ULA
        if (b[0] == 0xFEU && (b[1] & 0xC0U) == 0x80U) return false;         // fe80::/10 link-local
        if (b[0] == 0xFFU) return false;                                    // ff00::/8 multicast
        if (b[0] == 0x01U && b[1] == 0x00U && b[2] == 0 && b[3] == 0 &&
            b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0) return false; // 100::/64 discard
        if (b[0] == 0x20U && b[1] == 0x01U && b[2] == 0x0DU && b[3] == 0xB8U) return false; // 2001:db8::/32
        return true;
    }
    return false;
}

curl_socket_t opensocket_guard_cb(
    void* clientp,
    curlsocktype purpose,
    struct curl_sockaddr* address) noexcept {
    (void)clientp;
    if (address == nullptr) {
        return CURL_SOCKET_BAD;
    }
    if (purpose == CURLSOCKTYPE_IPCXN && !is_public_routable_sockaddr(&address->addr)) {
        return CURL_SOCKET_BAD;
    }
    return ::socket(address->family, address->socktype, address->protocol);
}

bool is_url_permitted(std::string_view url, const HttpOptions& options) noexcept {
    std::string host;
    if (!extract_https_host_lower(url, host)) {
        return false;
    }
    if (options.allowed_hosts.empty()) {
        return true;
    }
    for (const std::string& allowed : options.allowed_hosts) {
        if (host == allowed) {
            return true;
        }
    }
    return false;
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
    // Block DNS-rebinding SSRF to loopback / RFC1918 / link-local / ULA / IPv4-mapped IPv6 before connect().
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, opensocket_guard_cb);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, nullptr);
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
    if (!is_url_permitted(url, options)) {
        return io::make_error("Rejected unsafe or untrusted HTTPS URL: " + std::string(url));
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
            if (!is_url_permitted(next_url, options)) {
                return io::make_error("Rejected unsafe or untrusted HTTP redirect target: " + next_url);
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
    if (!is_url_permitted(url, options)) {
        return io::make_error("Rejected unsafe or untrusted HTTPS download URL: " + std::string(url));
    }
    ensure_curl_initialized();

    std::error_code ec;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
        if (ec) {
            return io::make_error("Failed creating download directory: " + ec.message());
        }
    }

    std::filesystem::path tmp_path;
    std::string current_url(url);
    FileWriteState st;
    st.max_bytes = options.max_download_bytes;

    for (int hop = 0; hop <= kMaxSafeRedirects; ++hop) {
        if (!tmp_path.empty()) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp_path, rm_ec);
        }
        tmp_path = make_unique_tmp_path(target_path);

        CurlPtr curl(curl_easy_init());
        if (!curl) {
            return io::make_error("curl_easy_init failed");
        }

        long status_code = 0;
        std::string next_redirect;
        st.bytes_written = 0;
        st.overflowed = false;
        st.failed = false;

        {
            std::FILE* out = open_exclusive_temp_file(tmp_path);
            if (out == nullptr) {
                return io::make_error("Cannot open temporary file for download: " + io::path_to_utf8(tmp_path));
            }
            st.file = out;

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
            const bool flush_ok = (std::fflush(out) == 0);
            const bool close_ok = (std::fclose(out) == 0);
            st.file = nullptr;
            if (st.overflowed) {
                std::error_code rm_ec;
                std::filesystem::remove(tmp_path, rm_ec);
                return io::make_error("Downloaded file exceeded maximum allowed size (" + current_url + ")");
            }
            if (rc != CURLE_OK || st.failed || !flush_ok || !close_ok) {
                std::error_code rm_ec;
                std::filesystem::remove(tmp_path, rm_ec);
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
                std::error_code rm_ec;
                std::filesystem::remove(tmp_path, rm_ec);
                return io::make_error("HTTP redirect limit exceeded (" + std::string(url) + ")");
            }
            if (!is_url_permitted(next_redirect, options)) {
                std::error_code rm_ec;
                std::filesystem::remove(tmp_path, rm_ec);
                return io::make_error("Rejected unsafe or untrusted HTTP redirect target: " + next_redirect);
            }
            current_url = std::move(next_redirect);
            continue;
        }

        if (status_code < 200L || status_code >= 300L) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp_path, rm_ec);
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
        std::error_code rm_ec;
        std::filesystem::remove(tmp_path, rm_ec);
        return io::make_error("Failed finalizing downloaded file: " + ec.message());
    }
    io::add_session_bytes_written(st.bytes_written);
    return st.bytes_written;
}

} // namespace mmep::net
