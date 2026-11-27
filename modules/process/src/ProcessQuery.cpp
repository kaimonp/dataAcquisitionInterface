#include "dai/process/ProcessQuery.h"

#include "Win32Support.h"

#include <string>

namespace dai::process {

namespace {

// Longest path QueryFullProcessImageNameW can return (extended-length path limit).
constexpr std::size_t kMaxImagePathChars = 32768;

ProcessArchitecture fromMachineType(USHORT machine) noexcept {
    switch (machine) {
    case IMAGE_FILE_MACHINE_I386: return ProcessArchitecture::X86;
    case IMAGE_FILE_MACHINE_AMD64: return ProcessArchitecture::X64;
    case IMAGE_FILE_MACHINE_ARM64: return ProcessArchitecture::Arm64;
    case IMAGE_FILE_MACHINE_UNKNOWN: return ProcessArchitecture::Unknown;
    default: return ProcessArchitecture::Other;
    }
}

std::uint64_t toUint64(const FILETIME& time) noexcept {
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

Result<std::wstring> queryImagePath(HANDLE process) {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        DWORD size = static_cast<DWORD>(buffer.size());
        if (::QueryFullProcessImageNameW(process, 0, buffer.data(), &size)) {
            buffer.resize(size);
            return buffer;
        }
        const DWORD systemError = ::GetLastError();
        if (systemError != ERROR_INSUFFICIENT_BUFFER || buffer.size() >= kMaxImagePathChars) {
            return detail::makeSystemError(ErrorCode::SystemError, systemError, "QueryFullProcessImageNameW");
        }
        buffer.resize(buffer.size() * 2);
    }
}

} // namespace

Result<ProcessMetadata> queryProcessMetadata(NativeHandle process) {
    if (process == nullptr || process == INVALID_HANDLE_VALUE) {
        return makeError(ErrorCode::InvalidArgument, "queryProcessMetadata: null or invalid handle");
    }

    ProcessMetadata metadata;

    metadata.pid = ::GetProcessId(process);
    if (metadata.pid == 0) {
        const DWORD systemError = ::GetLastError();
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "GetProcessId");
    }

    auto imagePath = queryImagePath(process);
    if (!imagePath) {
        return imagePath.error();
    }
    metadata.imagePath = std::move(imagePath).value();

    USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!::IsWow64Process2(process, &processMachine, &nativeMachine)) {
        const DWORD systemError = ::GetLastError();
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "IsWow64Process2");
    }
    // processMachine is IMAGE_FILE_MACHINE_UNKNOWN when the process is not running under WOW64.
    metadata.isWow64 = processMachine != IMAGE_FILE_MACHINE_UNKNOWN;
    metadata.architecture = fromMachineType(metadata.isWow64 ? processMachine : nativeMachine);

    DWORD sessionId = 0;
    if (!::ProcessIdToSessionId(metadata.pid, &sessionId)) {
        const DWORD systemError = ::GetLastError();
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "ProcessIdToSessionId");
    }
    metadata.sessionId = sessionId;

    FILETIME creationTime{}, exitTime{}, kernelTime{}, userTime{};
    if (!::GetProcessTimes(process, &creationTime, &exitTime, &kernelTime, &userTime)) {
        const DWORD systemError = ::GetLastError();
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "GetProcessTimes");
    }
    metadata.creationTime = toUint64(creationTime);

    return metadata;
}

} // namespace dai::process
