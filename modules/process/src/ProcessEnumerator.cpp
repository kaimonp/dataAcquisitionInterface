#include "dai/process/ProcessEnumerator.h"

#include "dai/process/UniqueHandle.h"
#include "Win32Support.h"

#include <tlhelp32.h>

#include <string>

namespace dai::process {

namespace {

ProcessEntry toProcessEntry(const PROCESSENTRY32W& entry) {
    ProcessEntry result;
    result.pid = entry.th32ProcessID;
    result.parentPid = entry.th32ParentProcessID;
    result.threadCount = entry.cntThreads;
    result.basePriority = entry.pcPriClassBase;
    result.executableName = entry.szExeFile;
    return result;
}

bool equalsIgnoreCase(std::wstring_view left, std::wstring_view right) noexcept {
    return ::CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                  static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

Result<std::vector<ProcessEntry>> enumerateProcesses() {
    UniqueHandle snapshot{::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    if (!snapshot) {
        const DWORD systemError = ::GetLastError();
        return detail::makeSystemError(ErrorCode::SystemError, systemError,
                                       "CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS)");
    }

    std::vector<ProcessEntry> processes;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    if (!::Process32FirstW(snapshot.get(), &entry)) {
        const DWORD systemError = ::GetLastError();
        if (systemError == ERROR_NO_MORE_FILES) {
            return processes;
        }
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "Process32FirstW");
    }

    do {
        processes.push_back(toProcessEntry(entry));
        entry.dwSize = sizeof(entry);
    } while (::Process32NextW(snapshot.get(), &entry));

    const DWORD systemError = ::GetLastError();
    if (systemError != ERROR_NO_MORE_FILES) {
        return detail::makeSystemError(ErrorCode::SystemError, systemError, "Process32NextW");
    }
    return processes;
}

Result<std::vector<ProcessEntry>> enumerateAccessibleProcesses(ProcessAccess access) {
    const DWORD desiredAccess = detail::toDesiredAccess(access);
    if (desiredAccess == 0) {
        return makeError(ErrorCode::InvalidArgument, "enumerateAccessibleProcesses: unknown ProcessAccess value");
    }

    auto snapshot = enumerateProcesses();
    if (!snapshot) {
        return snapshot.error();
    }

    std::vector<ProcessEntry> accessible;
    for (ProcessEntry& entry : snapshot.value()) {
        if (entry.pid == 0) {
            continue;
        }
        UniqueHandle probe{::OpenProcess(desiredAccess, FALSE, entry.pid)};
        if (probe) {
            accessible.push_back(std::move(entry));
        }
    }
    return accessible;
}

Result<std::vector<ProcessEntry>> findProcessesByName(std::wstring_view executableName) {
    if (executableName.empty()) {
        return makeError(ErrorCode::InvalidArgument, "findProcessesByName: executable name is empty");
    }
    if (executableName.size() >= MAX_PATH) {
        return makeError(ErrorCode::InvalidArgument, "findProcessesByName: executable name exceeds MAX_PATH");
    }

    auto snapshot = enumerateProcesses();
    if (!snapshot) {
        return snapshot.error();
    }

    std::vector<ProcessEntry> matches;
    for (ProcessEntry& entry : snapshot.value()) {
        if (equalsIgnoreCase(entry.executableName, executableName)) {
            matches.push_back(std::move(entry));
        }
    }
    return matches;
}

Result<ProcessEntry> findProcessById(ProcessId pid) {
    auto snapshot = enumerateProcesses();
    if (!snapshot) {
        return snapshot.error();
    }
    for (ProcessEntry& entry : snapshot.value()) {
        if (entry.pid == pid) {
            return std::move(entry);
        }
    }
    return makeError(ErrorCode::ProcessNotFound, "findProcessById: pid " + std::to_string(pid) + " not in snapshot");
}

} // namespace dai::process
