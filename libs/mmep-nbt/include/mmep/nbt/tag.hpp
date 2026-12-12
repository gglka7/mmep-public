// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mmep::nbt {

enum class TagType : std::uint8_t {
    End       = 0,
    Byte      = 1,
    Short     = 2,
    Int       = 3,
    Long      = 4,
    Float     = 5,
    Double    = 6,
    ByteArray = 7,
    String    = 8,
    List      = 9,
    Compound  = 10,
    IntArray  = 11,
    LongArray = 12,
};

[[nodiscard]] constexpr bool is_valid_tag_type(std::uint8_t raw) noexcept {
    return raw <= static_cast<std::uint8_t>(TagType::LongArray);
}

[[nodiscard]] std::string_view tag_type_name(TagType type) noexcept;

struct NbtEnd {
    [[nodiscard]] friend bool operator==(const NbtEnd&, const NbtEnd&) noexcept = default;
};

struct NbtList;
struct NbtCompound;

// Value-semantic deep-copying heap wrapper so NbtTag works cleanly on GCC, Clang, and MSVC.
template <typename T>
class Box {
public:
    Box();
    explicit Box(T value);
    Box(const Box& other);
    Box(Box&& other) noexcept;
    Box& operator=(const Box& other);
    Box& operator=(Box&& other) noexcept;
    ~Box();

    [[nodiscard]] T& operator*() noexcept;
    [[nodiscard]] const T& operator*() const noexcept;
    [[nodiscard]] T* operator->() noexcept;
    [[nodiscard]] const T* operator->() const noexcept;

    [[nodiscard]] friend bool operator==(const Box& a, const Box& b) {
        if (a.ptr_ == b.ptr_) return true;
        if (!a.ptr_ || !b.ptr_) return false;
        return *a.ptr_ == *b.ptr_;
    }

private:
    std::unique_ptr<T> ptr_;
};

using ByteArray = std::vector<std::int8_t>;
using IntArray  = std::vector<std::int32_t>;
using LongArray = std::vector<std::int64_t>;

struct NbtTag {
    using Storage = std::variant<
        NbtEnd,
        std::int8_t,
        std::int16_t,
        std::int32_t,
        std::int64_t,
        float,
        double,
        ByteArray,
        std::string,
        Box<NbtList>,
        Box<NbtCompound>,
        IntArray,
        LongArray
    >;

    Storage data;

    NbtTag();
    ~NbtTag();
    NbtTag(const NbtTag&);
    NbtTag(NbtTag&&) noexcept;
    NbtTag& operator=(const NbtTag&);
    NbtTag& operator=(NbtTag&&) noexcept;

    explicit NbtTag(std::int8_t v);
    explicit NbtTag(std::int16_t v);
    explicit NbtTag(std::int32_t v);
    explicit NbtTag(std::int64_t v);
    explicit NbtTag(float v);
    explicit NbtTag(double v);
    explicit NbtTag(ByteArray v);
    explicit NbtTag(std::string v);
    explicit NbtTag(NbtList v);
    explicit NbtTag(NbtCompound v);
    explicit NbtTag(IntArray v);
    explicit NbtTag(LongArray v);

    [[nodiscard]] TagType type() const noexcept;

    [[nodiscard]] std::optional<std::int8_t> as_byte() const noexcept;
    [[nodiscard]] std::optional<std::int16_t> as_short() const noexcept;
    [[nodiscard]] std::optional<std::int32_t> as_int() const noexcept;
    [[nodiscard]] std::optional<std::int64_t> as_long() const noexcept;
    [[nodiscard]] std::optional<float> as_float() const noexcept;
    [[nodiscard]] std::optional<double> as_double() const noexcept;
    [[nodiscard]] const ByteArray* as_byte_array() const noexcept;
    [[nodiscard]] const std::string* as_string() const noexcept;
    [[nodiscard]] const NbtList* as_list() const noexcept;
    [[nodiscard]] NbtList* as_list() noexcept;
    [[nodiscard]] const NbtCompound* as_compound() const noexcept;
    [[nodiscard]] NbtCompound* as_compound() noexcept;
    [[nodiscard]] const IntArray* as_int_array() const noexcept;
    [[nodiscard]] const LongArray* as_long_array() const noexcept;

    [[nodiscard]] friend bool operator==(const NbtTag& a, const NbtTag& b);
};

struct NbtList {
    TagType element_type = TagType::End;
    std::vector<NbtTag> items;

    [[nodiscard]] std::size_t size() const noexcept { return items.size(); }
    [[nodiscard]] bool empty() const noexcept { return items.empty(); }

    [[nodiscard]] friend bool operator==(const NbtList& a, const NbtList& b);
};

struct NbtCompound {
    using Map = std::map<std::string, NbtTag, std::less<>>;
    Map entries;

    [[nodiscard]] std::size_t size() const noexcept { return entries.size(); }
    [[nodiscard]] bool empty() const noexcept { return entries.empty(); }
    [[nodiscard]] bool contains(std::string_view key) const noexcept {
        return entries.find(key) != entries.end();
    }

    [[nodiscard]] const NbtTag* get(std::string_view key) const noexcept {
        auto it = entries.find(key);
        return (it != entries.end()) ? &it->second : nullptr;
    }

    [[nodiscard]] NbtTag* get(std::string_view key) noexcept {
        auto it = entries.find(key);
        return (it != entries.end()) ? &it->second : nullptr;
    }

    void set(std::string key, NbtTag value) {
        entries.insert_or_assign(std::move(key), std::move(value));
    }

    [[nodiscard]] std::optional<std::int8_t> get_byte(std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::int16_t> get_short(std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::int32_t> get_int(std::string_view key) const noexcept;
    [[nodiscard]] std::optional<std::int64_t> get_long(std::string_view key) const noexcept;
    [[nodiscard]] const std::string* get_string(std::string_view key) const noexcept;
    [[nodiscard]] const NbtList* get_list(std::string_view key) const noexcept;
    [[nodiscard]] const NbtCompound* get_compound(std::string_view key) const noexcept;

    [[nodiscard]] friend bool operator==(const NbtCompound& a, const NbtCompound& b);
};

struct NamedTag {
    std::string name;
    NbtTag tag;

    [[nodiscard]] friend bool operator==(const NamedTag& a, const NamedTag& b) = default;
};

} // namespace mmep::nbt
