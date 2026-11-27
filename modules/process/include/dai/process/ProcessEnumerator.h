// ProcessEnumerator.h - Process discovery.
//
// Windows behavior:
//   - Uses a Toolhelp32 snapshot (CreateToolhelp32Snapshot / Process32FirstW /
//     Process32NextW). The snapshot is a point-in-time copy: processes may start
//     or exit immediately after it is taken.
//   - A snapshot lists every process regardless of the caller's rights. Use
//     enumerateAccessibleProcesses() to keep only processes that can be opened.
//   - PID 0 (System Idle Process) appears in the snapshot but can never be opened.
#pragma once

#include "dai/common/Result.h"
#include "dai/process/ProcessTypes.h"

#include <string_view>
#include <vector>

namespace dai::process {

// All processes in a fresh snapshot, in snapshot order.
Result<std::vector<ProcessEntry>> enumerateProcesses();

// Processes from a fresh snapshot that OpenProcess accepts with `access` right
// now. Each candidate is opened and immediately closed. A process that cannot
// be opened for any reason (access denied, exited meanwhile, PID 0) is left
// out; that is the definition of "accessible" used here.
Result<std::vector<ProcessEntry>> enumerateAccessibleProcesses(ProcessAccess access);

// Processes whose executable file name equals `executableName`, ignoring case
// (ordinal comparison, e.g. L"testtarget.exe"). No match is a success with an
// empty vector. An empty name is InvalidArgument.
Result<std::vector<ProcessEntry>> findProcessesByName(std::wstring_view executableName);

// The snapshot entry for `pid`, or ProcessNotFound.
Result<ProcessEntry> findProcessById(ProcessId pid);

} // namespace dai::process
