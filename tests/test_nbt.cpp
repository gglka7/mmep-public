// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/nbt_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

TEST_CASE("NBT decodes canonical Notch hello_world binary fixture", "[nbt]") {
    // Standard Minecraft NBT test fixture: TAG_Compound("hello world") { TAG_String("name") = "Bananrama" }
    const std::vector<std::uint8_t> fixture = {
        0x0A, 0x00, 0x0B,
        'h','e','l','l','o',' ','w','o','r','l','d',
        0x08, 0x00, 0x04,
        'n','a','m','e',
        0x00, 0x09,
        'B','a','n','a','n','r','a','m','a',
        0x00
    };

    auto parsed = mmep::nbt::parse_nbt_raw(fixture);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().name == "hello world");

    const auto* root = parsed.value().tag.as_compound();
    REQUIRE(root != nullptr);
    REQUIRE(root->get_string("name") != nullptr);
    REQUIRE(*root->get_string("name") == "Bananrama");

    // Byte-for-byte round-trip
    auto encoded = mmep::nbt::serialize_nbt(parsed.value());
    REQUIRE(encoded.ok());
    REQUIRE(encoded.value() == fixture);
}

TEST_CASE("NBT round-trip covers all 13 tag types and UTF-8", "[nbt]") {
    mmep::nbt::NbtCompound root;
    root.set("byteVal",   mmep::nbt::NbtTag(static_cast<std::int8_t>(-42)));
    root.set("shortVal",  mmep::nbt::NbtTag(static_cast<std::int16_t>(32000)));
    root.set("intVal",    mmep::nbt::NbtTag(static_cast<std::int32_t>(5120)));
    root.set("longVal",   mmep::nbt::NbtTag(static_cast<std::int64_t>(-987654321012345LL)));
    root.set("floatVal",  mmep::nbt::NbtTag(3.5f));
    root.set("doubleVal", mmep::nbt::NbtTag(-12345.625));
    root.set("strVal",    mmep::nbt::NbtTag(std::string("minecraft:deepslate_bricks / Мир 26.4")));
    root.set("bytes",     mmep::nbt::NbtTag(mmep::nbt::ByteArray{1, -1, 127, -128}));
    root.set("ints",      mmep::nbt::NbtTag(mmep::nbt::IntArray{0, -100, 1000000}));
    root.set("longs",     mmep::nbt::NbtTag(mmep::nbt::LongArray{0x1122334455667788LL, -1LL}));

    mmep::nbt::NbtList empty_list;
    empty_list.element_type = mmep::nbt::TagType::End;
    root.set("emptyList", mmep::nbt::NbtTag(std::move(empty_list)));

    mmep::nbt::NbtList palette;
    palette.element_type = mmep::nbt::TagType::Compound;
    {
        mmep::nbt::NbtCompound entry;
        entry.set("id", mmep::nbt::NbtTag(std::string("minecraft:stone")));
        palette.items.push_back(mmep::nbt::NbtTag(std::move(entry)));
    }
    root.set("palette", mmep::nbt::NbtTag(std::move(palette)));

    mmep::nbt::NamedTag doc{"", mmep::nbt::NbtTag(std::move(root))};

    for (auto comp : {
             mmep::nbt::CompressionKind::Uncompressed,
             mmep::nbt::CompressionKind::Gzip,
             mmep::nbt::CompressionKind::Zlib,
             mmep::nbt::CompressionKind::Lz4Java}) {
        mmep::nbt::WriteOptions wopt;
        wopt.compression = comp;
        auto bytes = mmep::nbt::serialize_nbt(doc, wopt);
        REQUIRE(bytes.ok());

        mmep::nbt::CompressionKind detected = mmep::nbt::CompressionKind::Uncompressed;
        auto parsed = mmep::nbt::parse_nbt_auto(bytes.value(), &detected);
        REQUIRE(parsed.ok());
        REQUIRE(detected == comp);
        REQUIRE(parsed.value() == doc);
    }
}

TEST_CASE("NBT supports nameless root (1.20.2+ network mode)", "[nbt]") {
    mmep::nbt::NbtCompound c;
    c.set("ok", mmep::nbt::NbtTag(static_cast<std::int8_t>(1)));
    mmep::nbt::NamedTag doc{"ignored_name", mmep::nbt::NbtTag(std::move(c))};

    mmep::nbt::WriteOptions wopt;
    wopt.nameless_root = true;
    auto bytes = mmep::nbt::serialize_nbt(doc, wopt);
    REQUIRE(bytes.ok());

    mmep::nbt::ParseOptions popt;
    popt.nameless_root = true;
    auto parsed = mmep::nbt::parse_nbt_raw(bytes.value(), popt);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().name.empty());
    REQUIRE(parsed.value().tag == doc.tag);
}

