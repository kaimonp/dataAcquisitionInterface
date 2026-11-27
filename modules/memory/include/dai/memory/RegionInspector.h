// RegionInspector.h - Virtual-memory region queries on another process.
//
// The module holds no state and owns no resources: every function takes a
// borrowed process handle (e.g. dai::process::ProcessConnection::nativeHandle()).
//
// Windows behavior:
//   - Microsoft documents PROCESS_QUERY_INFORMATION as required for VirtualQueryEx.
//     Windows 11 (observed, build 26300) also accepts PROCESS_QUERY_LIMITED_INFORMATION,
//     but do not rely on that: use dai::process::ProcessAccess::Inspect. A handle
//     with no query right fails with AccessDenied.
//   - Once the target has exited, VirtualQueryEx fails with ERROR_ACCESS_DENIED.
//     This module detects that case (GetExitCodeProcess) and reports
//     ProcessTerminated instead.
//   - Pseudo-handles (GetCurrentProcess()) are rejected as InvalidArgument; open
//     a real handle to the current process instead.
//   - An enumeration is not atomic. The target keeps running, so regions may
//     change between consecutive VirtualQueryEx calls. Each region is accurate
//     at the moment it was queried.
//   - VirtualQueryEx reports regions starting at the page containing the queried
//     address, so a region from an interior address starts mid-allocation.
#pragma once

#include "dai/common/Result.h"
#include "dai/memory/MemoryTypes.h"

#include <cstddef>
#include <vector>

namespace dai::memory {

struct RegionEnumerationOptions {
    Address startAddress = 0;
    // Exclusive end. 0 = end of the user-mode address space. Values beyond it are
    // clamped. The last region may extend past endAddress; it is not clipped.
    Address endAddress = 0;
    // When false, free regions are left out of the result.
    bool includeFree = true;
    // Safety limit; exceeding it fails with LimitExceeded instead of returning a
    // partial list. Must be at least 1.
    std::size_t maxRegions = 1'000'000;
};

// Page size, allocation granularity and user address range of this system.
SystemMemoryInfo systemMemoryInfo();

// The region containing `address`.
// Errors: InvalidArgument (null/pseudo handle), InvalidAddress (outside the user
// address space), AccessDenied (handle lacks query rights), ProcessTerminated,
// SystemError.
Result<MemoryRegion> queryRegion(NativeHandle process, Address address);

// All regions in [startAddress, endAddress), in ascending, gap-free order when
// includeFree is true. Any failed query fails the whole call; there is no
// partial result.
// Errors: as queryRegion, plus InvalidArgument (empty range, maxRegions 0)
// and LimitExceeded.
Result<std::vector<MemoryRegion>> enumerateRegions(NativeHandle process,
                                                   const RegionEnumerationOptions& options = {});

// Every region of the allocation (VirtualAlloc reservation, mapped view or
// image) that contains `address`, starting at its allocation base.
// Errors: as queryRegion; InvalidAddress if `address` is in a free region.
Result<std::vector<MemoryRegion>> enumerateAllocation(NativeHandle process, Address address);

// Counts and byte totals by state and accessibility. Pure function.
RegionSummary summarizeRegions(const std::vector<MemoryRegion>& regions) noexcept;

} // namespace dai::memory
