// Win32Support.h - Private helpers for this module. Not installed.
//
// The generic Win32 error helpers are shared through dai_common_win32
// (common/win32/include/dai/common/win32/SystemError.h); this file imports
// them into the module's detail namespace and adds the process-specific ones.
#pragma once

#include "dai/common/win32/SystemError.h"
#include "dai/process/ProcessTypes.h"

#include <windows.h>

namespace dai::process::detail {

using dai::win32::formatSystemMessage;
using dai::win32::hex;
using dai::win32::makeSystemError;

// OpenProcess reports a nonexistent PID as ERROR_INVALID_PARAMETER.
inline ErrorCode classifyOpenProcessError(DWORD systemError) noexcept {
    switch (systemError) {
    case ERROR_INVALID_PARAMETER: return ErrorCode::ProcessNotFound;
    case ERROR_ACCESS_DENIED: return ErrorCode::AccessDenied;
    default: return ErrorCode::SystemError;
    }
}

// Win32 access mask for a ProcessAccess level; 0 for an out-of-range value.
inline DWORD toDesiredAccess(ProcessAccess access) noexcept {
    switch (access) {
    case ProcessAccess::QueryLimited:
        return PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    case ProcessAccess::Inspect:
        return PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE;
    }
    return 0;
}

} // namespace dai::process::detail
