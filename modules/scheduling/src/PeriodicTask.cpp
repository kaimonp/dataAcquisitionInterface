#include "dai/scheduling/PeriodicTask.h"

#include "dai/scheduling/ExclusionGroup.h"
#include "dai/scheduling/SchedulePlanner.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif

namespace dai::scheduling {

namespace {

// Scoped 1 ms timer resolution (Windows only; no-op elsewhere).
class TimerResolution {
public:
    explicit TimerResolution(bool enable) : enabled_(enable) {
#ifdef _WIN32
        if (enabled_) {
            enabled_ = ::timeBeginPeriod(1) == TIMERR_NOERROR;
        }
#endif
    }
    ~TimerResolution() {
#ifdef _WIN32
        if (enabled_) {
            ::timeEndPeriod(1);
        }
#endif
    }
    TimerResolution(const TimerResolution&) = delete;
    TimerResolution& operator=(const TimerResolution&) = delete;

private:
    bool enabled_;
};

bool isFinished(TaskState state) noexcept {
    return state == TaskState::Stopped || state == TaskState::Completed;
}

} // namespace

PeriodicTask::PeriodicTask(TaskFunction function)
    : function_(std::move(function)), publishedStatus_(std::make_shared<const TaskStatus>()) {}

PeriodicTask::~PeriodicTask() {
    requestStop();
    std::lock_guard<std::mutex> control(control_);
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool PeriodicTask::calledFromWorker() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return workerId_ != std::thread::id{} && std::this_thread::get_id() == workerId_;
}

Error PeriodicTask::recordError(Error error) {
    statistics_.lastError = error;
    publishStatus();
    return error;
}

void PeriodicTask::publishStatus() {
    auto snapshot = std::make_shared<TaskStatus>(statistics_);
    snapshot->state = state_;
    snapshot->interval = interval_;
    if (state_ == TaskState::Running) {
        snapshot->nextDue = nextDue_;
    }
    std::shared_ptr<const TaskStatus> published = std::move(snapshot);
    std::lock_guard<std::mutex> lock(statusMutex_);
    publishedStatus_.swap(published); // The previous snapshot is released outside the lock.
}

Result<void> PeriodicTask::configure(const TaskConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == TaskState::Running || state_ == TaskState::Stopping) {
        return recordError(makeError(ErrorCode::InvalidState, "configure: task '" + config.name + "' is running"));
    }
    if (!function_) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: no task function"));
    }
    if (config.name.empty()) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: task name is empty"));
    }
    if (config.interval.count() <= 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: interval must be positive"));
    }
    if (config.initialDelay.count() < 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: initial delay is negative"));
    }
    if (config.policy != SchedulePolicy::FixedRate && config.policy != SchedulePolicy::FixedDelay) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: unknown schedule policy"));
    }
    if (config.failureBackoff.enabled) {
        if (!(config.failureBackoff.multiplier >= 1.0) || !std::isfinite(config.failureBackoff.multiplier)) {
            return recordError(makeError(ErrorCode::InvalidArgument, "configure: backoff multiplier must be >= 1"));
        }
        if (config.failureBackoff.maxDelay < config.interval) {
            return recordError(makeError(ErrorCode::InvalidArgument,
                                         "configure: backoff maxDelay is smaller than the interval"));
        }
    }
    config_ = config;
    interval_ = config.interval;
    statistics_.name = config.name;
    statistics_.policy = config.policy;
    statistics_.interval = config.interval;
    publishStatus();
    return {};
}

Result<void> PeriodicTask::setInterval(std::chrono::nanoseconds interval) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (interval.count() <= 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "setInterval: interval must be positive"));
    }
    if (!config_) {
        return recordError(makeError(ErrorCode::InvalidState, "setInterval: task is not configured"));
    }
    interval_ = interval;
    statistics_.interval = interval;
    if (state_ == TaskState::Running) {
        const Clock::time_point now = Clock::now();
        const bool executing = statistics_.runs < sequence_; // A run has started but not been recorded.
        if (config_->policy == SchedulePolicy::FixedRate) {
            // Re-anchor the grid at the change. While executing, the current run
            // is slot 0 and the planner picks the next slot after it finishes.
            anchor_ = now;
            slot_ = executing ? 0 : 1;
            if (!executing) {
                nextDue_ = anchor_ + interval;
            }
        } else if (!executing) {
            const Clock::time_point lastFinish = statistics_.lastRun ? statistics_.lastRun->finishTime : now;
            nextDue_ = lastFinish + interval;
        }
        wakeup_.notify_all();
    }
    publishStatus();
    return {};
}

