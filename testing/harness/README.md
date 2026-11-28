# Module K: Test Harness (`testing/harness`)

This is the controlled target process plus the test interface every DAI test
suite builds on, kept in one place so the remaining modules can be tested
together. All of it is test code; no module library links it.

| Part | What it is |
|---|---|
| `target/TestTarget.cpp` → `TestTarget.exe` | Controlled process: documented memory layout, documented structures, live-updating telemetry, lifecycle control |
| `include/dai/testing/TestTargetLayout.h` | Expected results: blocks, protections, byte patterns, typed values, structure offsets, protocol version |
| `include/dai/testing/TestStructures.h` | Documented C++ structures (`Vec3`, `PlayerRecord`, `WireHeader`, `Telemetry`), with layouts pinned by `static_assert`, plus builders and byte images |
| `include/dai/testing/TestHarness.h` | `TestContext`, `CHECK`/`REQUIRE`/`REQUIRE_OK`/`REQUIRE_ERROR`, `runTests`, `TargetSession`, `START_TARGET`, `TARGET_COMMAND` |
| `include/dai/testing/TestLayouts.h` | Module D layouts for the documented structures (needs `dai_interpretation`) |
| `tests/HarnessSelfTests.cpp` | Checks the target and the harness themselves, using raw `ReadProcessMemory` and no DAI module |
| `../integration/PipelineTests.cpp` | End-to-end A → B → C → D → E → F tests on a live target |

CMake target: `dai_test_support` (header-only interface library). TestTarget
links `winmm` for `timeBeginPeriod`.

## Target memory (`TestTarget.exe --serve`)

The OS chooses every block's address; the target reports them at startup.

| Block | Pages | Contents |
|---|---|---|
| `rw` | 16 | RW, `patternByte(1, offset)` |
| `ro` | 4 | RO, zeros |
| `noaccess` | 4 | `PAGE_NOACCESS` |
| `guard` | 4 | `PAGE_READWRITE \| PAGE_GUARD` |
| `reserved` | 16 | reserved, not committed |
| `dynamic` | 4 | RW, `patternByte(2, offset)`; protection changed by tests |
| `values` | 1 | One documented value of each type; the next page is unmapped |
| `structs` | 1 | `PlayerRecord[8]` at 0x000 (`makePlayer(0..7)`), big-endian `WireHeader` at 0x400 |
| `live` | 1 | `Telemetry` at 0, updated by `live` commands |
| `mixed` | 8 | RW / RO / reserved / NOACCESS segments, committed pages `patternByte(3, offset)` |

### Telemetry: detecting torn reads

The target rewrites `Telemetry` using a sequence lock:
1. Set `sequence` to an odd value.
2. Write `tick`, `value` and `checksum`.
3. Set `sequenceEnd` to `sequence + 1`.
4. Set `sequence` to `sequence + 1` (even again).

`structures::isConsistent(snapshot)` accepts only snapshots that satisfy all of:
- `sequence` is even, and `sequence == sequenceEnd`;
- `value == tick × 0.25`;
- `checksum` matches.

This lets scheduling and transport tests (Modules E and F) prove they never
deliver torn data. The self-tests confirm that torn snapshots really occur
under load, and that every one is detected.

## Protocol (version 2)

Startup output, ending with `READY`:
```
TestTarget pid=<pid> exit-after-ms=<N> exit-code=<C>
PROTOCOL 2
PAGESIZE 4096
REGION <name> 0x<base> <pages>            (one per block)
STRUCT <type> 0x<address> <count> <stride> (PlayerRecord, WireHeader, Telemetry)
READY
```

| Command | Reply | Effect |
|---|---|---|
| `ping` | `OK` | |
| `info` | `OK protocol=2 pid=<pid>` | |
| `protect <block> <first> <count> <hexprot>` | `OK old=0x<prot>` | `VirtualProtect` |
| `commit <block> <first> <count> <hexprot>` | `OK` | `VirtualAlloc(MEM_COMMIT)` |
| `decommit <block> <first> <count>` | `OK` | `VirtualFree(MEM_DECOMMIT)` |
| `release <block>` | `OK` | `VirtualFree(MEM_RELEASE)` |
| `write <block> <offset> <hexbytes>` | `OK` | `memcpy`, only into writable, non-guard pages |
| `query <block> <page>` | `OK state=0x.. protect=0x..` | Target's own `VirtualQuery` |
| `live step <n>` | `OK tick=<t>` | `n` deterministic updates (not while running) |
| `live start <ms>` | `OK` | Update every `ms` (1 to 10000) on a thread, with 1 ms timer resolution |
| `live stop` / `live status` | `OK tick=<t>` / `OK running=<0\|1> tick=<t>` | |
| `exit <code>` | `OK` | Clean exit |
| `kill <code>` | `OK` | `TerminateProcess(self)`: an abrupt end |
| `exit-after <ms> <code>` | `OK` | Exits later; the target keeps serving until then |

