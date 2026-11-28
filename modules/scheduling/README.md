# Module E: Acquisition Scheduling (`dai_scheduling`)

Runs task functions on an interval, each task on its own worker thread. It
guarantees runs don't overlap, supports cooperative cancellation and
thread-safe status snapshots, and keeps timestamps for every run.

The module has no dependency on Modules A to D: a task is any
`Result<void>(const TaskContext&)` function. The pipeline tests use it to
schedule Module C reads and Module D interpretation against a live target.

## Dependencies

| Dependency | Kind | Notes |
|---|---|---|
| `dai_common` | header-only | `Result<T>`, `Error`; adds `InvalidState`, `Cancelled`, `TaskFailed` |
| `winmm.lib` | Windows SDK | `timeBeginPeriod` for `TaskConfig::highResolutionTimer` |
| `dai_test_support` | tests only | `TestHarness.h` |

## Public headers (`include/dai/scheduling/`)

| Header | Contents |
|---|---|
| `SchedulingTypes.h` | `Clock`, `WallClock`, `SchedulePolicy`, `TaskState`, `TaskConfig`, `TaskContext`, `RunRecord`, `TaskStatus` |
| `PeriodicTask.h` | `PeriodicTask`, `TaskFunction` |
| `Cancellation.h` | `CancellationSource`, `CancellationToken` |
| `ExclusionGroup.h` | `ExclusionGroup` (mutual exclusion across tasks) |
| `SchedulePlanner.h` | `planNextRun`: pure scheduling arithmetic |

## Example

```cpp
using namespace dai::scheduling;

dai::acquisition::MemoryReader reader{connection.nativeHandle()}; // used only by this task's thread
PeriodicTask task{[&](const TaskContext& run) -> dai::Result<void> {
    auto bytes = reader.readBytes(address, layout.size());          // Module C
    if (!bytes) return bytes.error();
    auto value = dai::interpretation::interpretStruct(layout, *bytes); // Module D
    if (!value) return value.error();
    publish(run.sequence, run.wallStartTime, *value);                // e.g. Module F
    return {};
}};

TaskConfig config;
config.name = "telemetry";
config.interval = std::chrono::milliseconds(5);
config.highResolutionTimer = true;   // needed for intervals below ~16 ms on Windows
task.configure(config);
task.start();
...
task.stop(std::chrono::milliseconds(1000));   // Timeout if the current run does not return
```

| Shared-interface role | `PeriodicTask` member |
|---|---|
| Initialization | `PeriodicTask{function}` |
| Configuration | `configure(TaskConfig)` (not while running), `setInterval()` (any time) |
| Execution | `start()`, `trigger()` |
| Status | `status()` → `TaskStatus` snapshot; `waitForRuns(n, timeout)` |
| Error reporting | return values; `TaskStatus::lastError`; `RunRecord::error` per run |
| Cleanup | `requestStop()`, `stop(timeout)`, destructor (stops and joins) |

## Behavior

**Policies** (computed by `planNextRun`, which is tested exactly):
- **`FixedRate`.** Runs are due at `start + initialDelay + k × interval`. A run
  that overruns later slots skips them, and they are counted in
  `skippedSlots`. There is never a burst of catch-up runs, and the grid
  doesn't drift.
- **`FixedDelay`.** Each run is due `interval` after the previous run finished.
- **`setInterval`** takes effect immediately, including during a long wait.
  `FixedRate` restarts its grid at the moment of the change.

**No overlap:**
- **Within one task.** A single worker thread executes every run, including
  runs started by `trigger()`.
- **Across tasks.** Tasks whose configs share an `ExclusionGroup` never run at
  the same time, for example two tasks using one `MemoryReader`, which is not
  thread-safe. The time spent waiting for the group is reported in
  `RunRecord::exclusionWait`.
- **Triggers coalesce.** Requests made while a run is pending, executing or
  due collapse into one run.

**Cancellation is cooperative:**
- `stop()` and `requestStop()` wake a waiting worker at once. A run in
  progress isn't interrupted: it sees `context.cancellation` set and should
  return. `sleepFor()` wakes early on cancellation, and `check()` returns
  `Cancelled`.
- A run returning `Cancelled` counts in `cancelled`, not `failures`.
- `stop(timeout)` returns `Timeout` if the run doesn't return in time. The
  task then stays `Stopping`; call `stop()` again or let the destructor join.

