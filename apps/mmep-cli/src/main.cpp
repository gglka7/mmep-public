// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/nbt/nbt_io.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string_view>

namespace {

void print_usage() {
    std::cout
        << "MMEP CLI v0.0.1\n"
        << "Usage:\n"
        << "  mmep-cli version\n"
        << "  mmep-cli inspect-jar <path-to-jar-or-zip>\n"
        << "  mmep-cli inspect-nbt <path-to-dat-schem-litematic> [max_depth]\n"
        << "  mmep-cli inspect-mca <path-to-region.mca> [local_cx local_cz]\n";
}

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24U) |
           (static_cast<std::uint32_t>(p[1]) << 16U) |
           (static_cast<std::uint32_t>(p[2]) << 8U) |
           static_cast<std::uint32_t>(p[3]);
}

int cmd_inspect_jar(const std::filesystem::path& path) {
    auto inspection = mmep::io::inspect_jar_file(path);
    if (!inspection) {
        spdlog::error("inspect-jar failed: {}", inspection.error().message);
        return 1;
    }
    auto sha1 = mmep::io::sha1_file_hex(path);
    auto sha512 = mmep::io::sha512_file_hex(path);

    const auto& info = inspection.value();
    nlohmann::json out = {
        {"path", path.filename().string()},
        {"kind", mmep::io::jar_kind_to_string(info.kind)},
        {"entry_count", info.entry_count},
        {"has_client_assets", info.has_client_assets},
        {"has_legacy_terrain_atlas", info.has_legacy_terrain_atlas},
        {"has_mojang_license_file", info.has_mojang_license_file},
        {"has_pack_mcmeta", info.has_pack_mcmeta}
    };
    if (info.minecraft_version) out["minecraft_version"] = *info.minecraft_version;
    if (info.world_version)     out["world_version"] = *info.world_version;
    if (info.series_id)         out["series_id"] = *info.series_id;
    if (info.mod_id)            out["mod_id"] = *info.mod_id;
    if (info.display_name)      out["display_name"] = *info.display_name;
    if (info.mod_version)       out["mod_version"] = *info.mod_version;
    if (sha1)                   out["sha1"] = sha1.value();
    if (sha512)                 out["sha512"] = sha512.value();

    std::cout << out.dump(2) << '\n';
    return 0;
}

int cmd_inspect_nbt(const std::filesystem::path& path, std::uint32_t max_depth) {
    mmep::nbt::CompressionKind comp = mmep::nbt::CompressionKind::Uncompressed;
    auto parsed = mmep::nbt::read_nbt_file(path, &comp);
    if (!parsed) {
        spdlog::error("inspect-nbt failed: {}", parsed.error().message);
        return 1;
    }
    auto json_str = mmep::nbt::summarize_to_json(parsed.value(), max_depth);
    if (!json_str) {
        spdlog::error("summarize failed: {}", json_str.error().message);
        return 1;
    }
    auto j = nlohmann::json::parse(json_str.value());
    j["file"] = path.filename().string();
    j["compression"] = mmep::nbt::compression_kind_name(comp);
    std::cout << j.dump(2) << '\n';
    return 0;
}

