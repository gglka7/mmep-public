// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"

#include <libdeflate.h>
#include <lz4.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <memory>

namespace mmep::io {
namespace {

struct DeflateCompDeleter {
    void operator()(libdeflate_compressor* p) const noexcept { libdeflate_free_compressor(p); }
};

struct DeflateDecompDeleter {
    void operator()(libdeflate_decompressor* p) const noexcept { libdeflate_free_decompressor(p); }
};

using CompPtr = std::unique_ptr<libdeflate_compressor, DeflateCompDeleter>;
using DecompPtr = std::unique_ptr<libdeflate_decompressor, DeflateDecompDeleter>;

[[nodiscard]] std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

void write_le32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
}

enum class DeflateFormat { Zlib, Gzip };

Result<std::vector<std::uint8_t>> deflate_compress_impl(
    std::span<const std::uint8_t> input,
    int level,
    DeflateFormat fmt) {
    level = std::clamp(level, 1, 12);
    CompPtr comp(libdeflate_alloc_compressor(level));
    if (!comp) {
        return make_error("libdeflate_alloc_compressor failed");
    }

    const std::size_t bound = (fmt == DeflateFormat::Zlib)
        ? libdeflate_zlib_compress_bound(comp.get(), input.size())
        : libdeflate_gzip_compress_bound(comp.get(), input.size());

    std::vector<std::uint8_t> out(bound);
    const std::size_t written = (fmt == DeflateFormat::Zlib)
        ? libdeflate_zlib_compress(comp.get(), input.data(), input.size(), out.data(), out.size())
        : libdeflate_gzip_compress(comp.get(), input.data(), input.size(), out.data(), out.size());

    if (written == 0) {
        return make_error("libdeflate compression failed");
    }
    out.resize(written);
    return out;
}

Result<std::vector<std::uint8_t>> deflate_decompress_impl(
    std::span<const std::uint8_t> input,
    std::size_t max_output_bytes,
    DeflateFormat fmt) {
    if (input.empty()) {
        return make_error("Empty compressed input");
    }

    DecompPtr decomp(libdeflate_alloc_decompressor());
    if (!decomp) {
        return make_error("libdeflate_alloc_decompressor failed");
    }

    std::size_t cap = std::max<std::size_t>(input.size() * 4, 4096);
    if (fmt == DeflateFormat::Gzip && input.size() >= 18) {
        const std::uint32_t isize = read_le32(input.data() + input.size() - 4);
        if (isize > 0 && isize <= max_output_bytes && isize <= input.size() * 64) {
            cap = std::max<std::size_t>(isize, 64);
        }
    }
    cap = std::min(cap, max_output_bytes);
    if (cap == 0) {
        cap = 1;
    }

    std::vector<std::uint8_t> out;
    while (true) {
        out.resize(cap);
        std::size_t actual_out = 0;
        const libdeflate_result res = (fmt == DeflateFormat::Zlib)
            ? libdeflate_zlib_decompress(decomp.get(), input.data(), input.size(), out.data(), out.size(), &actual_out)
            : libdeflate_gzip_decompress(decomp.get(), input.data(), input.size(), out.data(), out.size(), &actual_out);

        if (res == LIBDEFLATE_SUCCESS) {
            if (actual_out > max_output_bytes) {
                return make_error("Decompressed size exceeds limit");
            }
            out.resize(actual_out);
            return out;
        }
        if (res == LIBDEFLATE_INSUFFICIENT_SPACE) {
            if (cap >= max_output_bytes) {
                return make_error("Decompressed output exceeds max_output_bytes limit");
            }
            cap = (cap > max_output_bytes / 2) ? max_output_bytes : cap * 2;
            continue;
        }
        return make_error(fmt == DeflateFormat::Zlib
                              ? "Corrupt or invalid Zlib stream"
                              : "Corrupt or invalid GZip stream");
    }
}

constexpr std::array<std::uint8_t, 8> kLz4JavaMagic = {'L', 'Z', '4', 'B', 'l', 'o', 'c', 'k'};
constexpr std::size_t kLz4JavaHeaderSize = 21;
constexpr std::uint8_t kLz4MethodRaw = 0x10;
constexpr std::uint8_t kLz4MethodLz4 = 0x20;
constexpr std::uint32_t kLz4JavaSeed = 0x9747b28cU;
constexpr std::uint32_t kLz4JavaChecksumMask = 0x0FFFFFFFU;
constexpr std::uint32_t kLz4CompressionLevelBase = 10;

[[nodiscard]] std::uint8_t compute_lz4_level(std::uint32_t block_size) noexcept {
    std::uint32_t clamped = std::clamp<std::uint32_t>(block_size, 64U, 1U << (kLz4CompressionLevelBase + 0x0FU));
    std::uint8_t level = 0;
    while (level < 0x0F && (1U << (kLz4CompressionLevelBase + level)) < clamped) {
        ++level;
    }
    return level;
}

void append_lz4_header(
    std::vector<std::uint8_t>& out,
    std::uint8_t token,
    std::uint32_t comp_len,
    std::uint32_t decomp_len,
    std::uint32_t checksum) {
    const std::size_t pos = out.size();
    out.resize(pos + kLz4JavaHeaderSize);
    std::memcpy(out.data() + pos, kLz4JavaMagic.data(), kLz4JavaMagic.size());
    out[pos + 8] = token;
    write_le32(out.data() + pos + 9, comp_len);
    write_le32(out.data() + pos + 13, decomp_len);
    write_le32(out.data() + pos + 17, checksum);
}

} // namespace

