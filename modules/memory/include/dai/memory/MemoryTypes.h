// MemoryTypes.h - Plain data types used by the Memory Region Inspection module (Module B).
//
// No <windows.h>. Target addresses are carried as Address (64-bit integer), never
// as host pointers: they are meaningless in the inspecting process.
#pragma once

#include "dai/memory/Protection.h"

#include <cstddef>
#include <cstdint>

namespace dai::memory {

using Address = std::uint64_t;
using NativeHandle = void*; // Win32 HANDLE; same type as dai::process::NativeHandle.

enum class RegionState {
    Free,      // Not reserved; nothing can be read.
    Reserved,  // Address range reserved but no storage committed.
    Committed, // Backed by storage; readability depends on protection.
};

enum class RegionType {
    None,    // Free regions.
    Private, // MEM_PRIVATE: VirtualAlloc, heaps, stacks.
    Mapped,  // MEM_MAPPED: file mappings / shared memory.
    Image,   // MEM_IMAGE: executable images (EXE/DLL).
};

enum class RegionAccessibility {
    Readable,     // Committed and protection allows reading.
    Inaccessible, // Committed, but PAGE_NOACCESS, execute-only, or guard page.
    NotCommitted, // Free or reserved.
};

// One contiguous range of pages with identical state, protection and type, as
// reported by VirtualQueryEx. A region never spans two allocations.
struct MemoryRegion {
    Address baseAddress = 0;
    std::uint64_t size = 0;
    RegionState state = RegionState::Free;
    RegionType type = RegionType::None;
    // Current PAGE_* protection. Windows reports 0 for reserved pages; this
    // module also reports 0 for free regions (where Windows leaves it undefined).
    std::uint32_t protection = 0;
    // Base address and protection passed when the allocation was reserved.
    // 0 for free regions.
    Address allocationBase = 0;
    std::uint32_t allocationProtection = 0;

    constexpr Address end() const noexcept { return baseAddress + size; }
    constexpr bool contains(Address address) const noexcept {
        return address >= baseAddress && address - baseAddress < size;
    }
    constexpr RegionAccessibility accessibility() const noexcept {
        if (state != RegionState::Committed) {
            return RegionAccessibility::NotCommitted;
        }
        return ::dai::memory::protection::isReadable(protection) ? RegionAccessibility::Readable
                                                                 : RegionAccessibility::Inaccessible;
    }
    constexpr bool isReadable() const noexcept { return accessibility() == RegionAccessibility::Readable; }
};

// Facts about the local system's virtual memory (GetSystemInfo).
struct SystemMemoryInfo {
    std::uint32_t pageSize = 0;
    std::uint32_t allocationGranularity = 0;
    Address minimumApplicationAddress = 0;
    Address maximumApplicationAddress = 0; // Inclusive (last valid byte).
};

struct RegionSummary {
    std::size_t regionCount = 0;
    std::size_t freeCount = 0;
    std::size_t reservedCount = 0;
    std::size_t committedCount = 0;
    std::size_t readableCount = 0;
    std::size_t inaccessibleCount = 0;
    std::uint64_t freeBytes = 0;
    std::uint64_t reservedBytes = 0;
    std::uint64_t committedBytes = 0;
    std::uint64_t readableBytes = 0;
    std::uint64_t inaccessibleBytes = 0;
};

constexpr const char* toString(RegionState state) noexcept {
    switch (state) {
    case RegionState::Free: return "Free";
    case RegionState::Reserved: return "Reserved";
    case RegionState::Committed: return "Committed";
    }
    return "Unknown";
}

constexpr const char* toString(RegionType type) noexcept {
    switch (type) {
    case RegionType::None: return "None";
    case RegionType::Private: return "Private";
    case RegionType::Mapped: return "Mapped";
    case RegionType::Image: return "Image";
    }
    return "Unknown";
}

constexpr const char* toString(RegionAccessibility accessibility) noexcept {
    switch (accessibility) {
    case RegionAccessibility::Readable: return "Readable";
    case RegionAccessibility::Inaccessible: return "Inaccessible";
    case RegionAccessibility::NotCommitted: return "NotCommitted";
    }
    return "Unknown";
}

} // namespace dai::memory
