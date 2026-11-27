// TestTargetLayout.h - Documented memory layout that TestTarget.exe builds in
// --serve mode. TestTarget and the module tests both include this header, so
// it is the single source of truth for the expected results.
//
// Every block is a separate VirtualAlloc reservation at an address chosen by the
// OS (no hardcoded addresses). TestTarget reports the actual base addresses on
// stdout; see TestTarget.cpp for the protocol.
#pragma once

#include <windows.h>

#include <cstdint>

namespace dai::testing::layout {

// A block made by one VirtualAlloc call with uniform attributes.
struct SimpleBlock {
    const char* name;
    std::uint32_t pages;
    std::uint32_t allocationType; // MEM_RESERVE or MEM_RESERVE | MEM_COMMIT
    std::uint32_t protection;     // flProtect passed to VirtualAlloc
};

inline constexpr SimpleBlock kSimpleBlocks[] = {
    {"rw", 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
    {"ro", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY},
    {"noaccess", 4, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS},
    {"guard", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD},
    {"reserved", 16, MEM_RESERVE, PAGE_NOACCESS},
    // Target of protection-change commands; starts as uniform read/write.
    {"dynamic", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
};

// "mixed": one reservation of kMixedPages pages (allocation protection
// PAGE_NOACCESS) with segments committed individually, so VirtualQueryEx
// reports four regions that share one allocation base.
inline constexpr const char* kMixedName = "mixed";
inline constexpr std::uint32_t kMixedPages = 8;
inline constexpr std::uint32_t kMixedAllocationProtection = PAGE_NOACCESS;

struct MixedSegment {
    std::uint32_t firstPage;
    std::uint32_t pageCount;
    bool committed;
    std::uint32_t protection; // Committed segments only; reserved pages report 0.
};

inline constexpr MixedSegment kMixedSegments[] = {
    {0, 2, true, PAGE_READWRITE},
    {2, 2, true, PAGE_READONLY},
    {4, 2, false, 0},
    {6, 2, true, PAGE_NOACCESS},
};

} // namespace dai::testing::layout
