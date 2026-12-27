// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/nbt_io.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"

#include <nlohmann/json.hpp>

#include <bit>
#include <cstring>
#include <limits>

namespace mmep::nbt {

std::string mutf8_to_utf8(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    const std::size_t n = in.size();
    std::size_t i = 0;

    while (i < n) {
        const auto b0 = static_cast<std::uint8_t>(in[i]);
        if (b0 < 0x80U) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        // Encoded NUL: 0xC0 0x80 -> 0x00
        if (b0 == 0xC0U && i + 1 < n && static_cast<std::uint8_t>(in[i + 1]) == 0x80U) {
            out.push_back('\0');
            i += 2;
            continue;
        }
        // Surrogate pair (6 bytes: ED A0..AF 80..BF ED B0..BF 80..BF) -> 4-byte UTF-8
        if (b0 == 0xEDU && i + 5 < n) {
            const auto b1 = static_cast<std::uint8_t>(in[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(in[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(in[i + 3]);
            const auto b4 = static_cast<std::uint8_t>(in[i + 4]);
            const auto b5 = static_cast<std::uint8_t>(in[i + 5]);
            if ((b1 & 0xF0U) == 0xA0U && (b2 & 0xC0U) == 0x80U &&
                b3 == 0xEDU && (b4 & 0xF0U) == 0xB0U && (b5 & 0xC0U) == 0x80U) {
                const std::uint32_t hi = 0xD800U | (static_cast<std::uint32_t>(b1 & 0x0FU) << 6U) |
                                         static_cast<std::uint32_t>(b2 & 0x3FU);
                const std::uint32_t lo = 0xDC00U | (static_cast<std::uint32_t>(b4 & 0x0FU) << 6U) |
                                         static_cast<std::uint32_t>(b5 & 0x3FU);
                const std::uint32_t cp = 0x10000U + (((hi - 0xD800U) << 10U) | (lo - 0xDC00U));
                out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
                out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
                i += 6;
                continue;
            }
        }
        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

std::string utf8_to_mutf8(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    const std::size_t n = in.size();
    std::size_t i = 0;

    while (i < n) {
        const auto b0 = static_cast<std::uint8_t>(in[i]);
        if (b0 == 0x00U) {
            out.push_back(static_cast<char>(0xC0U));
            out.push_back(static_cast<char>(0x80U));
            ++i;
            continue;
        }
        if ((b0 & 0xF8U) == 0xF0U && i + 3 < n) {
            const auto b1 = static_cast<std::uint8_t>(in[i + 1]);
            const auto b2 = static_cast<std::uint8_t>(in[i + 2]);
            const auto b3 = static_cast<std::uint8_t>(in[i + 3]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
                const std::uint32_t cp =
                    (static_cast<std::uint32_t>(b0 & 0x07U) << 18U) |
                    (static_cast<std::uint32_t>(b1 & 0x3FU) << 12U) |
                    (static_cast<std::uint32_t>(b2 & 0x3FU) << 6U) |
                    static_cast<std::uint32_t>(b3 & 0x3FU);
                if (cp >= 0x10000U && cp <= 0x10FFFFU) {
                    const std::uint32_t u = cp - 0x10000U;
                    const std::uint32_t hi = 0xD800U | (u >> 10U);
                    const std::uint32_t lo = 0xDC00U | (u & 0x3FFU);
                    out.push_back(static_cast<char>(0xEDU));
                    out.push_back(static_cast<char>(0x80U | ((hi >> 6U) & 0x3FU)));
                    out.push_back(static_cast<char>(0x80U | (hi & 0x3FU)));
                    out.push_back(static_cast<char>(0xEDU));
                    out.push_back(static_cast<char>(0x80U | ((lo >> 6U) & 0x3FU)));
                    out.push_back(static_cast<char>(0x80U | (lo & 0x3FU)));
                    i += 4;
                    continue;
                }
            }
        }
        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

namespace {

class Reader {
public:
    Reader(std::span<const std::uint8_t> buf, const ParseOptions& opts)
        : buf_(buf),
          max_depth_(opts.max_depth),
          max_total_tags_(opts.max_total_tags),
          max_total_alloc_bytes_(opts.max_total_alloc_bytes),
          chunk_geometry_only_(opts.chunk_geometry_only) {}

    [[nodiscard]] std::size_t remaining() const noexcept {
        return buf_.size() - pos_;
    }

    [[nodiscard]] io::Result<bool> account_tag() noexcept {
        ++total_tags_;
        if (max_total_tags_ > 0 && total_tags_ > max_total_tags_) {
            return io::make_error("NBT tag count exceeds max_total_tags limit");
        }
        return true;
    }

    [[nodiscard]] io::Result<bool> account_alloc(std::size_t bytes) noexcept {
        if (bytes > std::numeric_limits<std::size_t>::max() - total_alloc_bytes_) {
            return io::make_error("NBT allocated payload overflowed max_total_alloc_bytes limit");
        }
        total_alloc_bytes_ += bytes;
        if (max_total_alloc_bytes_ > 0 && total_alloc_bytes_ > max_total_alloc_bytes_) {
            return io::make_error("NBT allocated payload exceeds max_total_alloc_bytes limit");
        }
        return true;
    }

    [[nodiscard]] io::Result<bool> skip_bytes(std::size_t n) noexcept {
        if (remaining() < n) {
            return io::make_error("Unexpected EOF skipping NBT payload");
        }
        pos_ += n;
        return true;
    }

    [[nodiscard]] io::Result<bool> skip_string() {
        auto len_res = read_be16();
        if (!len_res) return len_res.error();
        return skip_bytes(len_res.value());
    }

    [[nodiscard]] io::Result<bool> skip_payload(TagType type, std::uint32_t depth) {
        if (depth > max_depth_) {
            return io::make_error("NBT nesting exceeds max_depth limit");
        }
        // Cap total skipped compound/list ops generously so malformed cyclic-length buffers cannot spin forever.
        if (++skipped_nodes_ > 20'000'000ULL) {
            return io::make_error("NBT skipped node count exceeds safety limit");
        }
        switch (type) {
            case TagType::End:    return true;
            case TagType::Byte:   return skip_bytes(1);
            case TagType::Short:  return skip_bytes(2);
            case TagType::Int:    return skip_bytes(4);
            case TagType::Long:   return skip_bytes(8);
            case TagType::Float:  return skip_bytes(4);
            case TagType::Double: return skip_bytes(8);
            case TagType::String: return skip_string();
            case TagType::ByteArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return true;
                return skip_bytes(static_cast<std::size_t>(len));
            }
            case TagType::IntArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return true;
                const auto count = static_cast<std::size_t>(len);
                if (count > remaining() / 4) return io::make_error("Truncated IntArray payload");
                pos_ += count * 4;
                return true;
            }
            case TagType::LongArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return true;
                const auto count = static_cast<std::size_t>(len);
                if (count > remaining() / 8) return io::make_error("Truncated LongArray payload");
                pos_ += count * 8;
                return true;
            }
            case TagType::List: {
                auto elem_raw = read_u8();
                if (!elem_raw) return elem_raw.error();
                if (!is_valid_tag_type(elem_raw.value())) {
                    return io::make_error("Invalid NBT List element TagType");
                }
                const auto elem_type = static_cast<TagType>(elem_raw.value());
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return true;
                if (elem_type == TagType::End) {
                    return io::make_error("Non-empty NBT List cannot have element_type TAG_End");
                }
                const auto count = static_cast<std::size_t>(len);
                // O(1) fast path for fixed-size primitive lists
                std::size_t fixed_elem = 0;
                switch (elem_type) {
                    case TagType::Byte:   fixed_elem = 1; break;
                    case TagType::Short:  fixed_elem = 2; break;
                    case TagType::Int:
                    case TagType::Float:  fixed_elem = 4; break;
                    case TagType::Long:
                    case TagType::Double: fixed_elem = 8; break;
                    default: break;
                }
                if (fixed_elem > 0) {
                    if (count > remaining() / fixed_elem) return io::make_error("Truncated NBT List payload");
                    pos_ += count * fixed_elem;
                    return true;
                }
                if (count > remaining()) return io::make_error("Truncated NBT List payload");
                for (std::size_t i = 0; i < count; ++i) {
                    auto sr = skip_payload(elem_type, depth + 1);
                    if (!sr) return sr;
                }
                return true;
            }
            case TagType::Compound: {
                while (true) {
                    auto child_raw = read_u8();
                    if (!child_raw) return child_raw.error();
                    if (!is_valid_tag_type(child_raw.value())) {
                        return io::make_error("Invalid NBT Compound child TagType");
                    }
                    const auto child_type = static_cast<TagType>(child_raw.value());
                    if (child_type == TagType::End) {
                        return true;
                    }
                    auto ks = skip_string();
                    if (!ks) return ks;
                    auto vs = skip_payload(child_type, depth + 1);
                    if (!vs) return vs;
                }
            }
        }
        return io::make_error("Unhandled NBT TagType");
    }

    static bool is_chunk_geometry_key(std::string_view key) noexcept {
        return key == "DataVersion" ||
               key == "xPos" ||
               key == "zPos" ||
               key == "yPos" ||
               key == "Status" ||
               key == "status" ||
               key == "TerrainPopulated" ||
               key == "sections" ||
               key == "Sections" ||
               key == "Level" ||
               key == "Biomes";
    }

    [[nodiscard]] io::Result<std::uint8_t> read_u8() {
        if (remaining() < 1) return io::make_error("Unexpected EOF reading u8");
        return buf_[pos_++];
    }

    [[nodiscard]] io::Result<std::uint16_t> read_be16() {
        if (remaining() < 2) return io::make_error("Unexpected EOF reading be16");
        const std::uint16_t v =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(buf_[pos_]) << 8U) |
                                       static_cast<std::uint16_t>(buf_[pos_ + 1]));
        pos_ += 2;
        return v;
    }

    [[nodiscard]] io::Result<std::uint32_t> read_be32() {
        if (remaining() < 4) return io::make_error("Unexpected EOF reading be32");
        const std::uint32_t v =
            (static_cast<std::uint32_t>(buf_[pos_]) << 24U) |
            (static_cast<std::uint32_t>(buf_[pos_ + 1]) << 16U) |
            (static_cast<std::uint32_t>(buf_[pos_ + 2]) << 8U) |
            static_cast<std::uint32_t>(buf_[pos_ + 3]);
        pos_ += 4;
        return v;
    }

    [[nodiscard]] io::Result<std::uint64_t> read_be64() {
        if (remaining() < 8) return io::make_error("Unexpected EOF reading be64");
        const std::uint64_t v =
            (static_cast<std::uint64_t>(buf_[pos_]) << 56U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 1]) << 48U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 2]) << 40U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 3]) << 32U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 4]) << 24U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 5]) << 16U) |
            (static_cast<std::uint64_t>(buf_[pos_ + 6]) << 8U) |
            static_cast<std::uint64_t>(buf_[pos_ + 7]);
        pos_ += 8;
        return v;
    }

    [[nodiscard]] io::Result<std::string> read_string() {
        auto len_res = read_be16();
        if (!len_res) return len_res.error();
        const std::size_t len = len_res.value();
        if (remaining() < len) {
            return io::make_error("Unexpected EOF reading NBT string");
        }
        const std::string_view raw_mutf8(reinterpret_cast<const char*>(buf_.data() + pos_), len);
        pos_ += len;
        return mutf8_to_utf8(raw_mutf8);
    }

    [[nodiscard]] io::Result<NbtTag> read_payload(TagType type, std::uint32_t depth) {
        if (depth > max_depth_) {
            return io::make_error("NBT nesting exceeds max_depth limit");
        }
        if (auto tc = account_tag(); !tc) {
            return tc.error();
        }

        switch (type) {
            case TagType::End:
                return NbtTag{};

            case TagType::Byte: {
                auto v = read_u8();
                if (!v) return v.error();
                return NbtTag(static_cast<std::int8_t>(v.value()));
            }
            case TagType::Short: {
                auto v = read_be16();
                if (!v) return v.error();
                return NbtTag(static_cast<std::int16_t>(v.value()));
            }
            case TagType::Int: {
                auto v = read_be32();
                if (!v) return v.error();
                return NbtTag(static_cast<std::int32_t>(v.value()));
            }
            case TagType::Long: {
                auto v = read_be64();
                if (!v) return v.error();
                return NbtTag(static_cast<std::int64_t>(v.value()));
            }
            case TagType::Float: {
                auto v = read_be32();
                if (!v) return v.error();
                return NbtTag(std::bit_cast<float>(v.value()));
            }
            case TagType::Double: {
                auto v = read_be64();
                if (!v) return v.error();
                return NbtTag(std::bit_cast<double>(v.value()));
            }
            case TagType::ByteArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return NbtTag(ByteArray{});
                const auto count = static_cast<std::size_t>(len);
                if (remaining() < count) return io::make_error("Truncated ByteArray payload");
                if (auto ac = account_alloc(count); !ac) return ac.error();
                ByteArray arr(count);
                std::memcpy(arr.data(), buf_.data() + pos_, count);
                pos_ += count;
                return NbtTag(std::move(arr));
            }
            case TagType::String: {
                auto s = read_string();
                if (!s) return s.error();
                if (auto ac = account_alloc(s.value().size() + sizeof(std::string)); !ac) return ac.error();
                return NbtTag(std::move(s.value()));
            }
            case TagType::List: {
                auto elem_raw = read_u8();
                if (!elem_raw) return elem_raw.error();
                if (!is_valid_tag_type(elem_raw.value())) {
                    return io::make_error("Invalid NBT List element TagType");
                }
                const auto elem_type = static_cast<TagType>(elem_raw.value());

                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());

                NbtList list;
                list.element_type = elem_type;
                if (len <= 0) {
                    return NbtTag(std::move(list));
                }
                if (elem_type == TagType::End) {
                    return io::make_error("Non-empty NBT List cannot have element_type TAG_End");
                }
                const auto count = static_cast<std::size_t>(len);
                if (count > remaining()) {
                    return io::make_error("Truncated NBT List payload");
                }
                if (max_total_tags_ > 0 &&
                    (count > max_total_tags_ || total_tags_ > max_total_tags_ ||
                     count > (max_total_tags_ - total_tags_))) {
                    return io::make_error("NBT List length exceeds max_total_tags limit");
                }
                if (max_total_alloc_bytes_ > 0 && count > (max_total_alloc_bytes_ / sizeof(NbtTag))) {
                    return io::make_error("NBT List allocation exceeds max_total_alloc_bytes limit");
                }
                if (count > std::numeric_limits<std::size_t>::max() / sizeof(NbtTag)) {
                    return io::make_error("NBT List allocation size overflow");
                }
                if (auto ac = account_alloc(count * sizeof(NbtTag)); !ac) {
                    return ac.error();
                }
                list.items.reserve(std::min<std::size_t>(count, 4096ULL));
                for (std::size_t i = 0; i < count; ++i) {
                    auto item = read_payload(elem_type, depth + 1);
                    if (!item) return item.error();
                    list.items.push_back(std::move(item.value()));
                }
                return NbtTag(std::move(list));
            }
            case TagType::Compound: {
                NbtCompound comp;
                while (true) {
                    auto child_raw = read_u8();
                    if (!child_raw) return child_raw.error();
                    if (!is_valid_tag_type(child_raw.value())) {
                        return io::make_error("Invalid NBT Compound child TagType");
                    }
                    const auto child_type = static_cast<TagType>(child_raw.value());
                    if (child_type == TagType::End) {
                        break;
                    }
                    auto key = read_string();
                    if (!key) return key.error();
                    const bool filter_this_level =
                        chunk_geometry_only_ &&
                        (depth == 0 || (depth == 1 && inside_level_));
                    if (filter_this_level && !is_chunk_geometry_key(key.value())) {
                        auto sk = skip_payload(child_type, depth + 1);
                        if (!sk) return sk.error();
                        continue;
                    }
                    if (auto ac = account_alloc(
                            key.value().size() + sizeof(std::string) + sizeof(NbtTag) + 32ULL);
                        !ac) {
                        return ac.error();
                    }
                    const bool enter_level =
                        chunk_geometry_only_ && depth == 0 &&
                        child_type == TagType::Compound && key.value() == "Level";
                    if (enter_level) inside_level_ = true;
                    auto val = read_payload(child_type, depth + 1);
                    if (enter_level) inside_level_ = false;
                    if (!val) return val.error();
                    comp.set(std::move(key.value()), std::move(val.value()));
                }
                return NbtTag(std::move(comp));
            }
            case TagType::IntArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return NbtTag(IntArray{});
                const auto count = static_cast<std::size_t>(len);
                if (count > remaining() / 4) return io::make_error("Truncated IntArray payload");
                if (auto ac = account_alloc(count * 4); !ac) return ac.error();
                IntArray arr(count);
                for (std::size_t i = 0; i < count; ++i) {
                    auto v = read_be32();
                    if (!v) return v.error();
                    arr[i] = static_cast<std::int32_t>(v.value());
                }
                return NbtTag(std::move(arr));
            }
            case TagType::LongArray: {
                auto len_u = read_be32();
                if (!len_u) return len_u.error();
                const auto len = static_cast<std::int32_t>(len_u.value());
                if (len <= 0) return NbtTag(LongArray{});
                const auto count = static_cast<std::size_t>(len);
                if (count > remaining() / 8) return io::make_error("Truncated LongArray payload");
                if (auto ac = account_alloc(count * 8); !ac) return ac.error();
                LongArray arr(count);
                for (std::size_t i = 0; i < count; ++i) {
                    auto v = read_be64();
                    if (!v) return v.error();
                    arr[i] = static_cast<std::int64_t>(v.value());
                }
                return NbtTag(std::move(arr));
            }
        }
        return io::make_error("Unhandled NBT TagType");
    }

