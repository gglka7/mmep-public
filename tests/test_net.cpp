// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/net/modrinth_client.hpp"
#include "mmep/net/mojang_versions.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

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

    SECTION("Built-in frozen catalog, Prism Meta index parser, and disk cache round-trip") {
        const auto frozen = frozen_mojang_manifest_entries();
        REQUIRE(frozen.size() >= 15);

        const auto latest = find_frozen_mojang_entry("26.4.1");
        REQUIRE(latest.has_value());
        REQUIRE(latest->type == "release");
        REQUIRE(latest->direct_client_url.starts_with("https://piston-data.mojang.com/"));
        REQUIRE(latest->direct_client_sha1.size() == 40);

        REQUIRE(find_frozen_mojang_entry("1.20.1").has_value());
        REQUIRE(find_frozen_mojang_entry("1.12.2").has_value());
        REQUIRE_FALSE(find_frozen_mojang_entry("nonexistent-ver").has_value());

        const std::string prism_json = R"({
            "formatVersion": 1,
            "name": "Minecraft",
            "uid": "net.minecraft",
            "versions": [
                { "version": "26.4.1", "type": "release", "releaseTime": "2026-12-17T14:36:40+00:00", "recommended": true },
                { "version": "26.4-snapshot-2", "type": "snapshot", "releaseTime": "2026-09-29T11:32:57+00:00" }
            ]
        })";
        auto prism = parse_prism_meta_index(prism_json);
        REQUIRE(prism.ok());
        REQUIRE(prism.value().size() == 2);
        REQUIRE(prism.value()[0].id == "26.4.1");
        REQUIRE(prism.value()[0].url == "https://meta.prismlauncher.org/v1/net.minecraft/26.4.1.json");

        const auto cache_path =
            std::filesystem::temp_directory_path() / "mmep_test_manifest_cache.json";
        std::error_code ec;
        std::filesystem::remove(cache_path, ec);
        REQUIRE(save_cached_mojang_manifest(cache_path, frozen).ok());
        auto loaded = load_cached_mojang_manifest(cache_path);
        REQUIRE(loaded.ok());
        REQUIRE(loaded.value().size() == frozen.size());
        REQUIRE(loaded.value()[0].id == "26.4.1");
        REQUIRE(loaded.value()[0].direct_client_sha1 == latest->direct_client_sha1);
        std::filesystem::remove(cache_path, ec);
    }
}

