# DataAcquisitionInterface

[![CI](https://github.com/kaimonp/dataAcquisitionInterface/actions/workflows/ci.yml/badge.svg)](https://github.com/kaimonp/dataAcquisitionInterface/actions/workflows/ci.yml)

A modular C++17 library for acquiring and inspecting data from authorized
Windows x64 processes. Each module is developed and tested on its own; the
unified library `dai.lib` (Module G) is assembled from the tested modules.

**Quick start:** `#include "dai/dai.h"`, link `dai.lib` + `winmm.lib`, and see
`library/README.md` (AcquisitionSession, install, example).

| Module | Status |
|---|---|
| A: Process Management (`modules/process`) | 19/19 tests pass; interfaces frozen |
| B: Memory Region Inspection (`modules/memory`) | 18/18 tests pass |
| C: Memory Acquisition (`modules/acquisition`) | 21/21 tests pass |
| D: Data Interpretation (`modules/interpretation`) | 16/16 tests pass |
| K: Test Harness (`testing/harness`) | 11/11 self-tests + 14/14 pipeline tests pass |
| E: Acquisition Scheduling (`modules/scheduling`) | 18/18 tests pass |
| F: Data Transport (`modules/transport`) | 13/13 tests pass |
| G: Unified library (`library`) | 10/10 tests pass |

## Layout

```
CMakeLists.txt            Root build (all modules)
CMakePresets.json         VS2022 x64 presets
common/                   dai_common: header-only Result<T>/Error + shared build settings
  win32/                  dai_common_win32: Win32 error helpers shared privately by A-C
testing/harness/          Module K (see testing/harness/README.md)
  target/                 TestTarget.exe: controlled process used by every test suite
  include/dai/testing/    TestTargetLayout.h, TestStructures.h, TestLayouts.h (expected results)
                          TestHarness.h: test framework + TargetSession (tests only)
  tests/                  HarnessSelfTests.exe
testing/integration/      PipelineTests.exe: A -> B -> C -> D -> E -> F on a live target
modules/process/          Module A (see modules/process/README.md)
  include/dai/process/    Public headers
  src/                    Implementation + private Win32 helpers
  tests/                  ProcessModuleTests.exe
modules/memory/           Module B (see modules/memory/README.md)
  tests/                  MemoryModuleTests.exe
modules/acquisition/      Module C (see modules/acquisition/README.md)
  tests/                  AcquisitionModuleTests.exe
modules/interpretation/   Module D (see modules/interpretation/README.md)
  tests/                  InterpretationModuleTests.exe
modules/scheduling/       Module E (see modules/scheduling/README.md)
  tests/                  SchedulingModuleTests.exe
modules/transport/        Module F (see modules/transport/README.md), header-only
  tests/                  TransportModuleTests.exe
library/                  Module G: dai.lib, dai/dai.h, AcquisitionSession (see library/README.md)
  examples/               MonitorTelemetry.exe
  tests/                  UnifiedLibraryTests.exe
```

## Visual Studio 2022 setup

**Prerequisite:** in the Visual Studio Installer, choose Modify on VS 2022 and
enable the **Desktop development with C++** workload. Keep its default
components; they include MSVC v143, a Windows 11 SDK and "C++ CMake tools for
Windows".

### Option 1: Open Folder (recommended)
1. *File → Open → Folder…* and select the repository root.
2. VS reads `CMakePresets.json`. In the toolbar, pick configure preset
   **Visual Studio 2022 - x64** and build preset **debug**.
3. *Build → Build All*.
4. *Test → Test Explorer → Run All*, or run `ProcessModuleTests.exe` as the
   startup item.

### Option 2: Generate a .sln
From a "Developer PowerShell for VS 2022":
```powershell
cmake --preset vs2022-x64
start build\vs2022-x64\DataAcquisitionInterface.sln
```
In the solution, set **ProcessModuleTests** as the startup project and use the
x64 Debug or Release configuration.

### Option 3: Command line only
```powershell
cmake --preset vs2022-x64
cmake --build --preset debug
ctest --preset debug
```
Executables are placed in `build\vs2022-x64\bin\<Config>\`.

### Building one module standalone
```powershell
cmake -S modules\process -B build\process -G "Visual Studio 17 2022" -A x64
cmake --build build\process --config Debug
build\process\bin\Debug\ProcessModuleTests.exe
```
The same works for `modules\memory` (`MemoryModuleTests.exe`) and
`modules\acquisition` (`AcquisitionModuleTests.exe`) and `modules\interpretation`
(`InterpretationModuleTests.exe`).

### Settings applied to every target (via `dai_common`)
C++17 (`/std:c++17`), `/permissive-`, `/W4`, `/utf-8`, `/Zc:__cplusplus`, and
these preprocessor definitions:
- `UNICODE`, `_UNICODE`
- `WIN32_LEAN_AND_MEAN`, `NOMINMAX`
- `_WIN32_WINNT=0x0A00`, `NTDDI_VERSION=0x0A000004` (Windows 10 1709+)

## Module A test procedure

### Automated
1. Build Debug and Release.
2. Run `build\vs2022-x64\bin\Debug\ProcessModuleTests.exe` from a normal,
   non-elevated prompt. It starts `TestTarget.exe` from the same folder
   (override with `--target <path>`; run a subset with `--filter <substring>`).
3. Expected result: `19 tests run, 19 passed, 0 failed`, exit code 0.
4. Run it again from an elevated prompt. All tests should still pass;
   `Connection.AccessDenied` should print a note that it was skipped instead of
   failing.

| Test | Verifies | Expected |
|---|---|---|
| UniqueHandle.Lifetime | Handles close on scope exit, move, release, close() | Process handle count returns to its starting value |
| Enumerator.ContainsCurrentProcess | Snapshot enumeration | Own PID present with the correct exe name |
| Enumerator.AccessibleFilter | Filtering by access | Own PID present, PID 0 absent; an invalid access value gives InvalidArgument |
| Enumerator.FindById | Lookup by PID | Own PID found; unused PID gives ProcessNotFound |
| Enumerator.FindByName | Lookup by name | TestTarget found with exact and mixed-case names; unknown name gives an empty list; empty name gives InvalidArgument |
| Query.RejectsNullHandle | Argument validation | InvalidArgument |
| Connection.RejectsPidZero | PID 0 | InvalidArgument; state stays Disconnected |
| Connection.NonexistentPid | Missing PID | ProcessNotFound |
| Connection.AccessDenied | PID 4 with `Inspect` access | AccessDenied with system error 5 (non-elevated) |
| Connection.SelfMetadata | Metadata of own process | Image name, x64, session, creation time all correct |
| Connection.StateGuards | Calls made in the wrong state | AlreadyConnected / NotConnected; disconnect() is idempotent |
| Connection.MoveTransfersOwnership | Move construction and assignment | Handle moves to the new object; the source becomes Disconnected |
| Connection.TestTarget | Connecting to a child with `Inspect` access | Connected, image name TestTarget.exe, x64 |
| Termination.SelfExit | Child exits by itself with code 42 | waitForExit succeeds; state Terminated; exitCode 42 |
| Termination.ExternalKill | Child killed with code 99 | exitCode 99 |
| Termination.DetectedByPolling | refreshState() polling; child exits with code 7 | Terminated; exitCode 7 |
| Termination.ConnectAfterExitFails | Connecting to an exited process | ProcessTerminated |
| Termination.WaitTimeout | Waiting on a running child | Timeout; state stays Connected; a negative timeout gives InvalidArgument |
| Reliability.RepeatedConnectNoHandleLeak | 200 connect/disconnect cycles and 20 enumerations | No failures; handle count unchanged |

Child processes start suspended, so a test always connects before the child can
exit; there are no timing races.

### Manual
1. Run `TestTarget.exe --exit-after-ms 0` (runs until killed); it prints its PID.
2. Task Manager → Details: confirm the PID and that the process runs as a
   64-bit process.
3. Run `ProcessModuleTests.exe --filter Enumerator` and confirm it passes while
   the manual instance is also running.
4. Close TestTarget with Ctrl+C.

## Module B test procedure

Run `build\vs2022-x64\bin\Debug\MemoryModuleTests.exe` (same `--target` /
`--filter` options). Expected: `18 tests run, 18 passed, 0 failed`.
`ctest --preset debug` runs the tests for every module.

### How the expected results are made deterministic
Each target-based test starts its own `TestTarget.exe --serve`, which:
1. Allocates the blocks listed in `testing/harness/include/dai/testing/TestTargetLayout.h`
   with `VirtualAlloc`. The OS picks the addresses; nothing is hardcoded.
2. Prints `REGION <name> <base> <pages>` for each block, then `READY`.
3. Runs commands sent on stdin (`protect`, `commit`, `decommit`, `release`,
   `write`, `query`, `exit`) and replies `OK`, or `ERR <win32-error> ...` on failure.

The tests compare every field `VirtualQueryEx` reports with values computed
from that header and the reported base addresses.

| Block | Pages | Setup | Expected |
|---|---|---|---|
| `rw` | 16 | commit `PAGE_READWRITE` | 1 region, Committed, Readable |
| `ro` | 4 | commit `PAGE_READONLY` | Readable |
| `noaccess` | 4 | commit `PAGE_NOACCESS` | Inaccessible |
| `guard` | 4 | commit `PAGE_READWRITE \| PAGE_GUARD` | Inaccessible |
| `reserved` | 16 | reserve only | Reserved, protection 0, NotCommitted |
| `mixed` | 8 | reserve, then commit pages 0-1 RW, 2-3 RO, 6-7 NOACCESS | 4 regions sharing one allocation base |
| `dynamic` | 4 | commit `PAGE_READWRITE` | changed by the tests at run time |
| `values` | 1 | commit `PAGE_READWRITE` | documented typed values (Module C) |

Contents: `rw`, `dynamic` and the committed `mixed` pages hold `patternByte(seed, offset)`.
`ro` is all zeros. `values` holds one value of every integer and float type, NaN, infinity,
an unaligned uint32, a 64-element array and a uint32 in its last 4 bytes. The page after
`values` is never mapped, so a read that crosses it is a deterministic partial read.

| Test | Verifies | Expected |
|---|---|---|
| Protection.Classification | `isReadable`/`isWritable`/... and `describe` | Guard pages unreadable; names like `PAGE_READWRITE\|PAGE_GUARD` |
| System.MemoryInfo | `systemMemoryInfo()` | 4 KiB pages, 64 KiB granularity, valid user range |
| Summary.SyntheticRegions | `summarizeRegions` on a fixed list | Exact counts and byte totals |
| Query.ArgumentErrors | Null and pseudo handles | InvalidArgument |
| Query.SimpleBlocks | Every simple block | Exact base, size, state, protection, allocation base/protection, type |
| Query.InteriorAddress | Query mid-block | Region starts at that page; allocation base unchanged |
| Query.InvalidAddress | Above the user space / kernel address | InvalidAddress |
| Query.AccessRequirements | `SYNCHRONIZE`-only and limited handles | AccessDenied (error 5); limited handle's result is reported |
| Allocation.MixedLayout | `enumerateAllocation` on `mixed` | 4 exact regions; free address gives InvalidAddress |
| Enumerate.FullAddressSpace | Whole user space | Contiguous from 0 to the top; every block present; byte totals add up |
| Enumerate.RangeAndFilter | Range over `mixed`; `includeFree=false` | Exactly 4 regions; no free regions |
| Enumerate.OptionErrors | Empty range, maxRegions 0 or 3, start too high, end clamped | InvalidArgument / LimitExceeded / InvalidAddress / clamped |
| Change.ProtectSplitsAndMerges | Page 1 of `dynamic` set to RO, then back to RW | 1 region becomes 3, then 1 again; target reports old protection |
| Change.GuardNoAccessExecute | `dynamic` set to RW+GUARD, NOACCESS, EXECUTE_READ | Accessibility follows each change; allocation protection unchanged |
| Change.DecommitAndRecommit | Decommit and recommit pages; commit part of `reserved` | Committed/Reserved split exactly as expected |
| Change.ReleaseBecomesFree | Release `ro` | Free, all attributes 0; enumerateAllocation gives InvalidAddress |
| Reliability.RepeatedEnumerationStable | 25 full enumerations | Block regions identical each time; no handle leak |
| Termination.ExitedProcess | Query after the target exits | ProcessTerminated from all three functions |

## Module C test procedure

Run `build\vs2022-x64\bin\Debug\AcquisitionModuleTests.exe`. Expected:
`21 tests run, 21 passed, 0 failed`. Every feature is tested with both
successful and deliberately invalid reads.

| Test | Successful reads | Deliberately invalid reads |
|---|---|---|
| Config.Validation | Defaults; valid config accepted | 0 chunk / 0 max rejected; config unchanged |
| Arguments.InvalidRequests | Read of a local value | Null/pseudo handle, size 0, null buffer, over limit, count 0, count overflow, above user space, kernel address, range crossing the top, null page |
| Typed.Integers | u8 to i64 at documented offsets | Typed read from a no-access page |
| Typed.FloatingPoint | float, double; NaN/inf returned by `read<T>` | `readFinite` rejects NaN and infinity; read from a reserved page |
| Typed.UnalignedAndEnum | Unaligned uint32 at 0x41 and at 3 shifts; enum | n/a |
| Typed.Array | 64-element array; single element | Array running off the end of the page gives PartialRead |
| Typed.Validated | Predicates that pass | Predicate rejects; unreadable address gives a read error, not a validation failure |
| Bytes.FullBlockAllChunkSizes | 64 KiB block with chunk sizes 64 KiB / 4 KiB / 1000 / 1 MiB; exact system-call counts | Block over `maxReadSize` rejected with 0 system calls |
| Bytes.ReadSizesAndPageBoundaries | 45 offset/size pairs across page boundaries | 2 bytes crossing into unmapped memory |
| Invalid.InaccessiblePages | Readable page in the same allocation | No-access, reserved, mixed no-access segment |
| Invalid.FreeAndReleasedMemory | `ro` reads as zeros | Unmapped granule; `ro` after release |
| Invalid.GuardPageNotTouched | Target confirms the guard flag is intact | Guard page reads fail |
| Partial.StrictReadFails | 4 bytes inside the page | 8 bytes crossing the page end: PartialRead names the first unreadable byte |
| Partial.LenientTail | Complete lenient read | 4 of 8 bytes, range {4,4}, zero fill |
| Partial.MixedSpan | Readable pages match the pattern (3 chunk sizes) | Reserved + no-access pages merged into one range; unaligned boundary |
| Partial.HoleInMiddle | Reads avoiding the hole; restored block | No-access page in the middle: exact range; strict read fails |
| Repeated.ObservesTargetChanges | Value changed by the target is read | Target refuses to write a read-only block |
| Repeated.ReliableUnderLoad | 3000 reads identical; exact statistics; no handle leak | 1000 reads that must fail every time |
| Access.HandleWithoutVmRead | Full handle; VM_READ-only handle | Query-only handle gives AccessDenied (error 5) |
| Termination.ReadAfterExit | Read before exit | Typed, lenient and array reads give ProcessTerminated |
| Statistics.ExactCounts | Exact counters for a scripted mix of reads | Reset clears counters and lastError |

## Module D test procedure

Run `build\vs2022-x64\bin\Debug\InterpretationModuleTests.exe`. Expected:
`16 tests run, 16 passed, 0 failed`. Module D is pure computation, so no
target process is started.

The inputs are byte images of the structures documented in
`testing/harness/include/dai/testing/TestStructures.h`:
- `Vec3`: 12 bytes, alignment 4.
- `PlayerRecord`: 80 bytes, alignment 8, with 4 bytes of interior padding and
  7 bytes of tail padding.
- `WireHeader`: 15 bytes, packed, big-endian.

Their offsets, sizes and alignments are pinned with `static_assert` against
the compiler's own layout. Byte images are written field by field, so padding
contents are exact.

| Test | Verifies | Expected |
|---|---|---|
| Primitive.LittleEndian | All primitive widths and an enum at unaligned offsets | Exact values |
| Primitive.BigEndian | Integers, negative integers, float and double in big-endian | Exact values; LE/BE of the same bytes differ as expected |
| Primitive.Bounds | Last fitting value; one byte over; offset overflow; empty or null buffer | OutOfBounds / InvalidArgument |
| Primitive.Arrays | BE and LE uint16/int16 arrays | Exact vectors; count 0, too many and overflow rejected |
| Layout.PlayerRecordAndPadding | Layout from `offsetof` values | Size 80, alignment 8, padding {28,4} and {73,7} |
| Layout.Rejections | 23 invalid layouts (bounds, overlap, alignment, names, counts, strides, constraint misuse, overflow) | Each InvalidLayout, naming the field |
| Layout.PackedAlignmentPolicy | Packed wire format | Accepted with AllowUnaligned; rejected under RequireNatural, naming the misaligned field |
| Struct.PlayerRecord | Every field of three documented records, including nested Vec3, array and string | Exact values |
| Struct.ByteOrder | Big-endian header; same bytes as LE; per-field override | Exact values in each mode |
| Struct.Arrays | 5 packed records; stride 96 with filler; nested `points[3]` | Exact values; count 0, too many and stride too small rejected |
| Struct.Bounds | 79-byte buffer; empty buffer; extra bytes | OutOfBounds / InvalidArgument / accepted |
| Malformed.FieldsAndPadding | bool=2, wrong magic, out-of-range values, NaN, infinity in a nested field, bad array element, unterminated string, control character, non-zero padding | MalformedData with the exact field path; lenient settings accept |
| Malformed.SourceAddress | Aligned and misaligned source addresses; stride misaligning element 1; packed layout | MalformedData only when misaligned under RequireNatural |
| Value.Accessors | Kinds, no implicit conversions, 11 invalid paths, bytes | Exact |
| Separation.RawAndInterpreted | Raw bytes unchanged; values survive the raw buffer being freed; error codes | Interpretation codes never overlap acquisition codes |
| Reliability.RepeatedInterpretation | 200 interpretations of 16 records | Identical output each time |

## Module K and pipeline test procedure

```powershell
build\vs2022-x64\bin\Debug\HarnessSelfTests.exe   # 11 tests: the target and harness themselves
build\vs2022-x64\bin\Debug\PipelineTests.exe      # 14 tests: A -> B -> C -> D -> E -> F on a live target
ctest --preset debug                                 # all 9 suites
```

The self-tests check the target's layout, contents, protocol, error replies,
live telemetry and lifecycle using raw `ReadProcessMemory`, independent of
every DAI module. The pipeline tests run the complete acquisition-to-
interpretation path on a real process and check which stage reports each
failure. Details: `testing/harness/README.md`.

## Module E test procedure

Run `build\vs2022-x64\bin\Debug\SchedulingModuleTests.exe`. Expected:
`18 tests run, 18 passed, 0 failed`. No target process is needed; the
scheduled acquisition of live target data is covered by `PipelineTests.exe`
(`Scheduled.*`).

The policy arithmetic is tested exactly through the pure planner. Threaded
behavior is tested on real worker threads: the guarantees (no overlap, exact
grid, ordering) are checked strictly, while timing tolerances are wide enough
for a loaded machine. Every suite passed 5 sequential and 3 parallel
(`ctest -j 8`) Release runs.

| Test | Verifies | Expected |
|---|---|---|
| Planner.FixedRate | On time, exactly on a slot, overruns, later slots, early manual run, non-integral interval, a slot missed by 100 ns | Exact next time, slot index and skipped count |
| Planner.FixedDelay | Next run after a short and a long run | `finish + interval`, nothing skipped |
| Config.ValidationAndStates | Missing function, zero, negative or unknown values; start/trigger/configure in the wrong state | InvalidArgument / InvalidState; stop wakes a waiting worker at once |
| Interval.FixedRateAccuracy | 15 runs at 20 ms | Scheduled times exactly on the grid; mean period 18-22 ms; lateness < 15 ms; Completed |
| Interval.TimestampsAndSequence | 30 runs | Contiguous sequence; scheduled ≤ start ≤ finish; wall clock inside the test window; lastRun matches |
| Interval.FixedDelaySpacing | 15 ms task, 10 ms delay | ≥ 9 ms from every finish to the next start; nothing skipped |
| Interval.ChangeWhileRunning | 100 ms changed to 5 ms mid-wait | Next 10 runs within 90 ms on an exact 5 ms grid |
| Overlap.WithinTask | 23 ms runs at a 5 ms interval, plus triggers | Never more than one active; scheduled runs on the grid; slots skipped |
| Overlap.ExclusionGroup | Two tasks without a group (control) and with one | Without: they overlap (independent threads). With: never overlap; wait time reported |
| Cancel.Cooperative | Stop during a cancellable run; token behavior | Stop in < 200 ms; counted as cancelled, not failed |
| Cancel.StopTimeout | Task ignores its token | `stop(50 ms)` gives Timeout and Stopping; restart refused; `stop()` then succeeds |
| Cancel.ControlFromInsideTask | stop/start called from the task | InvalidState; requestStop works |
| Errors.FailuresRecorded | Errors and an exception in some runs | Exact success/failure counts; schedule continues; TaskFailed keeps the exception text |
| Trigger.ManualRunsCoalesce | 6 trigger requests around a 20 ms run | 3 runs, all manual, never overlapping; trigger after stop refused |
| Sync.CompletionAndWaiting | maxRuns, waiting before start, waiting beyond completion, timeout | Completed; InvalidState / Timeout as documented |
| Sync.RestartContinuesSequence | Stop, change interval, restart | Sequence numbers keep counting; statistics cumulative |
| Sync.StatusSnapshotsUnderLoad | 4 threads reading status() during 1 ms runs | Every snapshot internally consistent |
| Cleanup.DestructorStopsWorker | Destroying a running task | Worker stopped and joined; no runs afterwards |

Scheduled pipeline tests (`PipelineTests.exe --filter Scheduled`):

| Test | Verifies |
|---|---|
| Scheduled.TelemetryAcquisition | 60 runs of C+D at 5 ms while the target updates: no failures, no overlap, ticks never go backwards, mean period 4 to 6.5 ms |
| Scheduled.TargetExitDuringSchedule | Target killed mid-schedule: runs keep going, fail with ProcessTerminated, and stop cleanly; A reports exit code 4 |
| Scheduled.SharedReaderWithExclusion | Two tasks share one MemoryReader through an ExclusionGroup: no overlap, reader counters exact |

## Module F test procedure

Run `build\vs2022-x64\bin\Debug\TransportModuleTests.exe`. Expected:
`13 tests run, 13 passed, 0 failed`. The full six-module pipeline is covered
by `PipelineTests.exe --filter Transport`. Module F ran 35 times on its own
and all 8 suites ran 11 times (including `ctest -j 8`) without a failure.

| Priority | Test | Verifies |
|---|---|---|
| | Config.CreateAndEmpty | Invalid configs rejected; empty channel: sequence 0, NoData, no history |
| 1. Immutable | Immutable.SnapshotsNeverChange | Const-only access (compile-time check); a held snapshot keeps its value and storage through 50 publications and outlives the channel |
| 2. Sync | Sync.WaitForNewer | Blocks until published; returns at once if newer exists; Timeout after the requested time |
| 2. Sync | Sync.OrderingRules | Older or future acquisition times rejected; equal times allowed |
| 2. Sync | Sync.ConcurrentProducers | 4 producers × 500 publications: none rejected, contiguous sequences, every value once, times ordered |
| 3. Readers | Readers.ManySimultaneousMonotonic | 8 readers (blocking and polling) during 3000 publications: strictly increasing sequences, values match, all reach the final snapshot |
| 3. Readers | Readers.HistoryWithoutLoss | Ring of 5: exact retained range and `missed` count; a keeping-up reader sees all 500 exactly once |
| 4. Metadata | Metadata.TimestampsAndSequences | Sequences 1..20 including failures; acquisition ≤ publish; wall clock in range; age; counters |
| 5. Atomic | Atomic.NoPartialPublication | 8 KiB payloads, 6 readers, 5000 publications: no torn payload, metadata always matches its payload |
| Validity | Validity.FailuresAndLatestValid | Failed snapshot keeps the producer's error; `latestValid` keeps the last value; freshness Failed |
| Validity | Validity.RepeatedFailuresCoalesced | 100 identical failures: 1 snapshot, 99 suppressed, 1 consumer wake-up; new error and recovery published; can be turned off |
| 6. Stopped | Stopped.StaleWhenUpdatesStop | Quiet producer: same snapshot, Stale after 50 ms (deterministic boundary), Timeout; Fresh again on resume |
| 6. Stopped | Stopped.CloseWakesConsumers | 4 waiters woken in under 1 ms with the close reason; last value readable; publish refused; first reason kept |

Full pipeline tests:

| Test | Verifies |
|---|---|
| Transport.FullPipelineToConsumers | E schedules C+D every 2 ms; torn samples retried before publishing; 4 consumer threads each receive all 200 snapshots with no torn data, increasing sequences, ordered times and non-decreasing ticks |
| Transport.ConsumersWhenTargetStops | Target killed: 10 failed runs give 1 failure snapshot + 9 suppressed; the producer closes the channel; the consumer sees the failure then ChannelClosed; the last good value stays available and becomes Stale |

## Module G test procedure

Run `build\vs2022-x64\bin\Debug\UnifiedLibraryTests.exe`. Expected:
`8 tests run, 8 passed, 0 failed`. This executable links only `dai.lib`.
`ctest --preset debug` runs all 9 suites (A-G, the harness and the pipeline).

Manual check with the example program:
1. `build\vs2022-x64\bin\Release\TestTarget.exe --serve --exit-after-ms 0`.
   Note `pid=` and the `STRUCT Telemetry 0x...` address, then type `live start 10`.
2. In another window, run
   `build\vs2022-x64\bin\Release\MonitorTelemetry.exe <pid> <address> 3000 100`.
   It prints `#n tick=... value=...` lines.
3. Type `kill 3` in the TestTarget window. The monitor prints one `FAILED:
   ProcessTerminated` snapshot, then `channel closed`, then
   `process: Terminated (exit code 3)` and `stopped by failures=yes`.

Details: `library/README.md`.

## Continuous integration

`.github/workflows/ci.yml` runs on every push to `main`, on pull requests, and
on demand (*Actions → CI → Run workflow*). It uses `windows-2022` (VS 2022),
with one job each for Debug and Release:

1. Configure with `-DDAI_WARNINGS_AS_ERRORS=ON` (MSVC `/WX`).
2. Build everything: all modules, the unified library, the example and all
   test suites.
3. `ctest`: all 9 suites.
4. `cmake --install`, then build and run `packaging/consumer-check`: an
   independent application that uses only the installed package, through
   `find_package(dai)`.
5. On failure, upload the CTest log as an artifact.

**Timing tolerance.** Shared runners are slower than a workstation, so CI sets
`DAI_TEST_TIMING_SCALE=3`. This widens only the 20 speed checks (such as
"finished within X ms" or "made at least N runs"). Correctness checks are
never relaxed: ordering, no overlap, exact grids, and nothing torn, lost or
misattributed. Locally the scale defaults to 1. To reproduce CI:

```powershell
cmake -S . -B build\ci-local -G "Visual Studio 17 2022" -A x64 -DDAI_WARNINGS_AS_ERRORS=ON
cmake --build build\ci-local --config Release --parallel
$env:DAI_TEST_TIMING_SCALE = "3"; ctest --test-dir build\ci-local -C Release
```

## Releases

Each release is a zip, `dai-<version>-windows-x64.zip`, with a `.sha256`
file. It contains the public headers, `dai.lib` (Release), `daid.lib` (Debug),
a CMake package (`find_package(dai)`) and `BUILDINFO.txt`. See
`packaging/README.md` for the contents and the 1.x compatibility promise, and
`CHANGELOG.md` for what changed.

`.github/workflows/release.yml` builds, tests, packages and verifies a release:
- **Run manually** (*Actions → Release → Run workflow*) for a dry run. It
  produces the zip as a downloadable workflow artifact and publishes nothing.
- **Push a tag `vX.Y.Z`** to run the same steps and then publish a GitHub
  release with the zip, the checksum and the matching `CHANGELOG.md` section.
  The tag must equal the version in `library/include/dai/Version.h`.

Before every release it verifies the package itself, not the build tree. It
extracts the zip into a fresh folder, then builds and runs
`packaging/consumer-check` in Debug and Release using only `find_package`.

Release procedure:
1. Update `Version.h` and `CHANGELOG.md`. Push, and wait for **CI** to pass.
2. Run the **Release** workflow manually. Download the artifact and inspect
   it if you like.
3. Tag the commit CI passed on, then push the tag:
   `git tag -a v1.0.0 -m "dai 1.0.0"`, then `git push origin v1.0.0`.

To build and verify a package locally:
```powershell
cmake --build --preset debug --parallel; cmake --build --preset release --parallel
powershell -ExecutionPolicy Bypass -File packaging\package.ps1 -BuildDir build\vs2022-x64 -OutDir dist
powershell -ExecutionPolicy Bypass -File packaging\verify-package.ps1 -Zip dist\dai-1.0.0-windows-x64.zip -WorkDir $env:TEMP\dai-verify
```
