// TestTargetLayout.h - Documented memory layout and contents that TestTarget.exe
// builds in --serve mode. TestTarget and the module tests both include this
// header, so it is the single source of truth for the expected results.
//
// Every block is a separate VirtualAlloc reservation at an address chosen by the
// OS (no hardcoded addresses). TestTarget reports the actual base addresses on
// stdout; see TestTarget.cpp for the protocol.
#pragma once

#include <windows.h>

#include <cstdint>
#include <limits>

namespace dai::testing::layout {

// Version of the --serve protocol (manifest + commands). TargetSession refuses
// a target that reports a different version. History:
//   1  blocks, protect/commit/decommit/release/write/query/exit
//   2  PROTOCOL and STRUCT manifest lines, "structs" and "live" blocks,
//      live/kill/exit-after/info commands
inline constexpr std::uint32_t kProtocolVersion = 2;

// ------------------------------------------------------------------ blocks

// A block made by one VirtualAlloc call with uniform attributes.
struct SimpleBlock {
    const char* name;
    std::uint32_t pages;
    std::uint32_t allocationType; // MEM_RESERVE or MEM_RESERVE | MEM_COMMIT
    std::uint32_t protection;     // flProtect passed to VirtualAlloc
};

inline constexpr SimpleBlock kSimpleBlocks[] = {
    {"rw", 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},       // filled with pattern seed 1
    {"ro", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY},         // all zero bytes
    {"noaccess", 4, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS},
    {"guard", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD},
    {"reserved", 16, MEM_RESERVE, PAGE_NOACCESS},
    // Target of protection-change commands; filled with pattern seed 2.
    {"dynamic", 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
    // One page of documented typed values (namespace values below). Its
    // reservation is smaller than the 64 KiB allocation granularity, so the
    // address right after it is never mapped: a read crossing the end of this
    // page is a deterministic partial read.
    {"values", 1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
    // Documented structures from TestStructures.h (namespace structs below).
    // One page in a 64 KiB granule: the next page is never mapped.
    {"structs", 1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
    // One Telemetry record (TestStructures.h) updated by "live" commands.
    {"live", 1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE},
};

// "mixed": one reservation of kMixedPages pages (allocation protection
// PAGE_NOACCESS) with segments committed individually, so VirtualQueryEx
// reports four regions that share one allocation base. Committed segments are
// filled with pattern seed 3 (offsets relative to the mixed base) before their
// final protection is applied.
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

// ------------------------------------------------------------------ contents

inline constexpr std::uint32_t kPatternSeedRw = 1;
inline constexpr std::uint32_t kPatternSeedDynamic = 2;
inline constexpr std::uint32_t kPatternSeedMixed = 3;

// Byte at `offset` from a filled block's base. Varies within and across pages
// and between seeds, so a read from the wrong address cannot match.
constexpr std::uint8_t patternByte(std::uint32_t seed, std::uint64_t offset) noexcept {
    const std::uint64_t mixed = offset ^ (offset >> 7) ^ (offset >> 13);
    return static_cast<std::uint8_t>(mixed * 31u + seed * 97u + 7u);
}

// Typed values in the "values" block (little-endian, as stored by an x64
// process). All other bytes of the page are zero.
namespace values {

inline constexpr std::uint64_t kU8Offset = 0x00;
inline constexpr std::uint8_t kU8 = 0xA5;
inline constexpr std::uint64_t kI8Offset = 0x01;
inline constexpr std::int8_t kI8 = -100;
inline constexpr std::uint64_t kU16Offset = 0x02;
inline constexpr std::uint16_t kU16 = 0xBEEF;
inline constexpr std::uint64_t kI16Offset = 0x04;
inline constexpr std::int16_t kI16 = -12345;
inline constexpr std::uint64_t kU32Offset = 0x08;
inline constexpr std::uint32_t kU32 = 0xDEADBEEF;
inline constexpr std::uint64_t kI32Offset = 0x0C;
inline constexpr std::int32_t kI32 = -123456789;
inline constexpr std::uint64_t kU64Offset = 0x10;
inline constexpr std::uint64_t kU64 = 0x0123456789ABCDEFull;
inline constexpr std::uint64_t kI64Offset = 0x18;
inline constexpr std::int64_t kI64 = -1234567890123456789ll;
inline constexpr std::uint64_t kF32Offset = 0x20;
inline constexpr float kF32 = 3.5f;
inline constexpr std::uint64_t kF64Offset = 0x28;
inline constexpr double kF64 = -2.25e10;
inline constexpr std::uint64_t kF32NaNOffset = 0x30;
inline constexpr float kF32NaN = std::numeric_limits<float>::quiet_NaN();
inline constexpr std::uint64_t kF64InfOffset = 0x38;
inline constexpr double kF64Inf = std::numeric_limits<double>::infinity();
// Deliberately misaligned 32-bit value.
inline constexpr std::uint64_t kUnalignedU32Offset = 0x41;
inline constexpr std::uint32_t kUnalignedU32 = 0x11223344;

// Array of kArrayCount uint32 values: element i == arrayElement(i).
inline constexpr std::uint64_t kArrayOffset = 0x100;
inline constexpr std::uint32_t kArrayCount = 64;
constexpr std::uint32_t arrayElement(std::uint32_t index) noexcept {
    return index * index + 7u;
}

// uint32 stored in the last 4 bytes of the page (offset = pageSize - 4).
inline constexpr std::uint64_t kTailBytesFromEnd = 4;
inline constexpr std::uint32_t kTailU32 = 0xCAFEBABE;

} // namespace values

// Contents of the "structs" block. All bytes not listed are zero.
namespace structs {
inline constexpr std::uint64_t kPlayersOffset = 0x000; // PlayerRecord[kPlayerCount] = makePlayer(0..7), packed
inline constexpr std::uint32_t kPlayerCount = 8;
inline constexpr std::uint64_t kWireOffset = 0x400;    // WireHeader, big-endian (wireHeaderBytes())
} // namespace structs

// Contents of the "live" block.
namespace live {
inline constexpr std::uint64_t kTelemetryOffset = 0; // Telemetry, initially tick 0 and consistent
} // namespace live

} // namespace dai::testing::layout
