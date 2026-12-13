// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/mojang_versions.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Mojang manifest parser, chronological sort, and normalized search (1164 -> 1.16.4)", "[net][versions]") {
    using namespace mmep::net;

    const std::string sample_manifest = R"({
        "latest": { "release": "26.4", "snapshot": "26.4" },
        "versions": [
            { "id": "1.9", "type": "release", "url": "https://example.invalid/1.9.json", "releaseTime": "2016-02-29T13:49:54+00:00" },
            { "id": "1.16.4", "type": "release", "url": "https://example.invalid/1.16.4.json", "releaseTime": "2020-11-02T14:58:26+00:00" },
            { "id": "1.20.1", "type": "release", "url": "https://example.invalid/1.20.1.json", "releaseTime": "2023-06-12T13:25:51+00:00" },
            { "id": "20w17a", "type": "snapshot", "url": "https://example.invalid/20w17a.json", "releaseTime": "2020-04-22T15:54:51+00:00" },
            { "id": "b1.7.3", "type": "old_beta", "url": "https://example.invalid/b1.7.3.json", "releaseTime": "2011-07-08T00:00:00+00:00" },
            { "id": "26.4", "type": "release", "url": "https://example.invalid/26.4.json", "releaseTime": "2026-12-08T15:00:00+00:00" }
        ]
    })";

    auto parsed = parse_mojang_manifest(sample_manifest);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().size() == 6);

    SECTION("Default releases-only filter sorts chronologically newest-first") {
        VersionFilterOptions opt;
        const auto list = filter_and_sort_versions(parsed.value(), opt);
        REQUIRE(list.size() == 4);
        REQUIRE(list[0].id == "26.4");
        REQUIRE(list[1].id == "1.20.1");
        REQUIRE(list[2].id == "1.16.4");
        REQUIRE(list[3].id == "1.9");
    }

    SECTION("Normalized search '1164' and '1 20 1' matches exact versions") {
        VersionFilterOptions opt1;
        opt1.search_query = "1164";
        const auto r1 = filter_and_sort_versions(parsed.value(), opt1);
        REQUIRE(r1.size() == 1);
        REQUIRE(r1[0].id == "1.16.4");

        VersionFilterOptions opt2;
        opt2.search_query = "1 20 1";
        const auto r2 = filter_and_sort_versions(parsed.value(), opt2);
        REQUIRE(r2.size() == 1);
        REQUIRE(r2[0].id == "1.20.1");
    }

    SECTION("Search query overrides type filters (finds snapshot and beta without enabling checkboxes)") {
        VersionFilterOptions opt;
        opt.search_query = "20w17";
        const auto r = filter_and_sort_versions(parsed.value(), opt);
        REQUIRE(r.size() == 1);
        REQUIRE(r[0].id == "20w17a");

        opt.search_query = "b173";
        const auto rb = filter_and_sort_versions(parsed.value(), opt);
        REQUIRE(rb.size() == 1);
        REQUIRE(rb[0].id == "b1.7.3");
    }
}
