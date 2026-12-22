// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

} // namespace

TEST_CASE("SHA-1 and SHA-512 match FIPS 180-4 test vectors", "[io][hash]") {
    const auto empty = to_bytes("");
    const auto abc = to_bytes("abc");
    const auto multi = to_bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");

    REQUIRE(mmep::io::sha1_hex(empty) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    REQUIRE(mmep::io::sha1_hex(abc) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    REQUIRE(mmep::io::sha1_hex(multi) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    REQUIRE(mmep::io::sha512_hex(empty) ==
            "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
            "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    REQUIRE(mmep::io::sha512_hex(abc) ==
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

TEST_CASE("xxHash32 matches reference vectors", "[io][hash]") {
    REQUIRE(mmep::io::xxhash32(to_bytes(""), 0) == 0x02CC5D05U);
    REQUIRE(mmep::io::xxhash32(to_bytes("abc"), 0) == 0x32D153FFU);
}

TEST_CASE("Zlib and GZip round-trip and size limits", "[io][compression]") {
    std::vector<std::uint8_t> payload;
    payload.reserve(100000);
    for (int i = 0; i < 100000; ++i) {
        payload.push_back(static_cast<std::uint8_t>((i / 7) & 0xFF));
    }

    SECTION("Zlib round-trip") {
        auto comp = mmep::io::zlib_compress(payload);
        REQUIRE(comp.ok());
        REQUIRE(comp.value().size() < payload.size());

        auto decomp = mmep::io::zlib_decompress(comp.value());
        REQUIRE(decomp.ok());
        REQUIRE(decomp.value() == payload);

        auto too_small = mmep::io::zlib_decompress(comp.value(), 1024);
        REQUIRE_FALSE(too_small.ok());
    }

    SECTION("GZip round-trip") {
        auto comp = mmep::io::gzip_compress(payload);
        REQUIRE(comp.ok());
        REQUIRE(comp.value().size() < payload.size());

        auto decomp = mmep::io::gzip_decompress(comp.value());
        REQUIRE(decomp.ok());
        REQUIRE(decomp.value() == payload);
    }
}

TEST_CASE("LZ4-Java (LZ4Block) round-trip, multi-block, checksum, and safety", "[io][compression][lz4]") {
    SECTION("Empty stream") {
        auto comp = mmep::io::lz4_java_compress({});
        REQUIRE(comp.ok());
        REQUIRE(comp.value().size() == 21); // Terminator block only

        auto decomp = mmep::io::lz4_java_decompress(comp.value());
        REQUIRE(decomp.ok());
        REQUIRE(decomp.value().empty());
    }

    SECTION("Multi-block compressible payload (> 64 KiB)") {
        std::vector<std::uint8_t> payload(180000);
        for (std::size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<std::uint8_t>((i % 37) ^ ((i / 256) & 0xFF));
        }

        auto comp = mmep::io::lz4_java_compress(payload, 65536);
        REQUIRE(comp.ok());
        REQUIRE(comp.value().size() < payload.size());

        auto decomp = mmep::io::lz4_java_decompress(comp.value());
        REQUIRE(decomp.ok());
        REQUIRE(decomp.value() == payload);

        // Corrupt a checksum byte and ensure rejection
        auto corrupted = comp.value();
        corrupted[17] ^= 0x01U;
        auto bad = mmep::io::lz4_java_decompress(corrupted);
        REQUIRE_FALSE(bad.ok());
    }

    SECTION("Incompressible small payload uses RAW block") {
        const auto raw_data = to_bytes("12345");
        auto comp = mmep::io::lz4_java_compress(raw_data);
        REQUIRE(comp.ok());
        REQUIRE((comp.value()[8] & 0xF0U) == 0x10U); // RAW method

        auto decomp = mmep::io::lz4_java_decompress(comp.value());
        REQUIRE(decomp.ok());
        REQUIRE(decomp.value() == raw_data);
    }

    SECTION("Rejects forged oversized compressedLen header (OOM guard)") {
        std::vector<std::uint8_t> forged = {
            'L', 'Z', '4', 'B', 'l', 'o', 'c', 'k',
            0x26,                   // LZ4, level 6 (64 KiB)
            0xFF, 0xFF, 0xFF, 0x7F, // Forged ~2 GiB compressedLen
            0x00, 0x10, 0x00, 0x00, // 4096 decompressedLen
            0x00, 0x00, 0x00, 0x00
        };
        auto res = mmep::io::lz4_java_decompress(forged);
        REQUIRE_FALSE(res.ok());
    }
}

TEST_CASE("ZipArchive and JarClassifier detect Vanilla, Mods, Modpacks, and Server cores", "[io][jar]") {
    SECTION("Vanilla 26.4 client JAR") {
        auto zip_bytes = mmep::io::create_zip_in_memory({
            {"version.json", to_bytes(R"({"id":"26.4","world_version":5120,"series_id":"main"})")},
            {"LICENSE", to_bytes("Minecraft EULA")},
            {"assets/minecraft/textures/block/stone.png", to_bytes("PNG")}
        });
        REQUIRE(zip_bytes.ok());

        auto archive = mmep::io::ZipArchive::open_memory(zip_bytes.value());
        REQUIRE(archive.ok());

        const auto info = mmep::io::classify_archive(archive.value());
        REQUIRE(info.kind == mmep::io::JarKind::VanillaClient);
        REQUIRE(info.minecraft_version == "26.4");
        REQUIRE(info.world_version == 5120);
        REQUIRE(info.has_mojang_license_file);
        REQUIRE(info.has_client_assets);
    }

    SECTION("Fabric mod JAR") {
        auto zip_bytes = mmep::io::create_zip_in_memory({
            {"fabric.mod.json", to_bytes(R"({"id":"examplemod","name":"Example Mod","version":"1.2.3"})")},
            {"assets/examplemod/blockstates/brick.json", to_bytes("{}")}
        });
        REQUIRE(zip_bytes.ok());

        auto archive = mmep::io::ZipArchive::open_memory(zip_bytes.value());
        REQUIRE(archive.ok());

        const auto info = mmep::io::classify_archive(archive.value());
        REQUIRE(info.kind == mmep::io::JarKind::ModFabric);
        REQUIRE(info.mod_id == "examplemod");
        REQUIRE(info.display_name == "Example Mod");
        REQUIRE(info.mod_version == "1.2.3");
    }

    SECTION("NeoForge mod JAR") {
        auto zip_bytes = mmep::io::create_zip_in_memory({
            {"META-INF/neoforge.mods.toml", to_bytes("[[mods]]\nmodId=\"neo_demo\"\ndisplayName=\"Neo Demo\"\nversion=\"2.0.0\"\n")}
        });
        REQUIRE(zip_bytes.ok());

        auto archive = mmep::io::ZipArchive::open_memory(zip_bytes.value());
        REQUIRE(archive.ok());

        const auto info = mmep::io::classify_archive(archive.value());
        REQUIRE(info.kind == mmep::io::JarKind::ModNeoForge);
        REQUIRE(info.mod_id == "neo_demo");
        REQUIRE(info.display_name == "Neo Demo");
        REQUIRE(info.mod_version == "2.0.0");
    }

    SECTION("Modrinth .mrpack modpack") {
        auto zip_bytes = mmep::io::create_zip_in_memory({
            {"modrinth.index.json", to_bytes(R"({"name":"Studio Pack","versionId":"0.5.0","dependencies":{"minecraft":"1.21.4"}})")}
        });
        REQUIRE(zip_bytes.ok());

        auto archive = mmep::io::ZipArchive::open_memory(zip_bytes.value());
        REQUIRE(archive.ok());

        const auto info = mmep::io::classify_archive(archive.value());
        REQUIRE(info.kind == mmep::io::JarKind::ModrinthModpack);
        REQUIRE(info.display_name == "Studio Pack");
        REQUIRE(info.minecraft_version == "1.21.4");
    }

    SECTION("Paper server JAR and Resource Pack") {
        auto paper_zip = mmep::io::create_zip_in_memory({
            {"io/papermc/paperclip/Main.class", to_bytes("CAFEBABE")}
        });
        REQUIRE(paper_zip.ok());
        auto paper = mmep::io::ZipArchive::open_memory(paper_zip.value());
        REQUIRE(mmep::io::classify_archive(paper.value()).kind == mmep::io::JarKind::ServerPaper);

        auto rp_zip = mmep::io::create_zip_in_memory({
            {"pack.mcmeta", to_bytes(R"({"pack":{"pack_format":46,"description":"Custom RP"}})")},
            {"assets/minecraft/textures/block/oak_planks.png", to_bytes("PNG")}
        });
        REQUIRE(rp_zip.ok());
        const auto rp = mmep::io::ZipArchive::open_memory(rp_zip.value());
        REQUIRE(mmep::io::classify_archive(rp.value()).kind == mmep::io::JarKind::ResourcePack);
    }
}

TEST_CASE("UTF-8 path helpers and CLI argument retrieval preserve Cyrillic and spaces", "[io][utf8]") {
    const std::string sample = "Рабочий стол/Тестовый Мир 2026/region/r.0.0.mca";
    const std::filesystem::path p = mmep::io::path_from_utf8(sample);
    REQUIRE(mmep::io::path_to_utf8(p) == sample);

    std::string a0 = "mmep-desktop";
    std::string a1 = "--world=Z:/Тест/Мир Кириллица";
    char* fake_argv[] = {a0.data(), a1.data(), nullptr};
    const auto args = mmep::io::get_cli_args_utf8(2, fake_argv);
    REQUIRE_FALSE(args.empty());
#ifndef _WIN32
    REQUIRE(args.size() == 2);
    REQUIRE(args[0] == a0);
    REQUIRE(args[1] == a1);
#endif
}
