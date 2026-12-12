// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/nbt/tag.hpp"

#include <bit>
#include <utility>

namespace mmep::nbt {

template <typename T>
Box<T>::Box() : ptr_(std::make_unique<T>()) {}

template <typename T>
Box<T>::Box(T value) : ptr_(std::make_unique<T>(std::move(value))) {}

template <typename T>
Box<T>::Box(const Box& other)
    : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}

template <typename T>
Box<T>::Box(Box&& other) noexcept = default;

template <typename T>
Box<T>& Box<T>::operator=(const Box& other) {
    if (this != &other) {
        ptr_ = other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr;
    }
    return *this;
}

template <typename T>
Box<T>& Box<T>::operator=(Box&& other) noexcept = default;

template <typename T>
Box<T>::~Box() = default;

template <typename T>
T& Box<T>::operator*() noexcept { return *ptr_; }

template <typename T>
const T& Box<T>::operator*() const noexcept { return *ptr_; }

template <typename T>
T* Box<T>::operator->() noexcept { return ptr_.get(); }

template <typename T>
const T* Box<T>::operator->() const noexcept { return ptr_.get(); }

template class Box<NbtList>;
template class Box<NbtCompound>;

std::string_view tag_type_name(TagType type) noexcept {
    switch (type) {
        case TagType::End:       return "End";
        case TagType::Byte:      return "Byte";
        case TagType::Short:     return "Short";
        case TagType::Int:       return "Int";
        case TagType::Long:      return "Long";
        case TagType::Float:     return "Float";
        case TagType::Double:    return "Double";
        case TagType::ByteArray: return "ByteArray";
        case TagType::String:    return "String";
        case TagType::List:      return "List";
        case TagType::Compound:  return "Compound";
        case TagType::IntArray:  return "IntArray";
        case TagType::LongArray: return "LongArray";
    }
    return "Unknown";
}

NbtTag::NbtTag() : data(NbtEnd{}) {}
NbtTag::~NbtTag() = default;
NbtTag::NbtTag(const NbtTag&) = default;
NbtTag::NbtTag(NbtTag&&) noexcept = default;
NbtTag& NbtTag::operator=(const NbtTag&) = default;
NbtTag& NbtTag::operator=(NbtTag&&) noexcept = default;

NbtTag::NbtTag(std::int8_t v)  : data(v) {}
NbtTag::NbtTag(std::int16_t v) : data(v) {}
NbtTag::NbtTag(std::int32_t v) : data(v) {}
NbtTag::NbtTag(std::int64_t v) : data(v) {}
NbtTag::NbtTag(float v)        : data(v) {}
NbtTag::NbtTag(double v)       : data(v) {}
NbtTag::NbtTag(ByteArray v)    : data(std::move(v)) {}
NbtTag::NbtTag(std::string v)  : data(std::move(v)) {}
NbtTag::NbtTag(NbtList v)      : data(Box<NbtList>(std::move(v))) {}
NbtTag::NbtTag(NbtCompound v)  : data(Box<NbtCompound>(std::move(v))) {}
NbtTag::NbtTag(IntArray v)     : data(std::move(v)) {}
NbtTag::NbtTag(LongArray v)    : data(std::move(v)) {}

TagType NbtTag::type() const noexcept {
    return static_cast<TagType>(data.index());
}

std::optional<std::int8_t> NbtTag::as_byte() const noexcept {
    if (auto* p = std::get_if<std::int8_t>(&data)) return *p;
    return std::nullopt;
}
std::optional<std::int16_t> NbtTag::as_short() const noexcept {
    if (auto* p = std::get_if<std::int16_t>(&data)) return *p;
    return std::nullopt;
}
std::optional<std::int32_t> NbtTag::as_int() const noexcept {
    if (auto* p = std::get_if<std::int32_t>(&data)) return *p;
    return std::nullopt;
}
std::optional<std::int64_t> NbtTag::as_long() const noexcept {
    if (auto* p = std::get_if<std::int64_t>(&data)) return *p;
    return std::nullopt;
}
std::optional<float> NbtTag::as_float() const noexcept {
    if (auto* p = std::get_if<float>(&data)) return *p;
    return std::nullopt;
}
std::optional<double> NbtTag::as_double() const noexcept {
    if (auto* p = std::get_if<double>(&data)) return *p;
    return std::nullopt;
}
const ByteArray* NbtTag::as_byte_array() const noexcept {
    return std::get_if<ByteArray>(&data);
}
const std::string* NbtTag::as_string() const noexcept {
    return std::get_if<std::string>(&data);
}
const NbtList* NbtTag::as_list() const noexcept {
    if (auto* p = std::get_if<Box<NbtList>>(&data)) return &(**p);
    return nullptr;
}
NbtList* NbtTag::as_list() noexcept {
    if (auto* p = std::get_if<Box<NbtList>>(&data)) return &(**p);
    return nullptr;
}
const NbtCompound* NbtTag::as_compound() const noexcept {
    if (auto* p = std::get_if<Box<NbtCompound>>(&data)) return &(**p);
    return nullptr;
}
NbtCompound* NbtTag::as_compound() noexcept {
    if (auto* p = std::get_if<Box<NbtCompound>>(&data)) return &(**p);
    return nullptr;
}
const IntArray* NbtTag::as_int_array() const noexcept {
    return std::get_if<IntArray>(&data);
}
const LongArray* NbtTag::as_long_array() const noexcept {
    return std::get_if<LongArray>(&data);
}

bool operator==(const NbtTag& a, const NbtTag& b) {
    if (a.data.index() != b.data.index()) {
        return false;
    }
    if (const auto* fa = std::get_if<float>(&a.data)) {
        const auto* fb = std::get_if<float>(&b.data);
        return std::bit_cast<std::uint32_t>(*fa) == std::bit_cast<std::uint32_t>(*fb);
    }
    if (const auto* da = std::get_if<double>(&a.data)) {
        const auto* db = std::get_if<double>(&b.data);
        return std::bit_cast<std::uint64_t>(*da) == std::bit_cast<std::uint64_t>(*db);
    }
    return a.data == b.data;
}

bool operator==(const NbtList& a, const NbtList& b) {
    return a.element_type == b.element_type && a.items == b.items;
}

bool operator==(const NbtCompound& a, const NbtCompound& b) {
    return a.entries == b.entries;
}

std::optional<std::int8_t> NbtCompound::get_byte(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_byte();
    return std::nullopt;
}
std::optional<std::int16_t> NbtCompound::get_short(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_short();
    return std::nullopt;
}
std::optional<std::int32_t> NbtCompound::get_int(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_int();
    return std::nullopt;
}
std::optional<std::int64_t> NbtCompound::get_long(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_long();
    return std::nullopt;
}
const std::string* NbtCompound::get_string(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_string();
    return nullptr;
}
const NbtList* NbtCompound::get_list(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_list();
    return nullptr;
}
const NbtCompound* NbtCompound::get_compound(std::string_view key) const noexcept {
    if (const auto* t = get(key)) return t->as_compound();
    return nullptr;
}

} // namespace mmep::nbt
