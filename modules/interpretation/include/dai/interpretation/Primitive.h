// Primitive.h - Bounds-checked decoding of primitive values from a byte buffer.
//
// Decoding is host-endianness independent: values are assembled from bytes in
// the requested ByteOrder, then bit-copied into T. Source bytes may be at any
// alignment.
#pragma once

#include "dai/common/Result.h"
#include "dai/interpretation/InterpretationTypes.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

namespace dai::interpretation {

namespace detail {

// The `width` (1, 2, 4 or 8) bytes at `offset`, assembled in `order`.
// Errors: InvalidArgument (null data with non-zero size, bad width),
//         OutOfBounds (range outside the buffer, including offset overflow).
Result<std::uint64_t> loadBits(ByteView data, std::size_t offset, std::size_t width, ByteOrder order);

template <std::size_t Size>
struct UnsignedOfSize;
template <> struct UnsignedOfSize<1> { using Type = std::uint8_t; };
template <> struct UnsignedOfSize<2> { using Type = std::uint16_t; };
template <> struct UnsignedOfSize<4> { using Type = std::uint32_t; };
template <> struct UnsignedOfSize<8> { using Type = std::uint64_t; };

template <typename T>
constexpr bool kDecodable = (std::is_arithmetic_v<T> || std::is_enum_v<T>) &&
                            !std::is_same_v<std::remove_cv_t<T>, bool> &&
                            (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8);

} // namespace detail

// The T stored at `offset`. Errors as detail::loadBits.
template <typename T>
Result<T> decode(ByteView data, std::size_t offset, ByteOrder order = ByteOrder::Little) {
    static_assert(detail::kDecodable<T>, "decode<T>: T must be a 1/2/4/8-byte integer, floating-point or enum type");
    auto bits = detail::loadBits(data, offset, sizeof(T), order);
    if (!bits) {
        return bits.error();
    }
    const auto narrowed = static_cast<typename detail::UnsignedOfSize<sizeof(T)>::Type>(bits.value());
    T value;
    std::memcpy(&value, &narrowed, sizeof(T));
    return value;
}

// `count` consecutive T values starting at `offset`.
// Errors: InvalidArgument (count 0), OutOfBounds (any element outside the buffer).
template <typename T>
Result<std::vector<T>> decodeArray(ByteView data, std::size_t offset, std::size_t count,
                                   ByteOrder order = ByteOrder::Little) {
    static_assert(detail::kDecodable<T>, "decodeArray<T>: T must be a 1/2/4/8-byte integer, floating-point or enum type");
    if (count == 0) {
        return makeError(ErrorCode::InvalidArgument, "decodeArray: count is 0");
    }
    if (count > ((std::numeric_limits<std::size_t>::max)() - offset) / sizeof(T) ||
        offset + count * sizeof(T) > data.size) {
        return makeError(ErrorCode::OutOfBounds, "decodeArray: " + std::to_string(count) + " x " +
                                                     std::to_string(sizeof(T)) + " bytes at offset " +
                                                     std::to_string(offset) + " exceed buffer of " +
                                                     std::to_string(data.size) + " bytes");
    }
    std::vector<T> values;
    values.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto value = decode<T>(data, offset + i * sizeof(T), order);
        if (!value) {
            return value.error();
        }
        values.push_back(value.value());
    }
    return values;
}

} // namespace dai::interpretation
