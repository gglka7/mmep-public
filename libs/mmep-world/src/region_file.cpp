// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/region_file.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>

namespace mmep::world {
namespace {

constexpr std::size_t kSectorBytes = 4096;
constexpr std::size_t kHeaderBytes = 8192;
constexpr std::size_t kMaxExternalMccBytes = 64ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxUncompressedChunkBytes = 128ULL * 1024ULL * 1024ULL;

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24U) | (static_cast<std::uint32_t>(p[1]) << 16U) |
           (static_cast<std::uint32_t>(p[2]) << 8U)  |  static_cast<std::uint32_t>(p[3]);
}

void write_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

io::Result<std::vector<std::uint8_t>> decompress_chunk_bytes(std::uint8_t base_comp, std::span<const std::uint8_t> in) {
    switch (base_comp) {
        case kChunkCompGzip:         return io::gzip_decompress(in, kMaxUncompressedChunkBytes);
        case kChunkCompZlib:         return io::zlib_decompress(in, kMaxUncompressedChunkBytes);
        case kChunkCompUncompressed:
            if (in.size() > kMaxUncompressedChunkBytes) {
                return io::make_error("Uncompressed chunk exceeds safety limit");
            }
            return std::vector<std::uint8_t>(in.begin(), in.end());
        case kChunkCompLz4:          return io::lz4_java_decompress(in, kMaxUncompressedChunkBytes);
        default: return io::make_error("Unsupported chunk compression ID: " + std::to_string(base_comp));
    }
}

io::Result<std::vector<std::uint8_t>> compress_chunk_bytes(std::uint8_t base_comp, std::span<const std::uint8_t> in) {
    switch (base_comp) {
        case kChunkCompGzip:         return io::gzip_compress(in);
        case kChunkCompZlib:         return io::zlib_compress(in);
        case kChunkCompUncompressed: return std::vector<std::uint8_t>(in.begin(), in.end());
        case kChunkCompLz4:          return io::lz4_java_compress(in);
        default: return io::make_error("Unsupported chunk compression ID for write: " + std::to_string(base_comp));
    }
}

io::Result<bool> write_file_atomic(const std::filesystem::path& target, std::span<const std::uint8_t> data) {
    return io::write_file_atomic_durable(target, data);
}

} // namespace

std::filesystem::path external_mcc_path(const std::filesystem::path& region_path, RegionPos rpos, int lcx, int lcz) {
    const std::int32_t wcx = rpos.x * 32 + (lcx & 31);
    const std::int32_t wcz = rpos.z * 32 + (lcz & 31);
    return region_path.parent_path() / ("c." + std::to_string(wcx) + "." + std::to_string(wcz) + ".mcc");
}

std::optional<RegionPos> parse_region_filename(const std::filesystem::path& path) {
    const std::string name = io::path_to_utf8(path.filename());
    if (!name.starts_with("r.") || !name.ends_with(".mca")) return std::nullopt;
    const std::string_view mid(name.data() + 2, name.size() - 6);
    const auto dot = mid.find('.');
    if (dot == std::string_view::npos) return std::nullopt;
    const auto sx = mid.substr(0, dot), sz = mid.substr(dot + 1);
    std::int32_t rx = 0, rz = 0;
    const auto r1 = std::from_chars(sx.data(), sx.data() + sx.size(), rx);
    const auto r2 = std::from_chars(sz.data(), sz.data() + sz.size(), rz);
    if (r1.ec != std::errc{} || r1.ptr != sx.data() + sx.size() ||
        r2.ec != std::errc{} || r2.ptr != sz.data() + sz.size()) return std::nullopt;
    // Guard against signed 32-bit overflow in rx*32, cx*16, and chunk-span arithmetic (±536M blocks = 16x MC limit).
    constexpr std::int64_t kMaxSafeRegionCoord = 1'048'576;
    if (std::llabs(static_cast<std::int64_t>(rx)) > kMaxSafeRegionCoord ||
        std::llabs(static_cast<std::int64_t>(rz)) > kMaxSafeRegionCoord) {
        return std::nullopt;
    }
    return RegionPos{rx, rz};
}

