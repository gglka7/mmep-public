// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>

namespace mmep::io {
namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

[[nodiscard]] std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

[[nodiscard]] std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24U) |
           (static_cast<std::uint32_t>(p[1]) << 16U) |
           (static_cast<std::uint32_t>(p[2]) << 8U) |
           static_cast<std::uint32_t>(p[3]);
}

[[nodiscard]] std::uint64_t read_be64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(p[0]) << 56U) |
           (static_cast<std::uint64_t>(p[1]) << 48U) |
           (static_cast<std::uint64_t>(p[2]) << 40U) |
           (static_cast<std::uint64_t>(p[3]) << 32U) |
           (static_cast<std::uint64_t>(p[4]) << 24U) |
           (static_cast<std::uint64_t>(p[5]) << 16U) |
           (static_cast<std::uint64_t>(p[6]) << 8U) |
           static_cast<std::uint64_t>(p[7]);
}

void write_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

void write_be64(std::uint8_t* p, std::uint64_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 56U) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 48U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 40U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 32U) & 0xFFU);
    p[4] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    p[5] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[6] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[7] = static_cast<std::uint8_t>(v & 0xFFU);
}

template <std::size_t N>
[[nodiscard]] std::string to_hex(const std::array<std::uint8_t, N>& digest) {
    std::string out;
    out.reserve(N * 2);
    for (std::uint8_t b : digest) {
        out.push_back(kHexDigits[(b >> 4U) & 0x0FU]);
        out.push_back(kHexDigits[b & 0x0FU]);
    }
    return out;
}

class Sha1State {
public:
    void update(std::span<const std::uint8_t> data) noexcept {
        const std::uint8_t* p = data.data();
        std::size_t rem = data.size();
        total_bytes_ += rem;

        if (buf_len_ > 0) {
            const std::size_t take = std::min(rem, 64 - buf_len_);
            std::memcpy(buf_.data() + buf_len_, p, take);
            buf_len_ += take;
            p += take;
            rem -= take;
            if (buf_len_ == 64) {
                compress(buf_.data());
                buf_len_ = 0;
            }
        }
        while (rem >= 64) {
            compress(p);
            p += 64;
            rem -= 64;
        }
        if (rem > 0) {
            std::memcpy(buf_.data(), p, rem);
            buf_len_ = rem;
        }
    }

    [[nodiscard]] std::array<std::uint8_t, 20> finalize() noexcept {
        const std::uint64_t total_bits = total_bytes_ * 8ULL;
        buf_[buf_len_++] = 0x80U;
        if (buf_len_ > 56) {
            std::memset(buf_.data() + buf_len_, 0, 64 - buf_len_);
            compress(buf_.data());
            buf_len_ = 0;
        }
        std::memset(buf_.data() + buf_len_, 0, 56 - buf_len_);
        write_be64(buf_.data() + 56, total_bits);
        compress(buf_.data());

        std::array<std::uint8_t, 20> out{};
        for (std::size_t i = 0; i < 5; ++i) {
            write_be32(out.data() + i * 4, h_[i]);
        }
        return out;
    }

private:
    void compress(const std::uint8_t block[64]) noexcept {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = read_be32(block + i * 4);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        std::uint32_t a = h_[0];
        std::uint32_t b = h_[1];
        std::uint32_t c = h_[2];
        std::uint32_t d = h_[3];
        std::uint32_t e = h_[4];

        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            const std::uint32_t temp = std::rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = std::rotl(b, 30);
            b = a;
            a = temp;
        }

        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
    }

    std::array<std::uint32_t, 5> h_{
        0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_bytes_ = 0;
};

class Sha512State {
public:
    void update(std::span<const std::uint8_t> data) noexcept {
        const std::uint8_t* p = data.data();
        std::size_t rem = data.size();

        const std::uint64_t prev = total_bytes_lo_;
        total_bytes_lo_ += rem;
        if (total_bytes_lo_ < prev) {
            ++total_bytes_hi_;
        }

        if (buf_len_ > 0) {
            const std::size_t take = std::min(rem, 128 - buf_len_);
            std::memcpy(buf_.data() + buf_len_, p, take);
            buf_len_ += take;
            p += take;
            rem -= take;
            if (buf_len_ == 128) {
                compress(buf_.data());
                buf_len_ = 0;
            }
        }
        while (rem >= 128) {
            compress(p);
            p += 128;
            rem -= 128;
        }
        if (rem > 0) {
            std::memcpy(buf_.data(), p, rem);
            buf_len_ = rem;
        }
    }

    [[nodiscard]] std::array<std::uint8_t, 64> finalize() noexcept {
        const std::uint64_t bits_lo = total_bytes_lo_ << 3U;
        const std::uint64_t bits_hi = (total_bytes_hi_ << 3U) | (total_bytes_lo_ >> 61U);

        buf_[buf_len_++] = 0x80U;
        if (buf_len_ > 112) {
            std::memset(buf_.data() + buf_len_, 0, 128 - buf_len_);
            compress(buf_.data());
            buf_len_ = 0;
        }
        std::memset(buf_.data() + buf_len_, 0, 112 - buf_len_);
        write_be64(buf_.data() + 112, bits_hi);
        write_be64(buf_.data() + 120, bits_lo);
        compress(buf_.data());

        std::array<std::uint8_t, 64> out{};
        for (std::size_t i = 0; i < 8; ++i) {
            write_be64(out.data() + i * 8, h_[i]);
        }
        return out;
    }

private:
    static constexpr std::array<std::uint64_t, 80> kK = {
        0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
        0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
        0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
        0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
        0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
        0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
        0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
        0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
        0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
        0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
        0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
        0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
        0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
        0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
        0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
        0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
        0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
        0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
        0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
        0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
    };