Result<void> PeriodicTask::start() {
    // Checked before taking control_: a thread inside stop() may hold it while waiting for this run.
    if (calledFromWorker()) {
        std::lock_guard<std::mutex> lock(mutex_);
        return recordError(makeError(ErrorCode::InvalidState, "start: called from the task's own thread"));
    }
    std::lock_guard<std::mutex> control(control_);
    std::unique_lock<std::mutex> lock(mutex_);
    if (!config_) {
        return recordError(makeError(ErrorCode::InvalidState, "start: task is not configured"));
    }
    if (state_ == TaskState::Running || state_ == TaskState::Stopping) {
        return recordError(makeError(ErrorCode::InvalidState, "start: task '" + config_->name + "' is already running"));
    }
    if (worker_.joinable()) {
        // The previous worker has finished (Stopped/Completed); reap it.
        lock.unlock();
        worker_.join();
        lock.lock();
        workerId_ = std::thread::id{};
    }

    stopRequested_ = false;
    triggerPending_ = false;
    cancellation_.reset();
    anchor_ = Clock::now() + config_->initialDelay;
    slot_ = 0;
    nextDue_ = anchor_;
    state_ = TaskState::Running;
    publishStatus();
    worker_ = std::thread([this] { workerLoop(); });
    workerId_ = worker_.get_id();
    return {};
}

Result<void> PeriodicTask::trigger() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != TaskState::Running) {
        return recordError(makeError(ErrorCode::InvalidState, std::string("trigger: task is ") + toString(state_)));
    }
    triggerPending_ = true;
    wakeup_.notify_all();
    return {};
}

void PeriodicTask::requestStop() noexcept {
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
        if (state_ == TaskState::Running) {
            state_ = TaskState::Stopping;
            publishStatus();
        }
        cancellation_.requestCancellation();
    } catch (...) {
        // Only std::system_error from mutex::lock is possible; nothing to report from noexcept.
    }
    wakeup_.notify_all();
}

Result<void> PeriodicTask::stop(std::chrono::milliseconds timeout) {
    if (calledFromWorker()) {
        std::lock_guard<std::mutex> lock(mutex_);
        return recordError(makeError(ErrorCode::InvalidState,
                                     "stop: called from the task's own thread (use requestStop)"));
    }
    std::lock_guard<std::mutex> control(control_);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (state_ == TaskState::Idle) {
            return {};
        }
    }
    requestStop();
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto finished = [this] { return isFinished(state_); };
        if (timeout == std::chrono::milliseconds::max()) {
            progress_.wait(lock, finished);
        } else if (!progress_.wait_for(lock, timeout, finished)) {
            return recordError(makeError(ErrorCode::Timeout, "stop: run " + std::to_string(sequence_) + " of '" +
                                                                 statistics_.name + "' did not return within " +
                                                                 std::to_string(timeout.count()) + " ms"));
        }
    }
    if (worker_.joinable()) {
        worker_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        workerId_ = std::thread::id{};
    }
    return {};
}

Result<void> PeriodicTask::waitForRuns(std::uint64_t count, std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto done = [&] { return statistics_.runs >= count || isFinished(state_) || state_ == TaskState::Idle; };
    if (!progress_.wait_for(lock, timeout, done)) {
        return makeError(ErrorCode::Timeout, "waitForRuns: " + std::to_string(statistics_.runs) + " of " +
                                                 std::to_string(count) + " runs after " +
                                                 std::to_string(timeout.count()) + " ms");
    }
    if (statistics_.runs < count) {
        return makeError(ErrorCode::InvalidState, std::string("waitForRuns: task is ") + toString(state_) + " after " +
                                                      std::to_string(statistics_.runs) + " runs");
    }
    return {};
}

TaskStatus PeriodicTask::status() const {
    std::shared_ptr<const TaskStatus> snapshot;
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        snapshot = publishedStatus_;
    }
    return *snapshot; // Copied outside every lock.
}

