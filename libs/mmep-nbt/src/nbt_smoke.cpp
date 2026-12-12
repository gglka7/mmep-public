// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/tag.hpp"

namespace mmep::nbt {

bool is_valid_tag_type(std::uint8_t raw) noexcept {
    return raw <= static_cast<std::uint8_t>(TagType::LongArray);
}

} // namespace mmep::nbt