std::vector<RegionFileEntry> list_region_files(const std::filesystem::path& region_dir) {
    std::vector<RegionFileEntry> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(region_dir, ec) || ec) {
        return out;
    }
    for (const auto& entry : std::filesystem::directory_iterator(region_dir, ec)) {
        if (ec) {
            break;
        }
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) {
            continue;
        }
        if (const auto rpos = parse_region_filename(entry.path())) {
            out.push_back(RegionFileEntry{*rpos, entry.path()});
        }
    }
    std::sort(out.begin(), out.end(), [](const RegionFileEntry& a, const RegionFileEntry& b) {
        return a.pos < b.pos;
    });
    return out;
}

io::Result<std::vector<RegionChunkKey>> list_region_chunks(const std::filesystem::path& region_path) {
    std::error_code ec;
    const auto fsize = std::filesystem::file_size(region_path, ec);
    if (ec) {
        return io::make_error("Failed to stat region file: " + io::path_to_utf8(region_path));
    }
    if (fsize < kHeaderBytes) {
        return io::make_error("Region file < 8 KiB");
    }

    std::ifstream in(region_path, std::ios::binary);
    if (!in) {
        return io::make_error("Failed to open region file: " + io::path_to_utf8(region_path));
    }
    std::array<std::uint8_t, kSectorBytes> loc_table{};
    in.read(reinterpret_cast<char*>(loc_table.data()), static_cast<std::streamsize>(loc_table.size()));
    if (!in || in.gcount() != static_cast<std::streamsize>(loc_table.size())) {
        return io::make_error("Failed to read 4 KiB region header");
    }

    std::vector<RegionChunkKey> keys;
    keys.reserve(256);
    for (int cz = 0; cz < 32; ++cz) {
        for (int cx = 0; cx < 32; ++cx) {
            const std::uint32_t loc = read_be32(loc_table.data() + static_cast<std::size_t>(cx + cz * 32) * 4);
            if ((loc >> 8U) >= 2 && (loc & 0xFFU) > 0) keys.push_back({cx, cz});
        }
    }
    return keys;
}

io::Result<bool> RegionFileReader::open(const std::filesystem::path& region_path, RegionPos rpos) {
    close();
    std::error_code ec;
    const auto fsize = std::filesystem::file_size(region_path, ec);
    if (ec) {
        return io::make_error("Failed to stat region file: " + io::path_to_utf8(region_path));
    }
    if (fsize < kHeaderBytes) {
        return io::make_error("Region file < 8 KiB");
    }
    stream_.open(region_path, std::ios::binary);
    if (!stream_) {
        return io::make_error("Failed to open region file: " + io::path_to_utf8(region_path));
    }
    stream_.read(reinterpret_cast<char*>(header_.data()), static_cast<std::streamsize>(header_.size()));
    if (!stream_ || stream_.gcount() != static_cast<std::streamsize>(header_.size())) {
        close();
        return io::make_error("Failed to read 8 KiB region header");
    }
    region_path_ = region_path;
    region_pos_ = rpos;
    file_size_ = fsize;
    opened_ = true;
    return true;
}

void RegionFileReader::close() noexcept {
    if (stream_.is_open()) {
        stream_.close();
    }
    file_size_ = 0;
    opened_ = false;
}

