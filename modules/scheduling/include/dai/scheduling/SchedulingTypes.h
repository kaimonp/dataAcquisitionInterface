// SchedulingTypes.h - Data types for the Acquisition Scheduling module (Module E).
//
// Module E is independent of the acquisition modules: it schedules any task
// function. Scheduling uses std::chrono::steady_clock (monotonic, unaffected by
// wall-clock changes); every run also records a system_clock timestamp for
// correlating with logs.
#pragma once

#include "dai/common/Result.h"
#include "dai/scheduling/Cancellation.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace dai::scheduling {

using Clock = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;

enum class SchedulePolicy {
    // Runs are due at start + initialDelay + k * interval. A run that overruns
    // later slots skips them (counted in skippedSlots); there is never a burst
    // of catch-up runs and never an overlap.
    FixedRate,
    // Each run is due `interval` after the previous run finished.
    FixedDelay,
};

enum class TaskState {
    Idle,      // Configured, never started.
    Running,   // Worker thread active (waiting or executing).
    Stopping,  // Stop requested; the current run has not returned yet.
    Stopped,   // Worker finished after a stop request.
    Completed, // Worker finished because maxRuns was reached.
};

class ExclusionGroup;

// Slows a task down while it keeps failing (e.g. its target process exited).
// After k failed runs in a row, the next scheduled run is due
//   min(interval * multiplier^k, max(maxDelay, interval))
// after the failed run finished, whatever the SchedulePolicy. One successful
// run returns the task to its normal schedule. Cancelled runs are not
// failures. Manual trigger() runs still start at once.
struct FailureBackoff {
    bool enabled = false;
    double multiplier = 2.0;                                // >= 1.0
    std::chrono::nanoseconds maxDelay{std::chrono::seconds(10)}; // >= interval
};

struct TaskConfig {
    std::string name;
    std::chrono::nanoseconds interval{std::chrono::milliseconds(100)};
    SchedulePolicy policy = SchedulePolicy::FixedRate;
    std::chrono::nanoseconds initialDelay{0};
    // 0 = run until stopped.
    std::uint64_t maxRuns = 0;
    // Tasks sharing a group never execute at the same time (e.g. tasks sharing
    // one non-thread-safe reader). nullptr = no cross-task exclusion.
    std::shared_ptr<ExclusionGroup> exclusion;
    // Windows: raise this process's timer resolution to 1 ms (timeBeginPeriod)
    // while the task runs. The default resolution is ~15.6 ms, so intervals
    // below ~16 ms are otherwise rounded up. Costs some power; per-process on
    // Windows 11, system-wide on older Windows 10 builds.
    bool highResolutionTimer = false;
    // Off by default; see FailureBackoff.
    FailureBackoff failureBackoff;
};

// Passed to every run.
struct TaskContext {
    std::uint64_t sequence = 0;          // 1, 2, 3, ... across the task's lifetime (restarts continue).
    Clock::time_point scheduledTime;     // When this run was due (equals startTime for manual triggers).
    Clock::time_point startTime;         // When the function was called.
    WallClock::time_point wallStartTime; // startTime on the wall clock.
    bool manual = false;                 // Started by trigger() rather than the schedule.
    CancellationToken cancellation;
};

struct RunRecord {
    std::uint64_t sequence = 0;
    bool manual = false;
    Clock::time_point scheduledTime;
    Clock::time_point startTime;
    Clock::time_point finishTime;
    WallClock::time_point wallStartTime;
    std::chrono::nanoseconds exclusionWait{0}; // Time spent waiting for the exclusion group.
    std::optional<Error> error;                // Empty = success.

    std::chrono::nanoseconds duration() const { return finishTime - startTime; }
    std::chrono::nanoseconds lateness() const { return startTime - scheduledTime; }
};

// Consistent snapshot of a task (taken under the task's lock).
struct TaskStatus {
    std::string name;
    TaskState state = TaskState::Idle;
    SchedulePolicy policy = SchedulePolicy::FixedRate;
    std::chrono::nanoseconds interval{0};
    std::uint64_t runs = 0;          // Completed runs (success + failure + cancelled).
    std::uint64_t successes = 0;
    std::uint64_t failures = 0;      // Returned an error other than Cancelled, or threw.
    std::uint64_t cancelled = 0;     // Returned Cancelled.
    std::uint64_t manualRuns = 0;
    std::uint64_t skippedSlots = 0;  // FixedRate slots missed because a run overran or the task was backing off.
    std::uint64_t consecutiveFailures = 0;    // Failed runs in a row (cancelled runs neither count nor reset).
    std::uint64_t backoffDelays = 0;          // Times a backoff delay replaced the normal schedule.
    std::chrono::nanoseconds currentBackoff{0}; // Delay before the next run while backing off; 0 otherwise.
    std::chrono::nanoseconds totalDuration{0};
    std::chrono::nanoseconds maxDuration{0};
    std::chrono::nanoseconds maxLateness{0};
    std::chrono::nanoseconds totalExclusionWait{0};
    std::optional<RunRecord> lastRun;
    std::optional<Error> lastError;            // Most recent failed run or failed control call.
    std::optional<Clock::time_point> nextDue;  // While Running.
};

constexpr const char* toString(SchedulePolicy policy) noexcept {
    return policy == SchedulePolicy::FixedRate ? "FixedRate" : "FixedDelay";
}

constexpr const char* toString(TaskState state) noexcept {
    switch (state) {
    case TaskState::Idle: return "Idle";
    case TaskState::Running: return "Running";
    case TaskState::Stopping: return "Stopping";
    case TaskState::Stopped: return "Stopped";
    case TaskState::Completed: return "Completed";
    }
    return "Unknown";
}

} // namespace dai::scheduling
