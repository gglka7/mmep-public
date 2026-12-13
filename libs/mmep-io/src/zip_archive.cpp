// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/zip_archive.hpp"
#include "mmep/io/path_utf8.hpp"

#if __has_include(<miniz/miniz.h>)
#include <miniz/miniz.h>
#else
#include <miniz.h>
#endif

#include <cstdio>
#include <cstring>

namespace mmep::io {

struct ZipArchive::Impl {
    mz_zip_archive zip{};
    std::FILE* file_handle = nullptr;
    std::vector<std::uint8_t> owned_memory;
    bool initialized = false;

    ~Impl() {
        if (initialized) {
            mz_zip_reader_end(&zip);
        }
        if (file_handle != nullptr) {
            std::fclose(file_handle);
            file_handle = nullptr;
        }
    }
};

ZipArchive::ZipArchive() : impl_(std::make_unique<Impl>()) {}
ZipArchive::~ZipArchive() = default;
ZipArchive::ZipArchive(ZipArchive&&) noexcept = default;
ZipArchive& ZipArchive::operator=(ZipArchive&&) noexcept = default;

Result<ZipArchive> ZipArchive::open_file(const std::filesystem::path& path) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        return make_error("Cannot stat ZIP/JAR file: " + path_to_utf8(path) + " (" + ec.message() + ")");
    }

    std::FILE* fp = nullptr;
#ifdef _WIN32
    if (_wfopen_s(&fp, path.c_str(), L"rb") != 0 || fp == nullptr) {
        return make_error("Failed to open ZIP/JAR file: " + path_to_utf8(path));
    }
#else
    fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        return make_error("Failed to open ZIP/JAR file: " + path_to_utf8(path));
    }
#endif

    ZipArchive archive;
    archive.impl_->file_handle = fp;
    if (!mz_zip_reader_init_cfile(&archive.impl_->zip, fp, static_cast<mz_uint64>(sz), 0)) {
        return make_error("Failed to parse ZIP/JAR file: " + path_to_utf8(path));
    }
    archive.impl_->initialized = true;
    return archive;
}

Result<ZipArchive> ZipArchive::open_memory(std::span<const std::uint8_t> bytes) {
    ZipArchive archive;
    archive.impl_->owned_memory.assign(bytes.begin(), bytes.end());
    if (!mz_zip_reader_init_mem(
            &archive.impl_->zip,
            archive.impl_->owned_memory.data(),
            archive.impl_->owned_memory.size(),
            0)) {
        return make_error("Failed to parse ZIP/JAR archive from memory");
    }
    archive.impl_->initialized = true;
    return archive;
}

std::size_t ZipArchive::entry_count() const noexcept {
    if (!impl_ || !impl_->initialized) {
        return 0;
    }
    return static_cast<std::size_t>(mz_zip_reader_get_num_files(&impl_->zip));
}

std::vector<std::string> ZipArchive::list_entries() const {
    std::vector<std::string> names;
    if (!impl_ || !impl_->initialized) {
        return names;
    }
    const mz_uint count = mz_zip_reader_get_num_files(&impl_->zip);
    names.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st{};
        if (mz_zip_reader_file_stat(&impl_->zip, i, &st)) {
            names.emplace_back(st.m_filename);
        }
    }
    return names;
}

bool ZipArchive::contains(std::string_view entry_name) const noexcept {
    if (!impl_ || !impl_->initialized) {
        return false;
    }
    const std::string key(entry_name);
    return mz_zip_reader_locate_file(&impl_->zip, key.c_str(), nullptr, 0) >= 0;
}

bool ZipArchive::has_prefix(std::string_view prefix) const noexcept {
    if (!impl_ || !impl_->initialized) {
        return false;
    }
    const mz_uint count = mz_zip_reader_get_num_files(&impl_->zip);
    char buf[512];
    for (mz_uint i = 0; i < count; ++i) {
        const mz_uint n = mz_zip_reader_get_filename(&impl_->zip, i, buf, sizeof(buf));
        if (n == 0) {
            continue;
        }
        const std::string_view name(buf, n - 1);
        if (name.starts_with(prefix)) {
            return true;
        }
    }
    return false;
}

Result<std::vector<std::uint8_t>> ZipArchive::read_entry(
    std::string_view entry_name,
    std::size_t max_bytes) const {
    if (!impl_ || !impl_->initialized) {
        return make_error("ZIP archive is not initialized");
    }
    const std::string key(entry_name);
    const int idx = mz_zip_reader_locate_file(&impl_->zip, key.c_str(), nullptr, 0);
    if (idx < 0) {
        return make_error("ZIP entry not found: " + key);
    }

    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&impl_->zip, static_cast<mz_uint>(idx), &st)) {
        return make_error("Failed to stat ZIP entry: " + key);
    }
    if (st.m_uncomp_size > max_bytes) {
        return make_error("ZIP entry exceeds size limit: " + key);
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(st.m_uncomp_size));
    if (!out.empty()) {
        if (!mz_zip_reader_extract_to_mem(
                &impl_->zip,
                static_cast<mz_uint>(idx),
                out.data(),
                out.size(),
                0)) {
            return make_error("Failed to extract ZIP entry: " + key);
        }
    }
    return out;
}

Result<std::string> ZipArchive::read_entry_string(
    std::string_view entry_name,
    std::size_t max_bytes) const {
    auto res = read_entry(entry_name, max_bytes);
    if (!res) {
        return res.error();
    }
    const auto& bytes = res.value();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

Result<std::vector<std::uint8_t>> create_zip_in_memory(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& entries) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) {
        return make_error("mz_zip_writer_init_heap failed");
    }

    for (const auto& [name, data] : entries) {
        if (!mz_zip_writer_add_mem(
                &zip,
                name.c_str(),
                data.empty() ? "" : reinterpret_cast<const void*>(data.data()),
                data.size(),
                MZ_DEFAULT_COMPRESSION)) {
            mz_zip_writer_end(&zip);
            return make_error("mz_zip_writer_add_mem failed for: " + name);
        }
    }

    void* heap_buf = nullptr;
    std::size_t heap_size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &heap_buf, &heap_size)) {
        mz_zip_writer_end(&zip);
        return make_error("mz_zip_writer_finalize_heap_archive failed");
    }

    std::vector<std::uint8_t> out(heap_size);
    if (heap_size > 0 && heap_buf != nullptr) {
        std::memcpy(out.data(), heap_buf, heap_size);
    }
    mz_free(heap_buf);
    mz_zip_writer_end(&zip);
    return out;
}

} // namespace mmep::io