**Failures don't stop the schedule.** An error is recorded per run. An
exception is caught and becomes `TaskFailed`, with its message.

**Timestamps.** Each run records:
- the scheduled, start and finish times on `steady_clock`, which is monotonic;
- the start time on `system_clock`, for correlating with logs;
- its lateness (start minus scheduled time) and its exclusion wait.

`sequence` counts 1, 2, 3, … and keeps counting across restarts.

**Thread safety.** Every member may be called from any thread. `status()`
returns a consistent snapshot that the worker publishes after each change.
`status()` only copies a pointer to it and never takes the worker's lock, so
callers polling `status()` in a tight loop cannot slow the schedule. CI found
this on a 2-core runner: four threads spinning on `status()` cut a 1 ms
task's runs in 300 ms from about 200 to 3. With published snapshots, about 205
runs. `stop()` and `start()` called from inside the
task function return `InvalidState`; use `requestStop()` there.

## Failure backoff (`TaskConfig::failureBackoff`, off by default)

While a task keeps failing (for example, its target exited), the backoff
spaces the attempts out:
- **Delay.** After k failed runs in a row, the next run waits
  `min(interval × multiplier^k, max(maxDelay, interval))` from when the
  failed run finished, whatever the `SchedulePolicy`.
- **Recovery.** One successful run returns the task to its normal schedule.
  `FixedRate` resumes its original grid, and the slots passed over are
  counted in `skippedSlots`.
- **What counts as a failure.** Cancelled runs neither count nor reset.
  Manual `trigger()` runs still start at once.
- **Configuration.** `multiplier` must be at least 1, and `maxDelay` at least
  `interval` (otherwise InvalidArgument).
- **Status.** `TaskStatus::consecutiveFailures`, `currentBackoff` and
  `backoffDelays`.
- **Pure function.** The delay arithmetic is `backoffDelay()` in
  `SchedulePlanner.h`.

Measured:
- Waits after 5 failures (interval 5 ms, ×2, cap 40 ms): 10.9 / 20.0 / 41.0 /
  41.0 / 40.3 ms, then back to 5 ms.
- Against a dead target, attempts in 500 ms went from **250 without backoff
  to 13 with it**.

`AcquisitionSession` exposes the same option as `SessionConfig::failureBackoff`.
It combines with `maxConsecutiveFailures`: slow down first, then stop.

## Windows-specific behavior

- **Timer resolution.** The default Windows timer resolution is about
  15.6 ms, so a 5 ms interval would otherwise run roughly every 15.6 ms.
  `highResolutionTimer = true` calls `timeBeginPeriod(1)` while the worker
  runs. Measured: 20 ms intervals give a mean period of 20.05 ms with at most
  1.3 ms lateness; 5 ms intervals give a mean of 5.01 ms. The setting applies
  per process on Windows 11, but system-wide on older Windows 10 builds, and
  it costs some power.
- **The destructor joins the worker.** Never destroy a `PeriodicTask` from
  inside its own task function.

## Repeated failures

A task keeps running after its target exits, so every run fails the same way.
In the pipeline test that was 5 to 10 `ProcessTerminated` runs. That's
correct, but each failed run still costs a read attempt and a status update.
Today this is contained in two places:
- Module F coalesces identical consecutive failures, so consumers see one
  snapshot and aren't woken for repeats.
- The producer can stop on `ChannelStatus::consecutiveFailures`, as the
  pipeline test does after 10 failures.

`FailureBackoff` (above) slows a failing task down. In addition, since Module G, the full pipeline handles it:
`AcquisitionSession` stops a point and closes its channel after
`SessionConfig::maxConsecutiveFailures` failed runs in a row (default 10).
`PeriodicTask` itself never stops on its own; standalone users combine
`failureBackoff` with their own stop policy based on `consecutiveFailures`.

## Integration instructions

1. CMake: `add_subdirectory(modules/scheduling)` and
   `target_link_libraries(<target> PRIVATE dai::scheduling)`.
2. Without CMake: add the three `src/*.cpp` files and the
   `modules/scheduling/include` and `common/include` paths, and link
   `winmm.lib`.
3. Give each task its own `MemoryReader`, or share one reader through an
   `ExclusionGroup`.
4. Return Module C and D errors unchanged from the task.
   `TaskStatus::lastError` then still shows whether reading or interpreting
   failed.