private:
    std::span<const std::uint8_t> buf_;
    std::size_t pos_ = 0;
    std::uint32_t max_depth_ = 512;
    std::size_t max_total_tags_ = 2'000'000ULL;
    std::size_t max_total_alloc_bytes_ = 128ULL * 1024ULL * 1024ULL;
    std::size_t total_tags_ = 0;
    std::size_t total_alloc_bytes_ = 0;
    std::size_t skipped_nodes_ = 0;
    bool chunk_geometry_only_ = false;
    bool inside_level_ = false;
};

class Writer {
public:
    std::vector<std::uint8_t> out;

    void write_u8(std::uint8_t v) { out.push_back(v); }

    void write_be16(std::uint16_t v) {
        out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    }

    void write_be32(std::uint32_t v) {
        out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    }

    void write_be64(std::uint64_t v) {
        out.push_back(static_cast<std::uint8_t>((v >> 56U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 48U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 40U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 32U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
        out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    }

    io::Result<bool> write_string(std::string_view s) {
        const std::string encoded = utf8_to_mutf8(s);
        if (encoded.size() > std::numeric_limits<std::uint16_t>::max()) {
            return io::make_error("NBT MUTF-8 string exceeds 65535 bytes");
        }
        write_be16(static_cast<std::uint16_t>(encoded.size()));
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(encoded.data());
        out.insert(out.end(), bytes, bytes + encoded.size());
        return true;
    }

    io::Result<bool> write_payload(const NbtTag& tag, std::uint32_t depth) {
        if (depth > 512) {
            return io::make_error("NBT serialization exceeds max depth (512)");
        }
        switch (tag.type()) {
            case TagType::End:
                return true;
            case TagType::Byte:
                write_u8(static_cast<std::uint8_t>(*tag.as_byte()));
                return true;
            case TagType::Short:
                write_be16(static_cast<std::uint16_t>(*tag.as_short()));
                return true;
            case TagType::Int:
                write_be32(static_cast<std::uint32_t>(*tag.as_int()));
                return true;
            case TagType::Long:
                write_be64(static_cast<std::uint64_t>(*tag.as_long()));
                return true;
            case TagType::Float:
                write_be32(std::bit_cast<std::uint32_t>(*tag.as_float()));
                return true;
            case TagType::Double:
                write_be64(std::bit_cast<std::uint64_t>(*tag.as_double()));
                return true;
            case TagType::ByteArray: {
                const auto& arr = *tag.as_byte_array();
                if (arr.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
                    return io::make_error("ByteArray exceeds INT32_MAX");
                }
                write_be32(static_cast<std::uint32_t>(arr.size()));
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(arr.data());
                out.insert(out.end(), bytes, bytes + arr.size());
                return true;
            }
            case TagType::String:
                return write_string(*tag.as_string());
            case TagType::List: {
                const auto& list = *tag.as_list();
                if (list.items.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
                    return io::make_error("NBT List exceeds INT32_MAX");
                }
                const TagType elem_type = list.items.empty() ? list.element_type : list.items.front().type();
                if (!list.items.empty() && elem_type == TagType::End) {
                    return io::make_error("Non-empty NBT List cannot have TAG_End element type");
                }
                write_u8(static_cast<std::uint8_t>(elem_type));
                write_be32(static_cast<std::uint32_t>(list.items.size()));
                for (const auto& item : list.items) {
                    if (item.type() != elem_type) {
                        return io::make_error("Heterogeneous NBT List element type mismatch");
                    }
                    auto r = write_payload(item, depth + 1);
                    if (!r) return r;
                }
                return true;
            }
            case TagType::Compound: {
                const auto& comp = *tag.as_compound();
                for (const auto& [key, val] : comp.entries) {
                    if (val.type() == TagType::End) {
                        return io::make_error("Compound cannot contain TAG_End entry: " + key);
                    }
                    write_u8(static_cast<std::uint8_t>(val.type()));
                    auto ks = write_string(key);
                    if (!ks) return ks;
                    auto vs = write_payload(val, depth + 1);
                    if (!vs) return vs;
                }
                write_u8(static_cast<std::uint8_t>(TagType::End));
                return true;
            }
            case TagType::IntArray: {
                const auto& arr = *tag.as_int_array();
                if (arr.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
                    return io::make_error("IntArray exceeds INT32_MAX");
                }
                write_be32(static_cast<std::uint32_t>(arr.size()));
                for (std::int32_t v : arr) {
                    write_be32(static_cast<std::uint32_t>(v));
                }
                return true;
            }
            case TagType::LongArray: {
                const auto& arr = *tag.as_long_array();
                if (arr.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
                    return io::make_error("LongArray exceeds INT32_MAX");
                }
                write_be32(static_cast<std::uint32_t>(arr.size()));
                for (std::int64_t v : arr) {
                    write_be64(static_cast<std::uint64_t>(v));
                }
                return true;
            }
        }
        return io::make_error("Unknown NBT TagType during serialization");
    }
};

nlohmann::json tag_to_summary_json(
    const NbtTag& tag,
    std::uint32_t depth,
    std::uint32_t max_depth,
    std::size_t max_list_preview) {
    switch (tag.type()) {
        case TagType::End:       return nullptr;
        case TagType::Byte:      return *tag.as_byte();
        case TagType::Short:     return *tag.as_short();
        case TagType::Int:       return *tag.as_int();
        case TagType::Long:      return *tag.as_long();
        case TagType::Float:     return *tag.as_float();
        case TagType::Double:    return *tag.as_double();
        case TagType::String:    return *tag.as_string();
        case TagType::ByteArray:
            return "<ByteArray[" + std::to_string(tag.as_byte_array()->size()) + "]>";
        case TagType::IntArray:
            return "<IntArray[" + std::to_string(tag.as_int_array()->size()) + "]>";
        case TagType::LongArray:
            return "<LongArray[" + std::to_string(tag.as_long_array()->size()) + "]>";
        case TagType::List: {
            const auto& list = *tag.as_list();
            if (depth >= max_depth) {
                return "<List<" + std::string(tag_type_name(list.element_type)) + ">[" +
                       std::to_string(list.size()) + "]>";
            }
            nlohmann::json arr = nlohmann::json::array();
            const std::size_t shown = std::min(list.size(), max_list_preview);
            for (std::size_t i = 0; i < shown; ++i) {
                arr.push_back(tag_to_summary_json(list.items[i], depth + 1, max_depth, max_list_preview));
            }
            if (list.size() > shown) {
                arr.push_back("... +" + std::to_string(list.size() - shown) + " more");
            }
            return arr;
        }
        case TagType::Compound: {
            const auto& comp = *tag.as_compound();
            if (depth >= max_depth) {
                return "<Compound{" + std::to_string(comp.size()) + " keys}>";
            }
            nlohmann::json obj = nlohmann::json::object();
            for (const auto& [k, v] : comp.entries) {
                obj[k] = tag_to_summary_json(v, depth + 1, max_depth, max_list_preview);
            }
            return obj;
        }
    }
    return nullptr;
}

} // namespace

std::string_view compression_kind_name(CompressionKind kind) noexcept {
    switch (kind) {
        case CompressionKind::Uncompressed: return "uncompressed";
        case CompressionKind::Gzip:         return "gzip";
        case CompressionKind::Zlib:         return "zlib";
        case CompressionKind::Lz4Java:      return "lz4_java";
    }
    return "unknown";
}

CompressionKind detect_compression(std::span<const std::uint8_t> data) noexcept {
    if (data.size() >= 2 && data[0] == 0x1FU && data[1] == 0x8BU) {
        return CompressionKind::Gzip;
    }
    if (data.size() >= 8 && std::memcmp(data.data(), "LZ4Block", 8) == 0) {
        return CompressionKind::Lz4Java;
    }
    if (data.size() >= 2 && (data[0] & 0x0FU) == 0x08U && (data[0] >> 4U) <= 7U) {
        const std::uint16_t hdr =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) |
                                       static_cast<std::uint16_t>(data[1]));
        if (hdr % 31U == 0U) {
            return CompressionKind::Zlib;
        }
    }
    return CompressionKind::Uncompressed;
}