int cmd_inspect_mca(const std::filesystem::path& path, int target_cx, int target_cz) {
    auto bytes_res = mmep::io::read_file_bytes(path);
    if (!bytes_res) {
        spdlog::error("inspect-mca failed: {}", bytes_res.error().message);
        return 1;
    }
    const auto& buf = bytes_res.value();
    if (buf.size() < 8192) {
        spdlog::error("Region file smaller than 8 KiB header");
        return 1;
    }

    int present_chunks = 0;
    int gzip_count = 0, zlib_count = 0, raw_count = 0, lz4_count = 0, ext_count = 0, other_count = 0;
    int first_cx = -1, first_cz = -1;

    for (int cz = 0; cz < 32; ++cz) {
        for (int cx = 0; cx < 32; ++cx) {
            const std::size_t idx = static_cast<std::size_t>(cx + cz * 32) * 4;
            const std::uint32_t loc = read_be32(buf.data() + idx);
            const std::uint32_t sector_offset = loc >> 8U;
            const std::uint32_t sector_count = loc & 0xFFU;
            if (sector_offset < 2 || sector_count == 0) {
                continue;
            }
            const std::size_t byte_off = static_cast<std::size_t>(sector_offset) * 4096ULL;
            if (byte_off + 5 > buf.size()) {
                continue;
            }
            ++present_chunks;
            if (first_cx < 0) {
                first_cx = cx;
                first_cz = cz;
            }
            const std::uint8_t ctype = buf[byte_off + 4];
            if ((ctype & 0x80U) != 0U) {
                ++ext_count;
            } else if (ctype == 1) {
                ++gzip_count;
            } else if (ctype == 2) {
                ++zlib_count;
            } else if (ctype == 3) {
                ++raw_count;
            } else if (ctype == 4) {
                ++lz4_count;
            } else {
                ++other_count;
            }
        }
    }

    nlohmann::json out = {
        {"file", path.filename().string()},
        {"file_bytes", buf.size()},
        {"present_chunks", present_chunks},
        {"compression_stats", {
            {"gzip", gzip_count},
            {"zlib", zlib_count},
            {"uncompressed", raw_count},
            {"lz4", lz4_count},
            {"external_mcc", ext_count},
            {"other", other_count}
        }}
    };

    const int cx = (target_cx >= 0 && target_cx < 32) ? target_cx : first_cx;
    const int cz = (target_cz >= 0 && target_cz < 32) ? target_cz : first_cz;

    if (cx >= 0 && cz >= 0) {
        const std::size_t idx = static_cast<std::size_t>(cx + cz * 32) * 4;
        const std::uint32_t loc = read_be32(buf.data() + idx);
        const std::uint32_t sector_offset = loc >> 8U;
        const std::uint32_t sector_count = loc & 0xFFU;
        if (sector_offset >= 2 && sector_count > 0) {
            const std::size_t byte_off = static_cast<std::size_t>(sector_offset) * 4096ULL;
            if (byte_off + 5 <= buf.size()) {
                const std::uint32_t payload_len = read_be32(buf.data() + byte_off);
                const std::uint8_t ctype = buf[byte_off + 4];
                if (payload_len >= 1 && byte_off + 4 + payload_len <= buf.size()) {
                    const auto compressed = std::span<const std::uint8_t>(
                        buf.data() + byte_off + 5, payload_len - 1);
                    mmep::io::Result<std::vector<std::uint8_t>> raw = mmep::io::make_error("Unsupported chunk compression");
                    if (ctype == 1)      raw = mmep::io::gzip_decompress(compressed);
                    else if (ctype == 2) raw = mmep::io::zlib_decompress(compressed);
                    else if (ctype == 3) raw = std::vector<std::uint8_t>(compressed.begin(), compressed.end());
                    else if (ctype == 4) raw = mmep::io::lz4_java_decompress(compressed);

                    if (raw) {
                        auto parsed = mmep::nbt::parse_nbt_raw(raw.value());
                        if (parsed) {
                            nlohmann::json sample = {
                                {"local_x", cx},
                                {"local_z", cz},
                                {"compression_id", ctype},
                                {"decompressed_bytes", raw.value().size()}
                            };
                            if (const auto* root = parsed.value().tag.as_compound()) {
                                if (auto dv = root->get_int("DataVersion")) sample["DataVersion"] = *dv;
                                if (auto* st = root->get_string("Status"))  sample["Status"] = *st;
                                if (auto* secs = root->get_list("sections")) {
                                    sample["sections_count"] = secs->size();
                                } else if (auto* lvl = root->get_compound("Level")) {
                                    if (auto* lsecs = lvl->get_list("Sections")) {
                                        sample["legacy_sections_count"] = lsecs->size();
                                    }
                                }
                            }
                            out["sample_chunk"] = std::move(sample);
                        } else {
                            out["sample_chunk_error"] = parsed.error().message;
                        }
                    } else {
                        out["sample_chunk_error"] = raw.error().message;
                    }
                }
            }
        }
    }

    std::cout << out.dump(2) << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc <= 1 || std::string_view(argv[1]) == "version") {
        nlohmann::json info = {
            {"name", "MMEP"},
            {"version", "0.0.1"},
            {"io_backends", "libdeflate + lz4 + miniz"},
            {"nbt_ready", true}
        };
        std::cout << info.dump(2) << '\n';
        return 0;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "inspect-jar" && argc >= 3) {
        return cmd_inspect_jar(std::filesystem::path(argv[2]));
    }
    if (cmd == "inspect-nbt" && argc >= 3) {
        std::uint32_t depth = 6;
        if (argc >= 4) {
            std::string_view sv(argv[3]);
            std::from_chars(sv.data(), sv.data() + sv.size(), depth);
        }
        return cmd_inspect_nbt(std::filesystem::path(argv[2]), depth);
    }
    if (cmd == "inspect-mca" && argc >= 3) {
        int cx = -1, cz = -1;
        if (argc >= 5) {
            std::string_view sx(argv[3]), sz(argv[4]);
            std::from_chars(sx.data(), sx.data() + sx.size(), cx);
            std::from_chars(sz.data(), sz.data() + sz.size(), cz);
        }
        return cmd_inspect_mca(std::filesystem::path(argv[2]), cx, cz);
    }

    print_usage();
    return 1;
}