Failures reply `ERR <win32-code> <text>`. While `live` is running, `protect`,
`decommit` and `release` of the `live` block are refused with `ERR 170`
(busy). The target also exits on end of stdin and when the
`--exit-after-ms` safety cap expires.

## TargetSession

```cpp
std::string error;
auto session = TargetSession::launch(targetPath, LaunchOptions{/*exitAfterMs*/ 60000}, error);
session->pid(); session->protocol(); session->pageSize();
session->block("values").base;  session->structure("PlayerRecord").address;
Result<std::string> reply = session->send("live step 5");   // "tick=5"; ERR becomes an Error carrying the Win32 code
session->closeInput(); session->waitForExit(5000); session->exitCode();
session->transcriptText();      // every line sent and received, for failure reports
ScopedHandle handle = session->open(kInspectAccess);
```

- **Fast replies.** A reader thread receives output as it arrives, so
  round trips take about 0.05 ms. Polling with `Sleep` used to cost about
  16 ms per command, because of the default Windows timer resolution.
- **Version check.** `launch` rejects a target with a different `PROTOCOL`, or
  one that sends an incomplete startup listing.
- **Cleanup.** The destructor closes stdin, waits up to 5 s, then terminates
  the target and joins the reader thread.

## Timing tolerance (`DAI_TEST_TIMING_SCALE`)

Speed-dependent checks use `within(limit)` and `withinValue(limit)` for upper
bounds and `atLeast(n)` for minimum progress. All three are scaled by the
`DAI_TEST_TIMING_SCALE` environment variable (default 1, clamped to 1..20);
CI uses 3, and the runner prints the active scale. Correctness checks never
use these helpers.

## Running

```powershell
build\vs2022-x64\bin\Debug\HarnessSelfTests.exe   # 11 tests
build\vs2022-x64\bin\Debug\PipelineTests.exe      # 14 tests
```

| Self-test | Verifies |
|---|---|
| Manifest.MatchesLayout | Protocol, page size, every block (size, 64 KiB-aligned, distinct), structure addresses/counts/strides, `info` |
| Contents.MatchDocumentation | Patterns, typed values, `PlayerRecord[8]` and `WireHeader` byte-for-byte, initial telemetry, unmapped page after 1-page blocks |
| Commands.Succeed | Every memory command and its effect; transcript |
| Commands.ErrorReplies | 19 malformed commands, each refused with the expected Win32 code; target unchanged afterwards |
| Live.StepDeterministic | Exact tick, value and sequence after 5 / 1 / 1000 steps |
| Live.RunningAdvancesConsistently | Busy refusals; ≥100 updates in 300 ms; no tick regressions; torn snapshots detected; frozen after stop |
| Lifecycle.ExitPaths | `exit 7`, `kill` with a running worker, EOF, `exit-after`, safety cap; exact exit codes |
| Lifecycle.LaunchFailure | A bad path fails in under 2 s with a `CreateProcessW` error |
| Isolation.ConcurrentTargets | Three targets; changes in one never appear in another |
| Reliability.ManyCommands | 2000 round trips in under 5 s |
| Reliability.RepeatedLaunchNoLeaks | 10 launch/teardown cycles; handle count unchanged |

| Pipeline test | Verifies (A → B → C → D on a live target) |
|---|---|
| DiscoverConnectInspect | A finds the target by name and connects; B classifies the `structs` and `live` regions |
| PlayersEndToEnd | Raw bytes match the documented image (C), and all 8 records match `makePlayer` (D) |
| WireHeaderEndToEnd | Big-endian header read from the target and interpreted |
| StageAttribution | Read failure (PartialRead, explained by B); interpretation failure after the target corrupts a bool; misaligned address caught by D; recovery |
| ProtectionChangeAcrossModules | B and C both see a protection change made by the target; restored afterwards |
| LiveTelemetryDeterministic | `live step` → exact tick through C and D |
| LiveTelemetryUnderUpdates | 500 acquisitions while the target updates; raw and interpreted views agree; torn snapshots detected; ticks never go backwards |
| TerminationAcrossModules | `kill 3` → A reports Terminated with exit code 3; B and C report ProcessTerminated |
| RepeatedAcquisitionStable | 200 end-to-end acquisitions, all identical; no handle leak |
| Scheduled.TelemetryAcquisition | E schedules C+D every 5 ms against live telemetry |
| Scheduled.TargetExitDuringSchedule | Target killed while scheduled: ProcessTerminated per run, clean stop |
| Scheduled.SharedReaderWithExclusion | Two scheduled tasks share one reader safely through an ExclusionGroup |
| Transport.FullPipelineToConsumers | A → F: scheduled acquisition published to 4 consumer threads, nothing torn or lost at the end |
| Transport.ConsumersWhenTargetStops | Target killed: failures coalesced, channel closed, last good value kept and Stale |
