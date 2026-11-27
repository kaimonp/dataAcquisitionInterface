// ProcessTypes.h - Plain data types used by the Process Management module (Module A).
//
// This header does not include <windows.h>. Win32 HANDLE values are carried as
// NativeHandle (void*), which is the exact underlying type of HANDLE.
#pragma once

#include <cstdint>
#include <string>

namespace dai::process {

using ProcessId = std::uint32_t;
using NativeHandle = void*; // Win32 HANDLE

// One row from a system process snapshot (Toolhelp32). Obtaining an entry does
// not require opening the process, so entries exist even for processes the
// caller cannot access.
struct ProcessEntry {
    ProcessId pid = 0;
    ProcessId parentPid = 0;      // May refer to a process that has already exited.
    std::uint32_t threadCount = 0;
    std::int32_t basePriority = 0;
    std::wstring executableName;  // File name only, e.g. L"TestTarget.exe".
};

// Access rights requested when opening a process. Only query and read rights
// are offered; this module never requests write, thread-creation or
// handle-duplication rights.
enum class ProcessAccess {
    // PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE.
    // Enough for metadata, liveness checks and exit codes.
    QueryLimited,
    // PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE.
    // Additionally required by later modules for VirtualQueryEx / ReadProcessMemory.
    Inspect,
};

enum class ProcessArchitecture {
    Unknown,
    X86,
    X64,
    Arm64,
    Other,
};

struct ProcessMetadata {
    ProcessId pid = 0;
    std::wstring imagePath;  // Full Win32 path of the executable image.
    ProcessArchitecture architecture = ProcessArchitecture::Unknown;
    bool isWow64 = false;     // True for a 32-bit process running under WOW64.
    std::uint32_t sessionId = 0;
    // Process creation time as a FILETIME value (100 ns intervals since
    // 1601-01-01 UTC). Together with pid it uniquely identifies a process
    // instance, because PIDs are reused after a process exits.
    std::uint64_t creationTime = 0;
};

enum class ConnectionState {
    Disconnected, // No handle is held.
    Connected,    // A handle is held and the process was running at the last check.
    Terminated,   // A handle is still held, but the process has exited.
};

constexpr const char* toString(ProcessAccess access) noexcept {
    switch (access) {
    case ProcessAccess::QueryLimited: return "QueryLimited";
    case ProcessAccess::Inspect: return "Inspect";
    }
    return "Unknown";
}

constexpr const char* toString(ProcessArchitecture architecture) noexcept {
    switch (architecture) {
    case ProcessArchitecture::Unknown: return "Unknown";
    case ProcessArchitecture::X86: return "x86";
    case ProcessArchitecture::X64: return "x64";
    case ProcessArchitecture::Arm64: return "ARM64";
    case ProcessArchitecture::Other: return "Other";
    }
    return "Unknown";
}

constexpr const char* toString(ConnectionState state) noexcept {
    switch (state) {
    case ConnectionState::Disconnected: return "Disconnected";
    case ConnectionState::Connected: return "Connected";
    case ConnectionState::Terminated: return "Terminated";
    }
    return "Unknown";
}

// Architecture this library was compiled for.
constexpr ProcessArchitecture hostArchitecture() noexcept {
#if defined(_M_X64) && !defined(_M_ARM64EC)
    return ProcessArchitecture::X64;
#elif defined(_M_ARM64)
    return ProcessArchitecture::Arm64;
#elif defined(_M_IX86)
    return ProcessArchitecture::X86;
#else
    return ProcessArchitecture::Unknown;
#endif
}

} // namespace dai::process