io::Result<std::optional<RawChunkPayload>> RegionFileReader::read_chunk(int lcx, int lcz) {
    if (!opened_) {
        return io::make_error("RegionFileReader is not open");
    }
    if (lcx < 0 || lcx >= 32 || lcz < 0 || lcz >= 32) {
        return io::make_error("Chunk coords out of [0..31]");
    }
    const std::size_t slot = static_cast<std::size_t>(lcx + lcz * 32);
    const std::uint32_t loc = read_be32(header_.data() + slot * 4);
    const std::uint32_t ts = read_be32(header_.data() + kSectorBytes + slot * 4);
    if ((loc >> 8U) < 2 || (loc & 0xFFU) == 0) {
        return std::optional<RawChunkPayload>{std::nullopt};
    }
    const std::uint64_t off = static_cast<std::uint64_t>(loc >> 8U) * kSectorBytes;
    if (off + 5 > file_size_) {
        return io::make_error("Chunk sector points past EOF");
    }
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(off), std::ios::beg);
    if (!stream_) {
        return io::make_error("Failed to seek to chunk sector");
    }
    std::array<std::uint8_t, 5> chdr{};
    stream_.read(reinterpret_cast<char*>(chdr.data()), 5);
    if (!stream_ || stream_.gcount() != 5) {
        return io::make_error("Failed to read chunk length header");
    }
    const std::uint32_t plen = read_be32(chdr.data());
    const std::uint8_t raw_c = chdr[4];
    const std::uint8_t base_c = raw_c & static_cast<std::uint8_t>(~kChunkCompExternalFlag);

    if ((raw_c & kChunkCompExternalFlag) != 0) {
        const auto mcc = external_mcc_path(region_path_, region_pos_, lcx, lcz);
        auto mcc_bytes = io::read_file_bytes(mcc, kMaxExternalMccBytes);
        if (!mcc_bytes) return io::make_error("Missing or oversized external .mcc: " + io::path_to_utf8(mcc));
        auto dec = decompress_chunk_bytes(base_c, mcc_bytes.value());
        if (!dec) return dec.error();
        return std::optional<RawChunkPayload>(RawChunkPayload{base_c, ts, std::move(dec.value())});
    }
    if (plen < 1 || off + 4ULL + static_cast<std::uint64_t>(plen) > file_size_) {
        return io::make_error("Truncated chunk payload");
    }
    if (plen - 1 > kMaxExternalMccBytes) {
        return io::make_error("Inline chunk compressed payload exceeds safety limit");
    }
    std::vector<std::uint8_t> comp_buf(static_cast<std::size_t>(plen - 1));
    if (!comp_buf.empty()) {
        stream_.read(reinterpret_cast<char*>(comp_buf.data()), static_cast<std::streamsize>(comp_buf.size()));
        if (!stream_ || stream_.gcount() != static_cast<std::streamsize>(comp_buf.size())) {
            return io::make_error("Truncated chunk payload read");
        }
    }
    auto dec = decompress_chunk_bytes(base_c, comp_buf);
    if (!dec) return dec.error();
    return std::optional<RawChunkPayload>(RawChunkPayload{base_c, ts, std::move(dec.value())});
}

io::Result<std::optional<RawChunkPayload>> read_region_chunk(
    const std::filesystem::path& region_path, RegionPos rpos, int lcx, int lcz) {
    RegionFileReader reader;
    auto opened = reader.open(region_path, rpos);
    if (!opened) {
        return opened.error();
    }
    return reader.read_chunk(lcx, lcz);
}

