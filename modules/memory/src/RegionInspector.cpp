#include "dai/memory/RegionInspector.h"

#include "Win32Support.h"

#include <algorithm>
#include <string>

namespace dai::memory {

namespace {

Result<void> validateHandle(NativeHandle process, const char* operation) {
    if (process == nullptr || process == INVALID_HANDLE_VALUE) {
        return makeError(ErrorCode::InvalidArgument,
                         std::string(operation) + ": null or pseudo process handle (open a real handle)");
    }
    return {};
}

ErrorCode classifyQueryError(DWORD systemError) noexcept {
    switch (systemError) {
    case ERROR_INVALID_PARAMETER: return ErrorCode::InvalidAddress;
    case ERROR_ACCESS_DENIED: return ErrorCode::AccessDenied;
    case ERROR_INVALID_HANDLE: return ErrorCode::InvalidArgument;
    default: return ErrorCode::SystemError;
    }
}

RegionType toRegionType(DWORD type) noexcept {
    switch (type) {
    case MEM_PRIVATE: return RegionType::Private;
    case MEM_MAPPED: return RegionType::Mapped;
    case MEM_IMAGE: return RegionType::Image;
    default: return RegionType::None;
    }
}

MemoryRegion toRegion(const MEMORY_BASIC_INFORMATION& info) noexcept {
    MemoryRegion region;
    region.baseAddress = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    region.size = info.RegionSize;
    switch (info.State) {
    case MEM_COMMIT: region.state = RegionState::Committed; break;
    case MEM_RESERVE: region.state = RegionState::Reserved; break;
    default: region.state = RegionState::Free; break;
    }
    if (region.state != RegionState::Free) {
        // For MEM_FREE these fields are undefined (documented); keep them zero.
        region.type = toRegionType(info.Type);
        region.protection = info.Protect;
        region.allocationBase = reinterpret_cast<std::uintptr_t>(info.AllocationBase);
        region.allocationProtection = info.AllocationProtect;
    }
    return region;
}

// True only when the process has definitely exited. Needs
// PROCESS_QUERY_LIMITED_INFORMATION; without it the answer is "unknown" (false).
// A process whose real exit code is STILL_ACTIVE (259) is indistinguishable from
// a running one; that is a documented GetExitCodeProcess limitation.
bool hasExited(NativeHandle process) noexcept {
    DWORD exitCode = 0;
    return ::GetExitCodeProcess(process, &exitCode) && exitCode != STILL_ACTIVE;
}

// VirtualQueryEx without argument checks; callers validate the handle and range.
Result<MemoryRegion> queryAt(NativeHandle process, Address address) {
    MEMORY_BASIC_INFORMATION info{};
    const SIZE_T written = ::VirtualQueryEx(process, reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(address)),
                                            &info, sizeof(info));
    if (written == 0) {
        const DWORD systemError = ::GetLastError();
        // After the target exits, VirtualQueryEx fails with ERROR_ACCESS_DENIED
        // (observed on Windows 11). Report the real cause instead.
        if (systemError == ERROR_ACCESS_DENIED && hasExited(process)) {
            return makeError(ErrorCode::ProcessTerminated,
                             "VirtualQueryEx(address=" + detail::hex(address) + "): target process has exited");
        }
        return detail::makeSystemError(classifyQueryError(systemError), systemError,
                                       "VirtualQueryEx(address=" + detail::hex(address) + ")");
    }
    if (written < sizeof(info)) {
        return makeError(ErrorCode::SystemError, "VirtualQueryEx(address=" + detail::hex(address) +
                                                     "): returned " + std::to_string(written) + " of " +
                                                     std::to_string(sizeof(info)) + " bytes");
    }
    return toRegion(info);
}

Error noProgressError(Address address) {
    return makeError(ErrorCode::SystemError,
                     "VirtualQueryEx(address=" + detail::hex(address) + "): region does not advance the cursor");
}

} // namespace

SystemMemoryInfo systemMemoryInfo() {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    SystemMemoryInfo result;
    result.pageSize = info.dwPageSize;
    result.allocationGranularity = info.dwAllocationGranularity;
    result.minimumApplicationAddress = reinterpret_cast<std::uintptr_t>(info.lpMinimumApplicationAddress);
    result.maximumApplicationAddress = reinterpret_cast<std::uintptr_t>(info.lpMaximumApplicationAddress);
    return result;
}

