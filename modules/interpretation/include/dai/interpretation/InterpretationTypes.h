// InterpretationTypes.h - Basic types for the Data Interpretation module (Module D).
//
// Module D is pure computation: no <windows.h>, no process access. It turns a
// caller-owned byte buffer (for example a Module C read result) into
// application-independent values. Raw bytes and interpreted values stay
// separate: interpretation never modifies or keeps the input buffer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dai::interpretation {

enum class ByteOrder {
    Little, // x86/x64/ARM64 native order.
    Big,    // Network order.
};

enum class PrimitiveType {
    Int8,
    UInt8,
    Int16,
    UInt16,
    Int32,
    UInt32,
    Int64,
    UInt64,
    Float32,
    Float64,
    Bool8, // One byte that must be 0 or 1.
};

constexpr std::size_t sizeOf(PrimitiveType type) noexcept {
    switch (type) {
    case PrimitiveType::Int8:
    case PrimitiveType::UInt8:
    case PrimitiveType::Bool8: return 1;
    case PrimitiveType::Int16:
    case PrimitiveType::UInt16: return 2;
    case PrimitiveType::Int32:
    case PrimitiveType::UInt32:
    case PrimitiveType::Float32: return 4;
    case PrimitiveType::Int64:
    case PrimitiveType::UInt64:
    case PrimitiveType::Float64: return 8;
    }
    return 0; // Out-of-range enum value; rejected by layout validation.
}

// Natural alignment of a primitive equals its size on every supported ABI.
constexpr std::size_t naturalAlignment(PrimitiveType type) noexcept {
    return sizeOf(type);
}

constexpr bool isSignedInteger(PrimitiveType type) noexcept {
    return type == PrimitiveType::Int8 || type == PrimitiveType::Int16 || type == PrimitiveType::Int32 ||
           type == PrimitiveType::Int64;
}
constexpr bool isUnsignedInteger(PrimitiveType type) noexcept {
    return type == PrimitiveType::UInt8 || type == PrimitiveType::UInt16 || type == PrimitiveType::UInt32 ||
           type == PrimitiveType::UInt64;
}
constexpr bool isFloatingPoint(PrimitiveType type) noexcept {
    return type == PrimitiveType::Float32 || type == PrimitiveType::Float64;
}

constexpr const char* toString(PrimitiveType type) noexcept {
    switch (type) {
    case PrimitiveType::Int8: return "Int8";
    case PrimitiveType::UInt8: return "UInt8";
    case PrimitiveType::Int16: return "Int16";
    case PrimitiveType::UInt16: return "UInt16";
    case PrimitiveType::Int32: return "Int32";
    case PrimitiveType::UInt32: return "UInt32";
    case PrimitiveType::Int64: return "Int64";
    case PrimitiveType::UInt64: return "UInt64";
    case PrimitiveType::Float32: return "Float32";
    case PrimitiveType::Float64: return "Float64";
    case PrimitiveType::Bool8: return "Bool8";
    }
    return "Unknown";
}

constexpr const char* toString(ByteOrder order) noexcept {
    return order == ByteOrder::Little ? "Little" : "Big";
}

// Non-owning view of caller-owned bytes. The bytes must outlive the view.
struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    ByteView() = default;
    ByteView(const std::uint8_t* bytes, std::size_t length) noexcept : data(bytes), size(length) {}
    ByteView(const std::vector<std::uint8_t>& bytes) noexcept : data(bytes.data()), size(bytes.size()) {} // NOLINT
};

// A byte range inside a structure, e.g. padding.
struct ByteSpan {
    std::size_t offset = 0;
    std::size_t size = 0;

    friend bool operator==(const ByteSpan& left, const ByteSpan& right) noexcept {
        return left.offset == right.offset && left.size == right.size;
    }
};

} // namespace dai::interpretation
