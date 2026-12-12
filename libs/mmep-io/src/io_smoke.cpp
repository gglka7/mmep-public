// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/version.hpp"

#include <libdeflate.h>
#include <lz4.h>
#if __has_include(<miniz/miniz.h>)
#include <miniz/miniz.h>
#else
#include <miniz.h>
#endif

namespace mmep::io {

std::string_view backend_summary() noexcept {
    volatile auto crc = libdeflate_crc32(0, nullptr, 0);
    volatile int lz4_ver = LZ4_versionNumber();
    volatile auto mz_ver = mz_version();
    (void)crc;
    (void)lz4_ver;
    (void)mz_ver;
    return "libdeflate + lz4 + miniz";
}

} // namespace mmep::io
