// SystemError.h - Win32 error helpers shared by the Windows-facing modules (A, B, C).
//
// Implementation detail of the modules: not part of the public API and not
// installed. Before Module G these helpers existed as three identical private
// copies; they now live here once, and each module's src/Win32Support.h
// imports them into its own detail namespace.
#pragma once

#include "dai/common/Result.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace dai::win32 {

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

inline std::string hex(std::uint64_t value) {
    char text[2 + 16 + 1];
    std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
    return text;
}

} // namespace dai::win32
