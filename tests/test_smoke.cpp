// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/tag.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("NBT tag type bounds", "[smoke]") {
    REQUIRE(mmep::nbt::is_valid_tag_type(0));
    REQUIRE(mmep::nbt::is_valid_tag_type(12));
    REQUIRE_FALSE(mmep::nbt::is_valid_tag_type(13));
}