void PeriodicTask::recordRun(RunRecord record) {
    TaskStatus& s = statistics_;
    ++s.runs;
    s.manualRuns += record.manual ? 1 : 0;
    if (!record.error) {
        ++s.successes;
    } else if (record.error->code == ErrorCode::Cancelled) {
        ++s.cancelled;
    } else {
        ++s.failures;
        s.lastError = record.error;
    }
    const auto duration = record.duration();
    s.totalDuration += duration;
    s.maxDuration = std::max(s.maxDuration, duration);
    s.maxLateness = std::max(s.maxLateness, std::chrono::duration_cast<std::chrono::nanoseconds>(record.lateness()));
    s.totalExclusionWait += record.exclusionWait;
    s.lastRun = std::move(record);
}

void PeriodicTask::workerLoop() {
    std::unique_lock<std::mutex> lock(mutex_);
    // Fixed while running (configure() refuses changes).
    const TaskConfig config = *config_;
    const CancellationToken token = cancellation_.token();
    lock.unlock();
    const TimerResolution timer{config.highResolutionTimer};
    lock.lock();

    bool completed = false;
    for (;;) {
        while (!stopRequested_ && !triggerPending_ && Clock::now() < nextDue_) {
            wakeup_.wait_until(lock, nextDue_);
        }
        if (stopRequested_) {
            break;
        }
        const Clock::time_point now = Clock::now();
        const bool manual = triggerPending_ && now < nextDue_;
        triggerPending_ = false;
        RunRecord record;
        record.sequence = ++sequence_;
        record.manual = manual;
        record.scheduledTime = manual ? now : nextDue_;
        lock.unlock();

        // ---- execute outside the task lock
        std::unique_lock<std::mutex> groupLock;
        if (config.exclusion) {
            const Clock::time_point waitStart = Clock::now();
            groupLock = std::unique_lock<std::mutex>(config.exclusion->mutex());
            record.exclusionWait = Clock::now() - waitStart;
        }
        record.startTime = Clock::now();
        record.wallStartTime = WallClock::now();
        if (manual) {
            record.scheduledTime = record.startTime;
        }
        const TaskContext context{record.sequence, record.scheduledTime, record.startTime, record.wallStartTime,
                                  manual, token};
        try {
            auto result = function_(context);
            if (!result) {
                record.error = result.error();
            }
        } catch (const std::exception& exception) {
            record.error = makeError(ErrorCode::TaskFailed, "task '" + config.name + "' run " +
                                                                std::to_string(record.sequence) +
                                                                " threw: " + exception.what());
        } catch (...) {
            record.error = makeError(ErrorCode::TaskFailed, "task '" + config.name + "' run " +
                                                                std::to_string(record.sequence) +
                                                                " threw a non-standard exception");
        }
        record.finishTime = Clock::now();
        if (groupLock.owns_lock()) {
            groupLock.unlock();
        }
        const Clock::time_point finished = record.finishTime;
        const bool cancelled = record.error && record.error->code == ErrorCode::Cancelled;
        const bool failed = record.error && !cancelled;

        lock.lock();
        recordRun(std::move(record));
        if (failed) {
            ++statistics_.consecutiveFailures;
        } else if (!cancelled) {
            statistics_.consecutiveFailures = 0;
        }
        progress_.notify_all();

        if (config.maxRuns != 0 && statistics_.runs >= config.maxRuns) {
            completed = true;
            break;
        }
        const std::chrono::nanoseconds backoff =
            backoffDelay(config.failureBackoff, interval_, statistics_.consecutiveFailures);
        statistics_.currentBackoff = backoff;
        if (backoff.count() > 0) {
            // Backing off: the next run waits `backoff` after this one finished.
            // The FixedRate grid is kept; on recovery the planner resumes it and
            // counts the slots passed over as skipped.
            nextDue_ = finished + std::chrono::duration_cast<Clock::duration>(backoff);
            ++statistics_.backoffDelays;
        } else if (!manual) {
            const ScheduleDecision decision = planNextRun(config.policy, interval_, anchor_, slot_, finished);
            nextDue_ = decision.nextDue;
            slot_ = decision.slot;
            statistics_.skippedSlots += decision.skippedSlots;
        } else if (config.policy == SchedulePolicy::FixedDelay) {
            nextDue_ = finished + interval_;
        }
        // Manual FixedRate runs leave the grid untouched.
        publishStatus();
    }
    state_ = completed && !stopRequested_ ? TaskState::Completed : TaskState::Stopped;
    publishStatus();
    progress_.notify_all();
}

} // namespace dai::scheduling
