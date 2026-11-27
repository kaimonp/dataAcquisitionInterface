// AcquisitionTypes.h - Plain data types used by the Memory Acquisition module (Module C).
//
// No <windows.h>. Target addresses are 64-bit integers, never host pointers.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dai::acquisition {

using Address = std::uint64_t;
using NativeHandle = void*; // Win32 HANDLE; same type as dai::process::NativeHandle.

struct ReaderConfig {
    // Largest single request accepted. Larger requests fail with LimitExceeded
    // before any memory is allocated or read.
    std::size_t maxReadSize = 16u * 1024u * 1024u;
    // Requests are split into ReadProcessMemory calls of at most this size.
    // Any value >= 1 is valid; it does not need to be a page multiple.
    std::size_t chunkSize = 64u * 1024u;
};

// A byte range relative to the start of a read.
struct ByteRange {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;

    friend bool operator==(const ByteRange& left, const ByteRange& right) noexcept {
        return left.offset == right.offset && left.size == right.size;
    }
};

// Result of MemoryReader::readBytesAllowPartial.
struct PartialReadResult {
    Address address = 0;
    // Always the requested size. Bytes inside `unreadable` are zero.
    std::vector<std::uint8_t> bytes;
    std::uint64_t bytesRead = 0;
    // Ascending, non-overlapping, adjacent ranges merged. Empty for a complete read.
    std::vector<ByteRange> unreadable;

    bool complete() const noexcept { return unreadable.empty(); }
};

// Counters since construction or the last resetStatistics(). Every public read
// call counts once in readsAttempted and in exactly one of readsComplete,
// readsPartial or readsFailed.
struct AcquisitionStatistics {
    std::uint64_t readsAttempted = 0;
    std::uint64_t readsComplete = 0;     // Every requested byte was read.
    std::uint64_t readsPartial = 0;      // Some but not all bytes were readable.
    std::uint64_t readsFailed = 0;       // No data: argument errors, inaccessible memory, access denied, exit.
    std::uint64_t validationFailures = 0; // Complete reads whose value a check rejected (also in readsComplete).
    std::uint64_t bytesRequested = 0;
    std::uint64_t bytesRead = 0;
    std::uint64_t systemCalls = 0;       // ReadProcessMemory calls, including page-by-page retries.
    std::chrono::nanoseconds totalReadTime{0};
};

} // namespace dai::acquisition