TEST_CASE("NBT rejects forged arrays, invalid lists, and excessive nesting depth", "[nbt][security]") {
    SECTION("Forged huge IntArray length (OOM guard)") {
        const std::vector<std::uint8_t> forged = {
            0x0A, 0x00, 0x00,             // root compound ""
            0x0B, 0x00, 0x01, 'a',        // IntArray "a"
            0x7F, 0xFF, 0xFF, 0xFF,       // length = INT32_MAX (2.1B ints!)
            0x00
        };
        REQUIRE_FALSE(mmep::nbt::parse_nbt_raw(forged).ok());
    }

    SECTION("Non-empty list with TAG_End element type") {
        const std::vector<std::uint8_t> bad_list = {
            0x0A, 0x00, 0x00,
            0x09, 0x00, 0x01, 'l',
            0x00,                         // element_type = TAG_End
            0x00, 0x00, 0x00, 0x05,       // length = 5 (invalid!)
            0x00
        };
        REQUIRE_FALSE(mmep::nbt::parse_nbt_raw(bad_list).ok());
    }

    SECTION("Negative list length treated gracefully as empty list") {
        const std::vector<std::uint8_t> neg_list = {
            0x0A, 0x00, 0x00,
            0x09, 0x00, 0x01, 'l',
            0x00,                         // element_type = TAG_End
            0xFF, 0xFF, 0xFF, 0xFF,       // length = -1
            0x00
        };
        auto res = mmep::nbt::parse_nbt_raw(neg_list);
        REQUIRE(res.ok());
        const auto* l = res.value().tag.as_compound()->get_list("l");
        REQUIRE(l != nullptr);
        REQUIRE(l->empty());
    }

    SECTION("Excessive nesting depth guard") {
        std::vector<std::uint8_t> deep = {0x0A, 0x00, 0x00};
        for (int i = 0; i < 40; ++i) {
            deep.push_back(0x0A);
            deep.push_back(0x00);
            deep.push_back(0x01);
            deep.push_back('x');
        }
        for (int i = 0; i < 41; ++i) {
            deep.push_back(0x00);
        }
        mmep::nbt::ParseOptions strict;
        strict.max_depth = 16;
        REQUIRE_FALSE(mmep::nbt::parse_nbt_raw(deep, strict).ok());
    }
}

TEST_CASE("NBT converts Java Modified UTF-8 (emoji surrogate pairs and NUL) losslessly", "[nbt][mutf8]") {
    // U+1F600 (grinning face) in standard UTF-8 = F0 9F 98 80, in Java MUTF-8 = ED A0 BD ED B8 80
    const std::string emoji_utf8 = std::string("Sign \xF0\x9F\x98\x80 ok", 12);
    const std::string emoji_mutf8 = std::string("Sign \xED\xA0\xBD\xED\xB8\x80 ok", 14);
    REQUIRE(mmep::nbt::utf8_to_mutf8(emoji_utf8) == emoji_mutf8);
    REQUIRE(mmep::nbt::mutf8_to_utf8(emoji_mutf8) == emoji_utf8);

    // Embedded NUL: 0x00 <-> 0xC0 0x80
    const std::string nul_utf8("a\0b", 3);
    const std::string nul_mutf8("a\xC0\x80""b", 4);
    REQUIRE(mmep::nbt::utf8_to_mutf8(nul_utf8) == nul_mutf8);
    REQUIRE(mmep::nbt::mutf8_to_utf8(nul_mutf8) == nul_utf8);

    // Round-trip through NBT binary wire + JSON summary (must NOT throw!)
    mmep::nbt::NbtCompound root;
    root.set("text", mmep::nbt::NbtTag(emoji_utf8));
    root.set("nul", mmep::nbt::NbtTag(nul_utf8));
    mmep::nbt::NamedTag doc{"", mmep::nbt::NbtTag(std::move(root))};

    auto wire = mmep::nbt::serialize_nbt(doc);
    REQUIRE(wire.ok());
    auto parsed = mmep::nbt::parse_nbt_raw(wire.value());
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value() == doc);

    auto summary = mmep::nbt::summarize_to_json(parsed.value());
    REQUIRE(summary.ok());
}

TEST_CASE("NBT preserves bitwise float/double equality for NaN and -0.0", "[nbt]") {
    mmep::nbt::NbtCompound root;
    root.set("neg_zero_f", mmep::nbt::NbtTag(-0.0f));
    root.set("pos_zero_f", mmep::nbt::NbtTag(+0.0f));
    root.set("nan_f", mmep::nbt::NbtTag(std::numeric_limits<float>::quiet_NaN()));
    root.set("nan_d", mmep::nbt::NbtTag(std::numeric_limits<double>::quiet_NaN()));
    mmep::nbt::NamedTag doc{"", mmep::nbt::NbtTag(std::move(root))};

    REQUIRE_FALSE(mmep::nbt::NbtTag(-0.0f) == mmep::nbt::NbtTag(+0.0f));

    auto wire = mmep::nbt::serialize_nbt(doc);
    REQUIRE(wire.ok());
    auto parsed = mmep::nbt::parse_nbt_raw(wire.value());
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value() == doc);
}