io::Result<NamedTag> parse_nbt_raw(std::span<const std::uint8_t> data, const ParseOptions& options) {
    if (data.empty()) {
        return io::make_error("Empty NBT buffer");
    }
    Reader reader(data, options);
    auto root_type_raw = reader.read_u8();
    if (!root_type_raw) return root_type_raw.error();

    if (!is_valid_tag_type(root_type_raw.value())) {
        return io::make_error("Invalid root NBT TagType");
    }
    const auto root_type = static_cast<TagType>(root_type_raw.value());
    if (root_type == TagType::End) {
        return NamedTag{{}, NbtTag{}};
    }

    std::string root_name;
    if (!options.nameless_root) {
        auto name_res = reader.read_string();
        if (!name_res) return name_res.error();
        root_name = std::move(name_res.value());
    }

    auto payload = reader.read_payload(root_type, 0);
    if (!payload) return payload.error();

    return NamedTag{std::move(root_name), std::move(payload.value())};
}

io::Result<NamedTag> parse_nbt_auto(
    std::span<const std::uint8_t> data,
    CompressionKind* detected_compression,
    const ParseOptions& options) {
    const CompressionKind kind = detect_compression(data);
    if (detected_compression != nullptr) {
        *detected_compression = kind;
    }

    switch (kind) {
        case CompressionKind::Uncompressed:
            return parse_nbt_raw(data, options);
        case CompressionKind::Gzip: {
            auto raw = io::gzip_decompress(data, options.max_decompressed_bytes);
            if (!raw) return raw.error();
            return parse_nbt_raw(raw.value(), options);
        }
        case CompressionKind::Zlib: {
            auto raw = io::zlib_decompress(data, options.max_decompressed_bytes);
            if (!raw) return raw.error();
            return parse_nbt_raw(raw.value(), options);
        }
        case CompressionKind::Lz4Java: {
            auto raw = io::lz4_java_decompress(data, options.max_decompressed_bytes);
            if (!raw) return raw.error();
            return parse_nbt_raw(raw.value(), options);
        }
    }
    return io::make_error("Unsupported NBT compression kind");
}