TEST_CASE("Modrinth API v2 URL builders, parsers, security checks, and .mrpack installer", "[net][modrinth]") {
    using namespace mmep::net;

    SECTION("URL builders encode query and facets properly") {
        ModrinthSearchQuery q;
        q.query = "create fabric";
        q.project_type = ModrinthProjectType::Mod;
        q.game_version = "1.20.1";
        q.loader = "fabric";
        q.sort = ModrinthSortIndex::Downloads;
        q.limit = 15;
        q.offset = 5;

        const std::string url = build_modrinth_search_url(q);
        REQUIRE(url.starts_with("https://api.modrinth.com/v2/search?"));
        REQUIRE(url.find("query=create%20fabric") != std::string::npos);
        REQUIRE(url.find("index=downloads") != std::string::npos);
        REQUIRE(url.find("limit=15") != std::string::npos);
        REQUIRE(url.find("offset=5") != std::string::npos);
        REQUIRE(url.find("facets=") != std::string::npos);

        const std::string vurl = build_modrinth_versions_url("sodium", "1.20.1", "fabric");
        REQUIRE(vurl.starts_with("https://api.modrinth.com/v2/project/sodium/version?"));
        REQUIRE(vurl.find("loaders=%5B%22fabric%22%5D") != std::string::npos);
        REQUIRE(vurl.find("game_versions=%5B%221.20.1%22%5D") != std::string::npos);

        // ResourcePack searches must include category facet and omit mod loader facet
        ModrinthSearchQuery rpq;
        rpq.query = "faithful";
        rpq.project_type = ModrinthProjectType::ResourcePack;
        rpq.game_version = "1.21.4";
        rpq.loader = "fabric";
        rpq.category = "32x";
        const std::string rp_url = build_modrinth_search_url(rpq);
        REQUIRE(rp_url.find("project_type%3Aresourcepack") != std::string::npos);
        REQUIRE(rp_url.find("categories%3A32x") != std::string::npos);
        REQUIRE(rp_url.find("categories%3Afabric") == std::string::npos);
    }

    SECTION("Security guards reject unsafe URLs and zip-slip mrpack paths") {
        REQUIRE(is_safe_http_url("https://cdn.modrinth.com/data/abc/mod.jar"));
        REQUIRE_FALSE(is_safe_http_url("http://example.invalid/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("https://localhost/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("https://127.0.0.1/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("https://169.254.169.254/latest/meta-data"));
        REQUIRE_FALSE(is_safe_http_url("https://[::1]/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("https://cdn.modrinth.com@127.0.0.1/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("file:///etc/passwd"));
        REQUIRE_FALSE(is_safe_http_url("ftp://example.invalid/a.jar"));
        REQUIRE_FALSE(is_safe_http_url("https://example.invalid/has space.jar"));

        auto ok_rel = sanitize_mrpack_relative_path("mods\\my_mod.jar");
        REQUIRE(ok_rel.ok());
        REQUIRE(ok_rel.value() == std::filesystem::path("mods") / "my_mod.jar");

        REQUIRE_FALSE(sanitize_mrpack_relative_path("../escape.jar").ok());
        REQUIRE_FALSE(sanitize_mrpack_relative_path("mods/../../escape.jar").ok());
        REQUIRE_FALSE(sanitize_mrpack_relative_path("/etc/passwd").ok());
        REQUIRE_FALSE(sanitize_mrpack_relative_path("C:\\Windows\\evil.dll").ok());
        REQUIRE_FALSE(sanitize_mrpack_relative_path("").ok());
    }

    SECTION("Parses Modrinth /search and /project/{id}/version payloads") {
        const std::string search_json = R"({
            "hits": [
                {
                    "project_id": "AANobbMI",
                    "slug": "sodium",
                    "project_type": "mod",
                    "title": "Sodium",
                    "description": "Fast rendering engine",
                    "author": "jellysquid3",
                    "downloads": 50000000,
                    "latest_version": "mc1.20.1-0.5.8",
                    "versions": ["1.20.1", "1.20.4"],
                    "categories": ["fabric", "optimization"]
                }
            ],
            "offset": 0,
            "limit": 20,
            "total_hits": 1
        })";

        auto sres = parse_modrinth_search_response(search_json);
        REQUIRE(sres.ok());
        REQUIRE(sres.value().total_hits == 1);
        REQUIRE(sres.value().hits.size() == 1);
        REQUIRE(sres.value().hits[0].slug == "sodium");
        REQUIRE(sres.value().hits[0].downloads == 50000000ULL);

        const std::string versions_json = R"([
            {
                "id": "v123",
                "project_id": "AANobbMI",
                "name": "Sodium 0.5.8",
                "version_number": "mc1.20.1-0.5.8",
                "version_type": "release",
                "date_published": "2024-02-20T00:00:00Z",
                "game_versions": ["1.20.1"],
                "loaders": ["fabric"],
                "files": [
                    {
                        "filename": "sodium-sources.jar",
                        "url": "https://cdn.modrinth.com/data/AANobbMI/versions/v123/sodium-sources.jar",
                        "size": 1000,
                        "primary": false,
                        "hashes": { "sha512": "aaaa", "sha1": "bbbb" }
                    },
                    {
                        "filename": "sodium-fabric-0.5.8.jar",
                        "url": "https://cdn.modrinth.com/data/AANobbMI/versions/v123/sodium-fabric-0.5.8.jar",
                        "size": 900000,
                        "primary": true,
                        "hashes": { "sha512": "1111", "sha1": "2222" }
                    }
                ]
            }
        ])";

        auto vres = parse_modrinth_versions_response(versions_json);
        REQUIRE(vres.ok());
        REQUIRE(vres.value().size() == 1);
        const auto* pf = vres.value()[0].primary_file();
        REQUIRE(pf != nullptr);
        REQUIRE(pf->filename == "sodium-fabric-0.5.8.jar");
        REQUIRE(pf->sha512 == "1111");
    }

    SECTION("Parses modrinth.index.json and installs offline-cached .mrpack with overrides precedence") {
        const std::vector<std::uint8_t> cached_jar_bytes = {'P', 'K', 3, 4, 'm', 'o', 'd'};
        const std::string cached_sha512 = mmep::io::sha512_hex(cached_jar_bytes);

        const std::string idx_json = std::string(R"({
            "formatVersion": 1,
            "game": "minecraft",
            "versionId": "1.0.0",
            "name": "Test Pack",
            "summary": "Offline unit test pack",
            "dependencies": { "minecraft": "1.20.1", "fabric-loader": "0.15.11" },
            "files": [
                {
                    "path": "mods/cached_mod.jar",
                    "hashes": { "sha512": ")") + cached_sha512 + R"(" },
                    "env": { "client": "required", "server": "required" },
                    "downloads": ["https://example.invalid/should_not_hit_network.jar"],
                    "fileSize": 7
                },
                {
                    "path": "mods/server_only.jar",
                    "hashes": { "sha512": "deadbeef" },
                    "env": { "client": "unsupported", "server": "required" },
                    "downloads": ["https://example.invalid/server_only.jar"],
                    "fileSize": 10
                }
            ]
        })";

        auto parsed_idx = parse_mrpack_index(idx_json);
        REQUIRE(parsed_idx.ok());
        REQUIRE(parsed_idx.value().name == "Test Pack");
        REQUIRE(parsed_idx.value().dependencies.at("minecraft") == "1.20.1");
        REQUIRE(parsed_idx.value().files.size() == 2);

        const std::filesystem::path tmp_root =
            std::filesystem::temp_directory_path() / "mmep_test_mrpack_install";
        std::error_code ec;
        std::filesystem::remove_all(tmp_root, ec);
        std::filesystem::create_directories(tmp_root / "install" / "mods", ec);

        // Pre-populate cached mod file so install_mrpack_archive validates SHA-512 offline
        {
            std::ofstream f(tmp_root / "install" / "mods" / "cached_mod.jar", std::ios::binary);
            f.write(reinterpret_cast<const char*>(cached_jar_bytes.data()),
                    static_cast<std::streamsize>(cached_jar_bytes.size()));
        }

        auto zip_bytes = mmep::io::create_zip_in_memory({
            {"modrinth.index.json", std::vector<std::uint8_t>(idx_json.begin(), idx_json.end())},
            {"overrides/config/demo.txt", std::vector<std::uint8_t>{'b', 'a', 's', 'e'}},
            {"client-overrides/config/demo.txt", std::vector<std::uint8_t>{'c', 'l', 'i', 'e', 'n', 't'}},
            {"overrides/mods/local_override.jar", std::vector<std::uint8_t>{'P', 'K', 3, 4}},
            {"overrides/resourcepacks/custom_rp.zip", std::vector<std::uint8_t>{'P', 'K', 3, 4}},
            {"server-overrides/server.properties", std::vector<std::uint8_t>{'x'}},
        });
        REQUIRE(zip_bytes.ok());

        const std::filesystem::path mrpack_file = tmp_root / "test_pack.mrpack";
        {
            std::ofstream f(mrpack_file, std::ios::binary);
            f.write(reinterpret_cast<const char*>(zip_bytes.value().data()),
                    static_cast<std::streamsize>(zip_bytes.value().size()));
        }

        auto inst = install_mrpack_archive(mrpack_file, tmp_root / "install");
        REQUIRE(inst.ok());
        REQUIRE(inst.value().skipped_server_only == 1);
        REQUIRE(inst.value().cached_files.size() == 1);
        REQUIRE(inst.value().downloaded_files.empty());
        REQUIRE(inst.value().mod_jars.size() == 2);
        REQUIRE(inst.value().resource_packs.size() == 1);
        REQUIRE_FALSE(std::filesystem::exists(tmp_root / "install" / "server.properties"));

        // Verify client-overrides/ won over overrides/
        auto demo_bytes = mmep::io::read_file_bytes(tmp_root / "install" / "config" / "demo.txt");
        REQUIRE(demo_bytes.ok());
        REQUIRE(std::string(demo_bytes.value().begin(), demo_bytes.value().end()) == "client");

        std::filesystem::remove_all(tmp_root, ec);
    }
}
