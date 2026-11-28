// PeriodicTask.h - Runs one task function at an interval on its own worker thread.
//
// Lifecycle (shared module interface):
//   Initialization  PeriodicTask{function}
//   Configuration   configure(TaskConfig) (not while running), setInterval() (any time)
//   Execution       start(), trigger()
//   Status          status() snapshot, waitForRuns()
//   Error           return values, TaskStatus::lastError, RunRecord::error
//   Cleanup         requestStop(), stop(timeout), destructor (stops and joins)
//
// Guarantees:
//   - Runs of one task never overlap: a single worker thread executes them in
//     sequence; trigger() requests are executed by that same thread.
//   - Tasks sharing an ExclusionGroup never overlap each other.
//   - A failing or throwing run is recorded and the schedule continues.
//   - Stopping is cooperative: a run in progress is never interrupted; it sees
//     its CancellationToken set and should return (ideally ErrorCode::Cancelled).
//
// Thread safety: every public member may be called from any thread, except
// that stop() and start() must not be called from inside the task function
// (InvalidState; use requestStop() there). status() never competes with the
// worker for its lock: the worker publishes an immutable status snapshot after
// every change, and status() only copies a pointer to it, so callers polling
// status() in a tight loop cannot starve the schedule.
#pragma once

#include "dai/common/Result.h"
#include "dai/scheduling/Cancellation.h"
#include "dai/scheduling/SchedulingTypes.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace dai::scheduling {

using TaskFunction = std::function<Result<void>(const TaskContext&)>;

class PeriodicTask {
public:
    explicit PeriodicTask(TaskFunction function);
    ~PeriodicTask();

    PeriodicTask(const PeriodicTask&) = delete;
    PeriodicTask& operator=(const PeriodicTask&) = delete;

    // InvalidArgument: empty name, non-positive interval, negative initial delay,
    // missing function. InvalidState: worker running.
    Result<void> configure(const TaskConfig& config);

    // Takes effect for the next scheduling decision (an in-progress wait is
    // re-planned immediately). FixedRate re-anchors the grid at the change.
    Result<void> setInterval(std::chrono::nanoseconds interval);

    // Starts the worker. InvalidState: not configured, already running, or
    // called from the task's own thread. Restarting after Stopped/Completed
    // continues sequence numbers and keeps cumulative statistics.
    Result<void> start();

    // Requests one extra run as soon as possible. Requests made while a run is
    // pending or executing coalesce into one, and a request that is still
    // pending when a scheduled run becomes due is satisfied by that run.
    // InvalidState unless Running.
    Result<void> trigger();

    // Asks the worker to stop; returns immediately. Safe from inside the task.
    void requestStop() noexcept;

    // requestStop() and waits for the worker to finish. Timeout leaves the
    // task Stopping (the current run has not returned); call stop() again or
    // let the destructor join. Succeeds immediately when not running.
    Result<void> stop(std::chrono::milliseconds timeout = (std::chrono::milliseconds::max)());

    // Waits until at least `count` runs have completed in total.
    // Timeout on expiry; InvalidState if the worker ends first without reaching it.
    Result<void> waitForRuns(std::uint64_t count, std::chrono::milliseconds timeout) const;

    // Consistent snapshot as of the most recent change. Cheap and wait-free
    // with respect to the worker (see Thread safety above).
    TaskStatus status() const;

private:
    void workerLoop();
    void recordRun(RunRecord record);
    Error recordError(Error error); // Caller holds mutex_.
    void publishStatus();           // Caller holds mutex_: refreshes the snapshot returned by status().

    bool calledFromWorker() const; // Locks mutex_.

    TaskFunction function_;
    std::mutex control_;        // Serializes start/stop/destructor around worker_.
    std::thread worker_;
    std::thread::id workerId_;  // Guarded by mutex_.

    mutable std::mutex mutex_;
    mutable std::condition_variable wakeup_;   // Worker waits on this.
    mutable std::condition_variable progress_; // waitForRuns / stop wait on this.

    // Guarded by mutex_.
    std::optional<TaskConfig> config_;
    TaskState state_ = TaskState::Idle;
    bool stopRequested_ = false;
    bool triggerPending_ = false;
    std::chrono::nanoseconds interval_{0};
    Clock::time_point anchor_;
    std::uint64_t slot_ = 0;
    Clock::time_point nextDue_;
    std::uint64_t sequence_ = 0;
    TaskStatus statistics_;

    CancellationSource cancellation_;

    // Published status snapshot. Guarded by its own small mutex, held only to
    // copy or replace the pointer, never together with long work.
    mutable std::mutex statusMutex_;
    std::shared_ptr<const TaskStatus> publishedStatus_;
};

} // namespace dai::scheduling
