// Protection.h - Classification of Win32 page-protection values.
//
// The constants equal the Win32 PAGE_* values (checked by static_assert in the
// implementation), so raw MEMORY_BASIC_INFORMATION::Protect values can be used
// directly without including <windows.h>.
//
// A protection value is one base value (low byte) optionally combined with the
// modifiers Guard, NoCache or WriteCombine. isWritable / isExecutable /
// isCopyOnWrite describe the base value only. isReadable answers the practical
// question "can the bytes be read": it is false for guard pages, because
// touching a guard page raises STATUS_GUARD_PAGE_VIOLATION.
#pragma once

#include <cstdint>
#include <string>

namespace dai::memory::protection {

inline constexpr std::uint32_t NoAccess = 0x01;
inline constexpr std::uint32_t ReadOnly = 0x02;
inline constexpr std::uint32_t ReadWrite = 0x04;
inline constexpr std::uint32_t WriteCopy = 0x08;
inline constexpr std::uint32_t Execute = 0x10;
inline constexpr std::uint32_t ExecuteRead = 0x20;
inline constexpr std::uint32_t ExecuteReadWrite = 0x40;
inline constexpr std::uint32_t ExecuteWriteCopy = 0x80;
inline constexpr std::uint32_t Guard = 0x100;
inline constexpr std::uint32_t NoCache = 0x200;
inline constexpr std::uint32_t WriteCombine = 0x400;

inline constexpr std::uint32_t BaseMask = 0xFF;
inline constexpr std::uint32_t ModifierMask = Guard | NoCache | WriteCombine;

constexpr std::uint32_t baseOf(std::uint32_t value) noexcept {
    return value & BaseMask;
}

constexpr bool isGuard(std::uint32_t value) noexcept {
    return (value & Guard) != 0;
}

constexpr bool isReadable(std::uint32_t value) noexcept {
    if (isGuard(value)) {
        return false;
    }
    switch (baseOf(value)) {
    case ReadOnly:
    case ReadWrite:
    case WriteCopy:
    case ExecuteRead:
    case ExecuteReadWrite:
    case ExecuteWriteCopy:
        return true;
    default:
        return false;
    }
}

constexpr bool isWritable(std::uint32_t value) noexcept {
    switch (baseOf(value)) {
    case ReadWrite:
    case WriteCopy:
    case ExecuteReadWrite:
    case ExecuteWriteCopy:
        return true;
    default:
        return false;
    }
}

constexpr bool isExecutable(std::uint32_t value) noexcept {
    switch (baseOf(value)) {
    case Execute:
    case ExecuteRead:
    case ExecuteReadWrite:
    case ExecuteWriteCopy:
        return true;
    default:
        return false;
    }
}

constexpr bool isCopyOnWrite(std::uint32_t value) noexcept {
    return baseOf(value) == WriteCopy || baseOf(value) == ExecuteWriteCopy;
}

// Readable name such as "PAGE_READWRITE|PAGE_GUARD". 0 gives "0"; unknown bits
// are appended as hex, e.g. "PAGE_READONLY|0x40000000".
std::string describe(std::uint32_t value);

} // namespace dai::memory::protection
