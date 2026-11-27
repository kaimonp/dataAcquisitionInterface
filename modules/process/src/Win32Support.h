// Win32Support.h - Private helpers shared by the module's .cpp files. Not installed.
#pragma once

#include "dai/common/Result.h"
#include "dai/process/ProcessTypes.h"

#include <windows.h>

#include <string>

namespace dai::process::detail {

// System message text for a Win32 error code, without the trailing period/newline.
inline std::string formatSystemMessage(DWORD systemError) {
    char* buffer = nullptr;
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, systemError, 0, reinterpret_cast<char*>(&buffer), 0, nullptr);
    if (length == 0 || buffer == nullptr) {
        return {};
    }
    std::string message(buffer, length);
    ::LocalFree(buffer);
    while (!message.empty() &&
           (message.back() == '\r' || message.back() == '\n' || message.back() == ' ' || message.back() == '.')) {
        message.pop_back();
    }
    return message;
}

// Error carrying a Win32 error code; the system message is appended to the context.
inline Error makeSystemError(ErrorCode code, DWORD systemError, std::string context) {
    const std::string message = formatSystemMessage(systemError);
    if (!message.empty()) {
        context += " - ";
        context += message;
    }
    return Error{code, static_cast<std::uint32_t>(systemError), std::move(context)};
}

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