Result<std::vector<std::uint8_t>> zlib_compress(std::span<const std::uint8_t> input, int level) {
    return deflate_compress_impl(input, level, DeflateFormat::Zlib);
}

Result<std::vector<std::uint8_t>> zlib_decompress(std::span<const std::uint8_t> input, std::size_t max_output_bytes) {
    return deflate_decompress_impl(input, max_output_bytes, DeflateFormat::Zlib);
}

Result<std::vector<std::uint8_t>> gzip_compress(std::span<const std::uint8_t> input, int level) {
    return deflate_compress_impl(input, level, DeflateFormat::Gzip);
}

Result<std::vector<std::uint8_t>> gzip_decompress(std::span<const std::uint8_t> input, std::size_t max_output_bytes) {
    return deflate_decompress_impl(input, max_output_bytes, DeflateFormat::Gzip);
}

Result<std::vector<std::uint8_t>> lz4_java_compress(
    std::span<const std::uint8_t> input,
    std::uint32_t block_size) {
    if (block_size < 64 || block_size > (1U << (kLz4CompressionLevelBase + 0x0FU))) {
        return make_error("Invalid LZ4Block block_size");
    }

    const std::uint8_t level = compute_lz4_level(block_size);
    const std::size_t max_dst = static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(block_size)));
    std::vector<std::uint8_t> scratch(max_dst);
    std::vector<std::uint8_t> out;
    out.reserve(input.size() + kLz4JavaHeaderSize * 2);

    std::size_t offset = 0;
    while (offset < input.size()) {
        const std::size_t chunk_len = std::min<std::size_t>(block_size, input.size() - offset);
        const auto chunk = input.subspan(offset, chunk_len);
        const std::uint32_t checksum = xxhash32(chunk, kLz4JavaSeed) & kLz4JavaChecksumMask;

        const int comp_len = LZ4_compress_default(
            reinterpret_cast<const char*>(chunk.data()),
            reinterpret_cast<char*>(scratch.data()),
            static_cast<int>(chunk_len),
            static_cast<int>(scratch.size()));

        if (comp_len > 0 && static_cast<std::size_t>(comp_len) < chunk_len) {
            append_lz4_header(
                out,
                static_cast<std::uint8_t>(kLz4MethodLz4 | level),
                static_cast<std::uint32_t>(comp_len),
                static_cast<std::uint32_t>(chunk_len),
                checksum);
            out.insert(out.end(), scratch.begin(), scratch.begin() + comp_len);
        } else {
            append_lz4_header(
                out,
                static_cast<std::uint8_t>(kLz4MethodRaw | level),
                static_cast<std::uint32_t>(chunk_len),
                static_cast<std::uint32_t>(chunk_len),
                checksum);
            out.insert(out.end(), chunk.begin(), chunk.end());
        }

        offset += chunk_len;
    }

    // End-of-stream empty block matching LZ4BlockOutputStream.finish()
    append_lz4_header(out, static_cast<std::uint8_t>(kLz4MethodRaw | level), 0, 0, 0);
    return out;
}