io::Result<NamedTag> read_nbt_file(
    const std::filesystem::path& path,
    CompressionKind* detected_compression,
    const ParseOptions& options) {
    auto bytes = io::read_file_bytes(path, options.max_decompressed_bytes);
    if (!bytes) return bytes.error();
    return parse_nbt_auto(bytes.value(), detected_compression, options);
}

io::Result<std::vector<std::uint8_t>> serialize_nbt(const NamedTag& root, const WriteOptions& options) {
    Writer writer;
    const TagType root_type = root.tag.type();
    writer.write_u8(static_cast<std::uint8_t>(root_type));
    if (root_type != TagType::End) {
        if (!options.nameless_root) {
            auto ns = writer.write_string(root.name);
            if (!ns) return ns.error();
        }
        auto ps = writer.write_payload(root.tag, 0);
        if (!ps) return ps.error();
    }

    switch (options.compression) {
        case CompressionKind::Uncompressed:
            return std::move(writer.out);
        case CompressionKind::Gzip:
            return io::gzip_compress(writer.out, options.compression_level);
        case CompressionKind::Zlib:
            return io::zlib_compress(writer.out, options.compression_level);
        case CompressionKind::Lz4Java:
            return io::lz4_java_compress(writer.out);
    }
    return io::make_error("Unsupported NBT compression option");
}

io::Result<std::string> summarize_to_json(
    const NamedTag& root,
    std::uint32_t max_depth,
    std::size_t max_list_preview) {
    nlohmann::json j = {
        {"root_name", root.name},
        {"root_type", tag_type_name(root.tag.type())},
        {"data", tag_to_summary_json(root.tag, 0, max_depth, max_list_preview)}
    };
    return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

} // namespace mmep::nbt
