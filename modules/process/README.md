# Module A: Process Management (`dai_process`)

Discovers Windows processes, opens and closes handles with explicitly limited
rights, reads process metadata, and tracks whether a connected process is still
running.

## Dependencies

| Dependency | Kind | Notes |
|---|---|---|
| `dai_common` (`common/include/dai/common/Result.h`) | header-only | `Result<T>`, `Error`, `ErrorCode`, plus shared compile settings |
| `dai_common_win32` | header-only, private | Win32 error-message helpers shared with Modules B and C |
| `kernel32.lib` | Windows SDK | Linked by default by MSVC. No other libraries. |
| Windows 10 1709 or later | runtime | Needed for `IsWow64Process2` |

The module has no dependency on any other DAI module. `<windows.h>` is
included only in `.cpp` files and the private `src/Win32Support.h`. Public
headers use `NativeHandle` (`void*`, the underlying type of `HANDLE`).

## Public headers (`include/dai/process/`)

| Header | Contents |
|---|---|
| `ProcessTypes.h` | `ProcessId`, `NativeHandle`, `ProcessEntry`, `ProcessMetadata`, `ProcessAccess`, `ProcessArchitecture`, `ConnectionState`, `toString(...)`, `hostArchitecture()` |
| `UniqueHandle.h` | `UniqueHandle`: a move-only owner of a `HANDLE` |
| `ProcessEnumerator.h` | `enumerateProcesses`, `enumerateAccessibleProcesses`, `findProcessesByName`, `findProcessById` |
| `ProcessQuery.h` | `queryProcessMetadata(NativeHandle)` |
| `ProcessConnection.h` | `ProcessConnectionConfig`, `ConnectionStatus`, `ProcessConnection` |

## API summary

Every fallible call returns `dai::Result<T>`. Check `hasValue()` (or use it as
a `bool`) before calling `value()`. On failure, `error()` gives an `Error` with
these fields:
- `code`: an `ErrorCode`.
- `systemError`: the raw Win32 `GetLastError()` value, or 0.
- `context`: the failing call plus the system's message text.

No function ignores a failed system call without reporting it.

### Discovery (free functions, no state)

```cpp
Result<std::vector<ProcessEntry>> enumerateProcesses();                       // Toolhelp32 snapshot
Result<std::vector<ProcessEntry>> enumerateAccessibleProcesses(ProcessAccess); // only processes OpenProcess accepts
Result<std::vector<ProcessEntry>> findProcessesByName(std::wstring_view);     // case-insensitive, exact file name
Result<ProcessEntry>              findProcessById(ProcessId);                 // ProcessNotFound if absent
```

### Connection lifecycle

| Shared-interface role | `ProcessConnection` member |
|---|---|
| Initialization | `ProcessConnection{}` / `ProcessConnection{config}` |
| Configuration | `configure(config)` (only while Disconnected) |
| Execution | `connect(pid)`, `refreshState()`, `waitForExit(timeout)` |
| Status | `status()` → `{state, pid, exitCode}`, `metadata()` |
| Error reporting | return values, plus `lastError()` (most recent failure) |
| Cleanup | `disconnect()` (idempotent) / destructor |

```
Disconnected --connect()--> Connected --exit seen by refreshState()/waitForExit()--> Terminated
     ^                          |                                                        |
     +------ disconnect() ------+---------------------- disconnect() --------------------+
```

`ProcessAccess` levels (the only rights this module ever requests):

| Level | Win32 rights | Use |
|---|---|---|
| `QueryLimited` (default) | `PROCESS_QUERY_LIMITED_INFORMATION \| SYNCHRONIZE` | metadata, liveness, exit code |
| `Inspect` | `PROCESS_QUERY_INFORMATION \| PROCESS_VM_READ \| SYNCHRONIZE` | needed later by Modules B/C |

`connect()` error codes: `AlreadyConnected`, `InvalidArgument` (pid 0),
`ProcessNotFound`, `AccessDenied`, `ArchitectureMismatch` (when
`requireSameArchitecture` is set), `ProcessTerminated`, `SystemError`.

### Example

```cpp
#include "dai/process/ProcessConnection.h"
#include "dai/process/ProcessEnumerator.h"

using namespace dai::process;

auto matches = findProcessesByName(L"TestTarget.exe");
if (!matches || matches->empty()) { /* report matches.error().describe() or "not running" */ }

ProcessConnection connection{ProcessConnectionConfig{ProcessAccess::Inspect, true}};
if (auto ok = connection.connect(matches->front().pid); !ok) {
    std::printf("%s\n", ok.error().describe().c_str());
    return;
}

auto state = connection.refreshState();
if (state && *state == ConnectionState::Terminated) {
    std::printf("exited with %u\n", *connection.status().exitCode);
}
connection.disconnect();
```

## Windows-specific behavior

- **Snapshots go stale immediately.** A process in `enumerateProcesses()` may
  already have exited by the time you call `connect()`. Handle
  `ProcessNotFound` and `ProcessTerminated`.
- **PID reuse.** Windows reuses a PID only after every handle to the old
  process is closed. `ProcessConnection` keeps its handle open even in the
  Terminated state, so `nativeHandle()` can never quietly refer to a different
  process. To identify a process across reconnects, use the pair
  `(pid, metadata.creationTime)`.
- **Protected and system processes** (PID 4, csrss, anti-malware services) fail
  with `AccessDenied`. PID 0 is always rejected.
- **Architecture.** `IsWow64Process2` reports WOW64 (32-bit) targets correctly.
  It reports an x64 process emulated on an ARM64 machine as ARM64.
- **Pseudo-handles.** Never wrap `GetCurrentProcess()` in `UniqueHandle`. Its
  value (-1) equals `INVALID_HANDLE_VALUE` and is treated as "no handle".
- **Destructor close failures.** `UniqueHandle`'s destructor and `reset()`
  cannot report a `CloseHandle` failure. Call `close()` when the result matters.
- **Threading.** `ProcessConnection` has no internal synchronization; use it from
  one thread or guard it yourself. The borrowed `nativeHandle()` may be used
  from several threads at once, as long as no thread calls `disconnect()`
  meanwhile.

## Integration instructions

1. In CMake: `add_subdirectory(modules/process)` and
   `target_link_libraries(<your target> PRIVATE dai::process)`. Include paths
   and compile settings come along with the target.
2. Without CMake: add the four `src/*.cpp` files to a static library project,
   add `modules/process/include`, `modules/process/src` (private) and
   `common/include` to the include directories, and copy the preprocessor
   definitions from `common/CMakeLists.txt`.
3. Later modules should take a `NativeHandle` (from
   `ProcessConnection::nativeHandle()`), not a `ProcessConnection`, so that they
   don't depend on this module's classes. They also need the connection to use
   `ProcessAccess::Inspect`.
