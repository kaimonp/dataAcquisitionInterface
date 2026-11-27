// ProcessQuery.h - Metadata queries on an already-open process handle.
//
// Windows behavior:
//   - Requires a handle with at least PROCESS_QUERY_LIMITED_INFORMATION.
//   - The image path comes from QueryFullProcessImageNameW (Win32 path format).
//   - Architecture comes from IsWow64Process2 (Windows 10 1709+). Limitation:
//     an x64 process emulated on an ARM64 host is not WOW64 and is reported as
//     the native architecture (ARM64).
//   - Once the process has exited, QueryFullProcessImageNameW fails (observed:
//     ERROR_GEN_FAILURE, 31) even though the handle is still valid, so this
//     query fails with SystemError. Check liveness first when that matters.
#pragma once

#include "dai/common/Result.h"
#include "dai/process/ProcessTypes.h"

namespace dai::process {

// Fills every ProcessMetadata field. Any failing system call fails the whole
// query; no field is silently left at its default.
Result<ProcessMetadata> queryProcessMetadata(NativeHandle process);

} // namespace dai::process
