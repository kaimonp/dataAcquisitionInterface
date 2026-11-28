# Module G: Unified library (`dai.lib`)

One static library containing Modules A to F, plus the `AcquisitionSession`
facade that runs the complete pipeline:

```
attach (A) ─► addPoint: region check (B) ─► start ─► per point, on its own worker thread (E):
      read (C) ─► interpret (D) ─► validate (optional) ─► publish (F) ─► consumers
```

## What "unified" means here

- **Built from the module targets.** `library/CMakeLists.txt` collects every
  `.cpp` from `dai_process`, `dai_memory`, `dai_acquisition`,
  `dai_interpretation` and `dai_scheduling` (Module F is header-only). The
  unified library therefore always contains exactly the code the module
  tests verify. The modules remain independently buildable and testable.
- **One header, one library.** `#include "dai/dai.h"` and link `dai.lib`
  and `winmm.lib`. `UnifiedLibraryTests.exe` and `MonitorTelemetry.exe` link
  nothing else, which proves the library is self-contained.
- **Public headers are Windows-free.** None includes `<windows.h>`, so
  consumers need no `UNICODE`/`NOMINMAX`/`WIN32_LEAN_AND_MEAN` settings. This
  was checked by building an out-of-tree project against the installed
  package with no definitions at all.
- **Duplicated helpers merged.** The Win32 error helpers that Modules A, B
  and C each carried privately are now one header,
  `common/win32/include/dai/common/win32/SystemError.h` (target
  `dai_common_win32`, private and not installed). The module tests pass
  unchanged.

## Using the library

### From this repository (CMake)
```cmake
add_subdirectory(path/to/DataAcquisitionInterface)
target_link_libraries(my_app PRIVATE dai::dai)
```

### From a release package (or a local install)
Download `dai-<version>-windows-x64.zip` from the GitHub release, or build one
with `packaging/package.ps1`; see `packaging/README.md`. Then:
```cmake
find_package(dai 1.0 CONFIG REQUIRED)   # CMAKE_PREFIX_PATH = the extracted folder
target_link_libraries(my_app PRIVATE dai::dai)
```
The package holds `lib/dai.lib` (Release, `/MD`) and `lib/daid.lib` (Debug,
`/MDd`); `find_package` picks the right one. A plain Visual Studio project
adds `<package>\include` to its include path and links `dai.lib` or
`daid.lib`, plus `winmm.lib`.

### Example
```cpp
#include "dai/dai.h"

auto session = dai::AcquisitionSession::attach(pid).value();      // or attachByName(L"App.exe")

dai::AcquisitionPoint point;
point.name = "telemetry";
point.address = documentedAddress;
point.layout = telemetryLayout;                // a validated dai::interpretation::StructLayout
point.interval = std::chrono::milliseconds(10);
point.staleAfter = std::chrono::milliseconds(50);
point.validate = sequenceLockConsistent;       // optional cross-field check
point.attemptsPerRun = 3;                      // retry torn/malformed reads within a run
auto channel = session->addPoint(point).value();

session->start();
std::uint64_t last = 0;
while (auto next = channel->waitForNewer(last, std::chrono::seconds(1))) {
    last = next->sequence();
    if (next->isValid()) use(next->value()->front(), next->acquisitionTime());
}   // ends with ChannelClosed when the session stops or the target dies
```
`examples/MonitorTelemetry.cpp` is a complete program built this way.

## AcquisitionSession

| Shared-interface role | Member |
|---|---|
| Initialization | `attach(pid, SessionConfig)`, `attachByName(name, SessionConfig)` |
| Configuration | `SessionConfig`, `addPoint(AcquisitionPoint)` (before `start`) |
| Execution | `start()` |
| Status | `status()` (process, plus each point's task, channel and read statistics), `target()`, `channel(name)` |
| Error reporting | `Result<T>`; module error codes pass through unchanged |
| Cleanup | `stop(timeout)`, destructor (stops points, closes channels) |

`addPoint` validates before any acquisition happens:
- **InvalidArgument:** name, layout, count, stride, interval, attempts, or an
  address misaligned for the layout.
- **LimitExceeded:** larger than `maxReadSize`.
- **Region check (`verifyRegions`):** every byte must be committed and
  readable now. Otherwise `MemoryInaccessible`, or Module B's
  `InvalidAddress`.

Each point owns its own `MemoryReader`, `PeriodicTask` and `SnapshotChannel`,
so points share no mutable state.

**Change-only publishing.** `AcquisitionPoint::publishOnlyChanges` (off by
default) publishes a sample only when it differs from the latest one.
- Unchanged samples are recorded as confirmations, so consumers aren't woken,
  but `channel->freshness()` keeps reporting the data as `Fresh` while it
  keeps being acquired.
- Measured: 31 runs of static data gave 1 snapshot and 30 confirmations,
  Fresh at 6× `staleAfter`. A one-byte change in the target published
  snapshot 2. After stop, the data turned Stale.

**Failure backoff.** `SessionConfig::failureBackoff` (off by default)
lengthens a failing point's interval; see Module E. Measured: about 13
attempts in 400 ms after the target died, instead of about 200.

**Repeated failures.** This resolves the open item from Module E.
- The channel coalesces identical consecutive failures, so consumers see
  one failure snapshot.
- After `SessionConfig::maxConsecutiveFailures` failed runs in a row
  (default 10), the point stops its worker and closes its channel with the
  last error. When the target dies, work therefore stops after a bounded
  number of attempts and consumers learn why.
- Measured with a limit of 5: exactly 5 failed runs per point, 1 failure
  snapshot plus 4 suppressed, and no runs afterwards.

## Tests

`build\vs2022-x64\bin\Debug\UnifiedLibraryTests.exe`: 10 tests, linking only
`dai.lib`.

| Test | Verifies |
|---|---|
| Unified.OneLibraryAllModules | One call into each of Modules A-F through `dai/dai.h` and `dai.lib` |
| Unified.SharedWin32Helpers | Errors from A, B and C still carry system messages and hex addresses after the merge |
| Session.AttachErrors | pid 0, unknown name, ambiguous name (lists the pids), attach by pid |
| Session.AddPointValidation | 12 invalid points rejected (arguments, size limit, no-access, reserved, crossing into unmapped memory, above user space); duplicate name; state rules |
| Session.EndToEnd | 3 points (8 players at 10 ms, live telemetry at 2 ms with validation, big-endian header at 20 ms); consumer threads check every snapshot; no failures |
| Session.TargetDeathStopsAllWork | Target killed: every point stops after exactly 5 failed runs, 1 failure snapshot + 4 suppressed, channels closed with ProcessTerminated, no further runs, last good data kept |
| Session.ValidationRetriesWithinRun | A check that fails every other call: 2 attempts give 0 failures; 1 attempt gives alternating failures |
| Session.StopAndDestructorCloseChannels | stop closes channels (Cancelled) and is idempotent; no restart; channels outlive the session; destroying a running session wakes consumers in < 1 s |
| Session.FailureBackoff | Target killed with backoff and no auto-stop: attempts bounded (backoff at its 40 ms cap), still one failure snapshot |
| Session.PublishOnlyChanges | Static data: 1 snapshot, all other runs confirmations, Fresh at 6x staleAfter; a target-side change publishes; Stale after stop |

Additionally verified:
- all 9 suites pass in Debug and Release (11 repeated runs, including `ctest -j 9`);
- Modules A, B and C still build and pass on their own;
- the library builds standalone;
- an out-of-tree consumer builds against the installed package;
- `MonitorTelemetry` was run against a live TestTarget that was killed
  mid-run.