Result<MemoryRegion> queryRegion(NativeHandle process, Address address) {
    if (auto valid = validateHandle(process, "queryRegion"); !valid) {
        return valid.error();
    }
    const SystemMemoryInfo system = systemMemoryInfo();
    if (address > system.maximumApplicationAddress) {
        return makeError(ErrorCode::InvalidAddress, "queryRegion: address " + detail::hex(address) +
                                                        " is above the user address space (max " +
                                                        detail::hex(system.maximumApplicationAddress) + ")");
    }
    return queryAt(process, address);
}

Result<std::vector<MemoryRegion>> enumerateRegions(NativeHandle process, const RegionEnumerationOptions& options) {
    if (auto valid = validateHandle(process, "enumerateRegions"); !valid) {
        return valid.error();
    }
    if (options.maxRegions == 0) {
        return makeError(ErrorCode::InvalidArgument, "enumerateRegions: maxRegions must be at least 1");
    }

    const SystemMemoryInfo system = systemMemoryInfo();
    const Address userEnd = system.maximumApplicationAddress + 1;
    if (options.startAddress >= userEnd) {
        return makeError(ErrorCode::InvalidAddress, "enumerateRegions: start address " +
                                                        detail::hex(options.startAddress) +
                                                        " is above the user address space");
    }
    const Address end = options.endAddress == 0 ? userEnd : std::min(options.endAddress, userEnd);
    if (end <= options.startAddress) {
        return makeError(ErrorCode::InvalidArgument, "enumerateRegions: empty range [" +
                                                         detail::hex(options.startAddress) + ", " +
                                                         detail::hex(end) + ")");
    }

    std::vector<MemoryRegion> regions;
    Address cursor = options.startAddress;
    while (cursor < end) {
        auto region = queryAt(process, cursor);
        if (!region) {
            return region.error();
        }
        const Address next = region->end();
        if (next <= cursor) {
            return noProgressError(cursor);
        }
        if (options.includeFree || region->state != RegionState::Free) {
            if (regions.size() == options.maxRegions) {
                return makeError(ErrorCode::LimitExceeded, "enumerateRegions: more than " +
                                                               std::to_string(options.maxRegions) + " regions");
            }
            regions.push_back(region.value());
        }
        cursor = next;
    }
    return regions;
}

Result<std::vector<MemoryRegion>> enumerateAllocation(NativeHandle process, Address address) {
    auto containing = queryRegion(process, address);
    if (!containing) {
        return containing.error();
    }
    if (containing->state == RegionState::Free) {
        return makeError(ErrorCode::InvalidAddress,
                         "enumerateAllocation: address " + detail::hex(address) + " is in a free region");
    }

    const Address allocationBase = containing->allocationBase;
    const Address userEnd = systemMemoryInfo().maximumApplicationAddress + 1;
    std::vector<MemoryRegion> regions;
    Address cursor = allocationBase;
    while (cursor < userEnd) {
        auto region = queryAt(process, cursor);
        if (!region) {
            return region.error();
        }
        if (region->state == RegionState::Free || region->allocationBase != allocationBase) {
            break;
        }
        const Address next = region->end();
        if (next <= cursor) {
            return noProgressError(cursor);
        }
        regions.push_back(region.value());
        cursor = next;
    }
    return regions;
}

RegionSummary summarizeRegions(const std::vector<MemoryRegion>& regions) noexcept {
    RegionSummary summary;
    for (const MemoryRegion& region : regions) {
        ++summary.regionCount;
        switch (region.state) {
        case RegionState::Free:
            ++summary.freeCount;
            summary.freeBytes += region.size;
            break;
        case RegionState::Reserved:
            ++summary.reservedCount;
            summary.reservedBytes += region.size;
            break;
        case RegionState::Committed:
            ++summary.committedCount;
            summary.committedBytes += region.size;
            break;
        }
        switch (region.accessibility()) {
        case RegionAccessibility::Readable:
            ++summary.readableCount;
            summary.readableBytes += region.size;
            break;
        case RegionAccessibility::Inaccessible:
            ++summary.inaccessibleCount;
            summary.inaccessibleBytes += region.size;
            break;
        case RegionAccessibility::NotCommitted:
            break;
        }
    }
    return summary;
}

} // namespace dai::memory