    void compress(const std::uint8_t block[128]) noexcept {
        std::uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = read_be64(block + i * 8);
        }
        for (int i = 16; i < 80; ++i) {
            const std::uint64_t s0 = std::rotr(w[i - 15], 1) ^ std::rotr(w[i - 15], 8) ^ (w[i - 15] >> 7U);
            const std::uint64_t s1 = std::rotr(w[i - 2], 19) ^ std::rotr(w[i - 2], 61) ^ (w[i - 2] >> 6U);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint64_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        std::uint64_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];

        for (int i = 0; i < 80; ++i) {
            const std::uint64_t S1 = std::rotr(e, 14) ^ std::rotr(e, 18) ^ std::rotr(e, 41);
            const std::uint64_t ch = (e & f) ^ ((~e) & g);
            const std::uint64_t temp1 = h + S1 + ch + kK[static_cast<std::size_t>(i)] + w[i];
            const std::uint64_t S0 = std::rotr(a, 28) ^ std::rotr(a, 34) ^ std::rotr(a, 39);
            const std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint64_t temp2 = S0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    std::array<std::uint64_t, 8> h_{
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    std::array<std::uint8_t, 128> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_bytes_lo_ = 0;
    std::uint64_t total_bytes_hi_ = 0;
};

} // namespace

std::uint32_t xxhash32(std::span<const std::uint8_t> data, std::uint32_t seed) noexcept {
    constexpr std::uint32_t kPrime1 = 0x9E3779B1U;
    constexpr std::uint32_t kPrime2 = 0x85EBCA77U;
    constexpr std::uint32_t kPrime3 = 0xC2B2AE3DU;
    constexpr std::uint32_t kPrime4 = 0x27D4EB2FU;
    constexpr std::uint32_t kPrime5 = 0x165667B1U;

    const std::uint8_t* p = data.data();
    const std::uint8_t* const end = p + data.size();
    std::uint32_t h32 = 0;

    if (data.size() >= 16) {
        const std::uint8_t* const limit = end - 16;
        std::uint32_t v1 = seed + kPrime1 + kPrime2;
        std::uint32_t v2 = seed + kPrime2;
        std::uint32_t v3 = seed;
        std::uint32_t v4 = seed - kPrime1;

        do {
            v1 = std::rotl(v1 + read_le32(p) * kPrime2, 13) * kPrime1; p += 4;
            v2 = std::rotl(v2 + read_le32(p) * kPrime2, 13) * kPrime1; p += 4;
            v3 = std::rotl(v3 + read_le32(p) * kPrime2, 13) * kPrime1; p += 4;
            v4 = std::rotl(v4 + read_le32(p) * kPrime2, 13) * kPrime1; p += 4;
        } while (p <= limit);

        h32 = std::rotl(v1, 1) + std::rotl(v2, 7) + std::rotl(v3, 12) + std::rotl(v4, 18);
    } else {
        h32 = seed + kPrime5;
    }

    h32 += static_cast<std::uint32_t>(data.size());

    while (static_cast<std::size_t>(end - p) >= 4U) {
        h32 += read_le32(p) * kPrime3;
        h32 = std::rotl(h32, 17) * kPrime4;
        p += 4;
    }

    while (p < end) {
        h32 += static_cast<std::uint32_t>(*p) * kPrime5;
        h32 = std::rotl(h32, 11) * kPrime1;
        ++p;
    }

    h32 ^= h32 >> 15U;
    h32 *= kPrime2;
    h32 ^= h32 >> 13U;
    h32 *= kPrime3;
    h32 ^= h32 >> 16U;
    return h32;
}

std::array<std::uint8_t, 20> sha1_bytes(std::span<const std::uint8_t> data) noexcept {
    Sha1State st;
    st.update(data);
    return st.finalize();
}

std::string sha1_hex(std::span<const std::uint8_t> data) {
    return to_hex(sha1_bytes(data));
}

std::array<std::uint8_t, 64> sha512_bytes(std::span<const std::uint8_t> data) noexcept {
    Sha512State st;
    st.update(data);
    return st.finalize();
}

std::string sha512_hex(std::span<const std::uint8_t> data) {
    return to_hex(sha512_bytes(data));
}

Result<std::vector<std::uint8_t>> read_file_bytes(
    const std::filesystem::path& path,
    std::size_t max_bytes) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        return make_error("Cannot stat file: " + path_to_utf8(path) + " (" + ec.message() + ")");
    }
    if (sz > max_bytes) {
        return make_error("File exceeds size limit (" + std::to_string(sz) + " bytes): " + path_to_utf8(path));
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return make_error("Cannot open file for reading: " + path_to_utf8(path));
    }

    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    if (!buf.empty()) {
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        if (!in) {
            return make_error("Failed reading file: " + path_to_utf8(path));
        }
    }
    return buf;
}

Result<std::string> sha1_file_hex(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return make_error("Cannot open file for SHA-1: " + path_to_utf8(path));
    }
    Sha1State st;
    std::array<std::uint8_t, 65536> buf{};
    while (in) {
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0) {
            st.update(std::span<const std::uint8_t>(buf.data(), got));
        }
    }
    if (in.bad()) {
        return make_error("I/O error while hashing file (SHA-1): " + path_to_utf8(path));
    }
    return to_hex(st.finalize());
}

Result<std::string> sha512_file_hex(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return make_error("Cannot open file for SHA-512: " + path_to_utf8(path));
    }
    Sha512State st;
    std::array<std::uint8_t, 65536> buf{};
    while (in) {
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0) {
            st.update(std::span<const std::uint8_t>(buf.data(), got));
        }
    }
    if (in.bad()) {
        return make_error("I/O error while hashing file (SHA-512): " + path_to_utf8(path));
    }
    return to_hex(st.finalize());
}

} // namespace mmep::io
