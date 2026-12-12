// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include <cstdint>

namespace mmep::nbt {

enum class TagType : std::uint8_t {
    End       = 0,
    Byte      = 1,
    Short     = 2,
    Int       = 3,
    Long      = 4,
    Float     = 5,
    Double    = 6,
    ByteArray = 7,
    String    = 8,
    List      = 9,
    Compound  = 10,
    IntArray  = 11,
    LongArray = 12,
};

[[nodiscard]] bool is_valid_tag_type(std::uint8_t raw) noexcept;

} // namespace mmep::nbt
