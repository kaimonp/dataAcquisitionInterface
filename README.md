# DataAcquisitionInterface

A modular C++17 library for acquiring and inspecting data from authorized
Windows x64 processes. Each module is developed and tested on its own; a unified
library is assembled only after every module passes its tests.

| Module | Status |
|---|---|
| A: Process Management (`modules/process`) | 19/19 tests pass; interfaces frozen |
| B: Memory Region Inspection (`modules/memory`) | 18/18 tests pass |
| C: Memory Acquisition (`modules/acquisition`) | 21/21 tests pass; awaiting review |
| D: Data Interpretation | Not started |
| E: Acquisition Scheduling | Not started |
| F: Data Transport | Not started |

## Layout

```
CMakeLists.txt            Root build (all modules)
CMakePresets.json         VS2022 x64 presets
common/                   dai_common: header-only Result<T>/Error + shared build settings
testing/TestTarget/       Controlled process used by every module's tests
  include/dai/testing/    TestTargetLayout.h: documented layout and values (expected results)
                          TestHarness.h: shared test framework + TargetSession (tests only)
modules/process/          Module A (see modules/process/README.md)
  include/dai/process/    Public headers
  src/                    Implementation + private Win32 helpers
  tests/                  ProcessModuleTests.exe
modules/memory/           Module B (see modules/memory/README.md)
  tests/                  MemoryModuleTests.exe
modules/acquisition/      Module C (see modules/acquisition/README.md)
  tests/                  AcquisitionModuleTests.exe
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
`modules\acquisition` (`AcquisitionModuleTests.exe`).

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
1. Allocates the blocks listed in `testing/TestTarget/include/dai/testing/TestTargetLayout.h`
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
