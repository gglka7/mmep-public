// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <fstream>

namespace mmep::exporter {

io::Result<std::vector<std::uint8_t>> encode_rgba_to_png(
    int width,
    int height,
    std::span<const std::uint8_t> rgba) {
    if (width <= 0 || height <= 0) {
        return io::make_error("Invalid PNG dimensions");
    }
    const std::size_t expected = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    if (rgba.size() < expected) {
        return io::make_error("RGBA buffer smaller than width*height*4");
    }

    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    const int ok = stbi_write_png_to_func(cb, &out, width, height, 4, rgba.data(), width * 4);
    if (ok == 0) {
        return io::make_error("stbi_write_png_to_func failed");
    }
    return out;
}

io::Result<bool> write_rgba_png_file(
    const std::filesystem::path& path,
    int width,
    int height,
    std::span<const std::uint8_t> rgba) {
    auto png = encode_rgba_to_png(width, height, rgba);
    if (!png) {
        return png.error();
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return io::make_error("Failed creating texture directory: " + ec.message());
        }
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return io::make_error("Cannot open PNG file for writing: " + io::path_to_utf8(path));
    }
    out.write(
        reinterpret_cast<const char*>(png.value().data()),
        static_cast<std::streamsize>(png.value().size()));
    if (!out) {
        return io::make_error("Failed writing PNG file: " + io::path_to_utf8(path));
    }
    io::add_session_bytes_written(static_cast<std::uint64_t>(png.value().size()));
    return true;
}

std::vector<std::uint8_t> make_missing_checkerboard_rgba() {
    std::vector<std::uint8_t> px(16 * 16 * 4);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const bool magenta = (((x / 8) + (y / 8)) & 1) == 0;
            const std::size_t off = static_cast<std::size_t>(y * 16 + x) * 4;
            px[off + 0] = magenta ? 248 : 16;
            px[off + 1] = magenta ? 0 : 16;
            px[off + 2] = magenta ? 248 : 16;
            px[off + 3] = 255;
        }
    }
    return px;
}

} // namespace mmep::exporter