io::Result<bool> write_region_chunks_atomic(
    const std::filesystem::path& region_path,
    RegionPos rpos,
    const std::map<RegionChunkKey, std::optional<RawChunkPayload>>& updates) {
    struct Slot {
        bool present = false;
        std::uint32_t ts = 0;
        std::uint8_t wire_c = 0;
        std::vector<std::uint8_t> comp_inline;
    };
    std::array<Slot, 1024> slots{};

    std::error_code ec;
    if (std::filesystem::exists(region_path, ec) && !ec) {
        auto existing = io::read_file_bytes(region_path);
        if (!existing) return existing.error();
        const auto& buf = existing.value();
        if (buf.size() < kHeaderBytes) return io::make_error("Corrupt existing region file");
        for (std::size_t s = 0; s < 1024; ++s) {
            const std::uint32_t loc = read_be32(buf.data() + s * 4);
            const std::uint32_t ts = read_be32(buf.data() + kSectorBytes + s * 4);
            if ((loc >> 8U) < 2 || (loc & 0xFFU) == 0) continue;
            const RegionChunkKey skey{static_cast<int>(s % 32), static_cast<int>(s / 32)};
            const bool will_overwrite = updates.contains(skey);
            const std::size_t off = static_cast<std::size_t>(loc >> 8U) * kSectorBytes;
            if (off + 5 > buf.size()) {
                if (will_overwrite) continue;
                return io::make_error(
                    "Corrupt region slot (" + std::to_string(skey.local_x) + "," +
                    std::to_string(skey.local_z) + ") points past EOF in " + io::path_to_utf8(region_path) +
                    " — refusing to silently drop untouched chunks");
            }
            const std::uint32_t plen = read_be32(buf.data() + off);
            const std::uint8_t raw_c = buf[off + 4];
            if (plen < 1 || off + 4 + static_cast<std::size_t>(plen) > buf.size()) {
                if (will_overwrite) continue;
                return io::make_error(
                    "Corrupt region slot (" + std::to_string(skey.local_x) + "," +
                    std::to_string(skey.local_z) + ") has truncated payload in " + io::path_to_utf8(region_path) +
                    " — refusing to silently drop untouched chunks");
            }
            slots[s].present = true;
            slots[s].ts = ts;
            slots[s].wire_c = raw_c;
            if ((raw_c & kChunkCompExternalFlag) == 0) {
                slots[s].comp_inline.assign(buf.data() + off + 5, buf.data() + off + 4 + plen);
            }
        }
    }

    const auto now_ts = static_cast<std::uint32_t>(std::time(nullptr));
    std::vector<std::filesystem::path> stale_mccs;
    std::vector<std::filesystem::path> newly_created_mccs;
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> backed_up_mccs;
    auto rollback_mccs = [&]() noexcept {
        for (auto it = backed_up_mccs.rbegin(); it != backed_up_mccs.rend(); ++it) {
            std::error_code rb_ec;
            std::filesystem::rename(it->second, it->first, rb_ec);
        }
        backed_up_mccs.clear();
        for (const auto& created : newly_created_mccs) {
            std::error_code rm_ec;
            std::filesystem::remove(created, rm_ec);
        }
        newly_created_mccs.clear();
    };
    auto commit_mcc_backups = [&]() noexcept {
        for (const auto& [orig, bak] : backed_up_mccs) {
            (void)orig;
            std::error_code rm_ec;
            std::filesystem::remove(bak, rm_ec);
        }
        backed_up_mccs.clear();
    };
    auto write_mcc_transactional = [&](const std::filesystem::path& mcc,
                                       std::span<const std::uint8_t> data) -> io::Result<bool> {
        std::error_code mec;
        const bool existed_before = std::filesystem::exists(mcc, mec) && !mec;
        if (existed_before) {
            // Preserve the previous .mcc so a later .mca write failure can roll it back cleanly.
            const bool already_backed = std::any_of(
                backed_up_mccs.begin(), backed_up_mccs.end(),
                [&](const auto& p) { return p.first == mcc; });
            if (!already_backed) {
                auto bak = mcc;
                bak += ".mmep.orig";
                std::filesystem::copy_file(
                    mcc, bak, std::filesystem::copy_options::overwrite_existing, mec);
                if (mec) {
                    return io::make_error("Failed backing up existing .mcc before overwrite: " + mec.message());
                }
                backed_up_mccs.emplace_back(mcc, std::move(bak));
            }
        }
        auto mw = write_file_atomic(mcc, data);
        if (!mw) {
            return mw.error();
        }
        if (!existed_before) {
            newly_created_mccs.push_back(mcc);
        }
        return true;
    };

    for (const auto& [key, payload_opt] : updates) {
        if (key.local_x < 0 || key.local_x >= 32 || key.local_z < 0 || key.local_z >= 32) {
            rollback_mccs();
            return io::make_error("Update chunk coords out of [0..31]");
        }
        const std::size_t s = static_cast<std::size_t>(key.local_x + key.local_z * 32);
        const auto mcc = external_mcc_path(region_path, rpos, key.local_x, key.local_z);
        const bool was_ext = slots[s].present && ((slots[s].wire_c & kChunkCompExternalFlag) != 0);

        if (!payload_opt.has_value()) {
            slots[s] = Slot{};
            if (was_ext) stale_mccs.push_back(mcc);
            continue;
        }
        const auto& p = *payload_opt;
        const std::uint8_t base_c = p.compression_id & static_cast<std::uint8_t>(~kChunkCompExternalFlag);
        auto comp = compress_chunk_bytes(base_c, p.uncompressed_nbt);
        if (!comp) {
            rollback_mccs();
            return comp.error();
        }

        Slot sc;
        sc.present = true;
        sc.ts = (p.timestamp != 0) ? p.timestamp : now_ts;
        if (comp.value().size() > kMaxInlineChunkCompressedBytes) {
            auto mw = write_mcc_transactional(mcc, comp.value());
            if (!mw) {
                rollback_mccs();
                return mw.error();
            }
            sc.wire_c = static_cast<std::uint8_t>(base_c | kChunkCompExternalFlag);
        } else {
            sc.wire_c = base_c;
            sc.comp_inline = std::move(comp.value());
            if (was_ext) stale_mccs.push_back(mcc);
        }
        slots[s] = std::move(sc);
    }

    // Spill any untouched oversized inline chunks (>255 sectors) to external .mcc files
    // so the 8-bit sector count in the .mca location header can NEVER overflow and corrupt offsets.
    for (std::size_t s = 0; s < 1024; ++s) {
        if (!slots[s].present) continue;
        if ((slots[s].wire_c & kChunkCompExternalFlag) != 0) continue;
        if (slots[s].comp_inline.size() > kMaxInlineChunkCompressedBytes) {
            const int lx = static_cast<int>(s % 32);
            const int lz = static_cast<int>(s / 32);
            const auto mcc = external_mcc_path(region_path, rpos, lx, lz);
            auto mw = write_mcc_transactional(mcc, slots[s].comp_inline);
            if (!mw) {
                rollback_mccs();
                return mw.error();
            }
            slots[s].wire_c = static_cast<std::uint8_t>(slots[s].wire_c | kChunkCompExternalFlag);
            slots[s].comp_inline.clear();
        }
    }

    std::vector<std::uint8_t> out(kHeaderBytes, 0);
    std::uint32_t next_sector = 2;
    for (std::size_t s = 0; s < 1024; ++s) {
        if (!slots[s].present) continue;
        const std::size_t total = 5 + slots[s].comp_inline.size();
        const std::size_t sectors_sz = (total + kSectorBytes - 1) / kSectorBytes;
        if (sectors_sz == 0 || sectors_sz > 255U) {
            rollback_mccs();
            return io::make_error("Chunk slot sector count exceeds Anvil 255-sector inline limit");
        }
        if (next_sector > 0x00FFFFFFU) {
            rollback_mccs();
            return io::make_error("Region file exceeds 24-bit Anvil sector offset limit");
        }
        const auto sectors = static_cast<std::uint32_t>(sectors_sz);
        write_be32(out.data() + s * 4, (next_sector << 8U) | sectors);
        write_be32(out.data() + kSectorBytes + s * 4, slots[s].ts);

        const std::size_t pos = static_cast<std::size_t>(next_sector) * kSectorBytes;
        out.resize(pos + static_cast<std::size_t>(sectors) * kSectorBytes, 0);
        write_be32(out.data() + pos, static_cast<std::uint32_t>(1 + slots[s].comp_inline.size()));
        out[pos + 4] = slots[s].wire_c;
        if (!slots[s].comp_inline.empty()) {
            std::memcpy(out.data() + pos + 5, slots[s].comp_inline.data(), slots[s].comp_inline.size());
        }
        next_sector += sectors;
    }

    auto wr = write_file_atomic(region_path, out);
    if (!wr) {
        rollback_mccs();
        return wr.error();
    }
    commit_mcc_backups();
    for (const auto& stale : stale_mccs) {
        std::error_code rm_ec;
        std::filesystem::remove(stale, rm_ec);
    }
    return true;
}

} // namespace mmep::world
