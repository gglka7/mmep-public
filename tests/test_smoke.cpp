// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/version.hpp"
#include "mmep/nbt/tag.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Core modules link and respond", "[smoke]") {
    REQUIRE_FALSE(mmep::io::backend_summary().empty());
    REQUIRE(mmep::nbt::is_valid_tag_type(0));
    REQUIRE(mmep::nbt::is_valid_tag_type(12));
    REQUIRE_FALSE(mmep::nbt::is_valid_tag_type(13));
}