Result<std::vector<std::uint8_t>> lz4_java_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output_bytes) {
    if (input.size() < kLz4JavaHeaderSize) {
        return make_error("LZ4Block stream too short");
    }

    std::vector<std::uint8_t> out;
    std::size_t offset = 0;
    bool saw_terminator = false;

    while (offset < input.size()) {
        if (input.size() - offset < kLz4JavaHeaderSize) {
            return make_error("Truncated LZ4Block header");
        }

        const std::uint8_t* hdr = input.data() + offset;
        if (std::memcmp(hdr, kLz4JavaMagic.data(), kLz4JavaMagic.size()) != 0) {
            return make_error("Invalid LZ4Block magic bytes");
        }

        const std::uint8_t token = hdr[8];
        const std::uint8_t method = token & 0xF0U;
        const std::uint8_t level = token & 0x0FU;
        const std::uint32_t max_block_size = 1U << (kLz4CompressionLevelBase + level);

        const std::uint32_t comp_len = read_le32(hdr + 9);
        const std::uint32_t decomp_len = read_le32(hdr + 13);
        const std::uint32_t expected_checksum = read_le32(hdr + 17);
        offset += kLz4JavaHeaderSize;

        if (method != kLz4MethodRaw && method != kLz4MethodLz4) {
            return make_error("Unsupported LZ4Block compression method");
        }
        if (decomp_len > max_block_size) {
            return make_error("LZ4Block decompressed length exceeds token block size");
        }

        if (comp_len == 0 && decomp_len == 0) {
            if (expected_checksum != 0) {
                return make_error("Corrupt LZ4Block terminator checksum");
            }
            saw_terminator = true;
            break;
        }

        // Security guard before any allocation (prevents header-only OOM)
        if (comp_len > input.size() - offset) {
            return make_error("Truncated LZ4Block payload");
        }
        if (decomp_len > max_output_bytes || out.size() > max_output_bytes - decomp_len) {
            return make_error("LZ4Block decompressed output exceeds max_output_bytes limit");
        }
        if (comp_len > static_cast<std::uint32_t>(INT_MAX) || decomp_len > static_cast<std::uint32_t>(INT_MAX)) {
            return make_error("LZ4Block size exceeds INT_MAX");
        }

        const std::size_t block_start = out.size();
        out.resize(block_start + decomp_len);

        if (method == kLz4MethodRaw) {
            if (comp_len != decomp_len) {
                return make_error("LZ4Block RAW length mismatch");
            }
            std::memcpy(out.data() + block_start, input.data() + offset, comp_len);
        } else {
            const int decoded = LZ4_decompress_safe(
                reinterpret_cast<const char*>(input.data() + offset),
                reinterpret_cast<char*>(out.data() + block_start),
                static_cast<int>(comp_len),
                static_cast<int>(decomp_len));
            if (decoded != static_cast<int>(decomp_len)) {
                return make_error("LZ4_decompress_safe failed on LZ4Block payload");
            }
        }

        offset += comp_len;

        const auto decoded_span = std::span<const std::uint8_t>(out.data() + block_start, decomp_len);
        const std::uint32_t actual_checksum = xxhash32(decoded_span, kLz4JavaSeed) & kLz4JavaChecksumMask;
        if (actual_checksum != expected_checksum) {
            return make_error("LZ4Block xxHash32 checksum mismatch");
        }
    }

    if (!saw_terminator) {
        return make_error("Truncated LZ4Block stream: missing end-of-stream terminator block");
    }

    return out;
}

} // namespace mmep::io
