// SchedulingModuleTests.cpp - Tests for Module E (Acquisition Scheduling).
//
// Policy arithmetic is tested exactly through the pure planner. Threaded
// behaviour (intervals, overlap, cancellation, synchronization, timestamps) is
// tested on real worker threads with tolerances wide enough for a loaded
// machine; the guarantees themselves (no overlap, exact grid, ordering) are
// checked strictly. No target process is needed: scheduling is independent of
// acquisition (the pipeline tests combine them).
//
// Usage: SchedulingModuleTests.exe [--filter <substring>]

#include "dai/scheduling/Cancellation.h"
#include "dai/scheduling/ExclusionGroup.h"
#include "dai/scheduling/PeriodicTask.h"
#include "dai/scheduling/SchedulePlanner.h"
#include "dai/scheduling/SchedulingTypes.h"
#include "dai/testing/TestHarness.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace dai;
using namespace dai::scheduling;
using namespace dai::testing;
using namespace std::chrono_literals;
using std::chrono::milliseconds;
using std::chrono::nanoseconds;

namespace {

// ---------------------------------------------------------------- helpers

double toMs(nanoseconds value) {
    return static_cast<double>(value.count()) / 1e6;
}

std::string ms(nanoseconds value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f ms", toMs(value));
    return text;
}

TaskConfig config(const char* name, milliseconds interval, SchedulePolicy policy = SchedulePolicy::FixedRate) {
    TaskConfig result;
    result.name = name;
    result.interval = interval;
    result.policy = policy;
    result.highResolutionTimer = true;
    return result;
}

// Records every run's context and detects concurrent execution.
class Recorder {
public:
    explicit Recorder(std::atomic<int>* sharedActive = nullptr) : active_(sharedActive ? sharedActive : &ownActive_) {}

    TaskFunction function(nanoseconds work = 0ns) {
        return [this, work](const TaskContext& context) -> Result<void> {
            const int now = ++*active_;
            int seen = maxActive_.load();
            while (now > seen && !maxActive_.compare_exchange_weak(seen, now)) {
            }
            if (work.count() > 0) {
                std::this_thread::sleep_for(work);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                contexts_.push_back(context);
                finishes_.push_back(Clock::now());
            }
            --*active_;
            return {};
        };
    }

    std::vector<TaskContext> contexts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return contexts_;
    }
    std::vector<Clock::time_point> finishes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return finishes_;
    }
    int maxActive() const { return maxActive_.load(); }

private:
    std::atomic<int> ownActive_{0};
    std::atomic<int>* active_;
    std::atomic<int> maxActive_{0};
    mutable std::mutex mutex_;
    std::vector<TaskContext> contexts_;
    std::vector<Clock::time_point> finishes_;
};

// ---------------------------------------------------------------- planner (exact)

void testPlannerFixedRate(TestContext& ctx, const TestEnvironment&) {
    const Clock::time_point anchor{};
    const nanoseconds interval = 10ms;

    auto onTime = planNextRun(SchedulePolicy::FixedRate, interval, anchor, 0, anchor + 3ms);
    CHECK(ctx, onTime.nextDue == anchor + 10ms && onTime.slot == 1 && onTime.skippedSlots == 0);

    auto exactlyOnSlot = planNextRun(SchedulePolicy::FixedRate, interval, anchor, 0, anchor + 10ms);
    CHECK(ctx, exactlyOnSlot.nextDue == anchor + 10ms && exactlyOnSlot.skippedSlots == 0);

    // Slot 0 ran until 35 ms: slots 1, 2, 3 (10, 20, 30 ms) are skipped; next is slot 4.
    auto overrun = planNextRun(SchedulePolicy::FixedRate, interval, anchor, 0, anchor + 35ms);
    CHECK(ctx, overrun.nextDue == anchor + 40ms && overrun.slot == 4 && overrun.skippedSlots == 3);

    auto overrunToSlot = planNextRun(SchedulePolicy::FixedRate, interval, anchor, 0, anchor + 30ms);
    CHECK(ctx, overrunToSlot.nextDue == anchor + 30ms && overrunToSlot.slot == 3 && overrunToSlot.skippedSlots == 2);

    // Later slots keep the grid: slot 7 finishing early schedules slot 8.
    auto later = planNextRun(SchedulePolicy::FixedRate, interval, anchor, 7, anchor + 71ms);
    CHECK(ctx, later.nextDue == anchor + 80ms && later.slot == 8 && later.skippedSlots == 0);

    // A run that finished before its own slot (manual early) still advances one slot.
    auto early = planNextRun(SchedulePolicy::FixedRate, interval, anchor + 100ms, 0, anchor + 50ms);
    CHECK(ctx, early.nextDue == anchor + 110ms && early.slot == 1);

    // Non-integral intervals stay exact (no drift): slot 300 is due at 99.9999 ms.
    auto odd = planNextRun(SchedulePolicy::FixedRate, nanoseconds{333'333}, anchor, 299, anchor + 99ms);
    CHECK(ctx, odd.nextDue == anchor + nanoseconds{333'333} * 300 && odd.skippedSlots == 0);
    // Finishing at 100 ms is 100 ns after slot 300, so that slot is skipped.
    auto justMissed = planNextRun(SchedulePolicy::FixedRate, nanoseconds{333'333}, anchor, 299, anchor + 100ms);
    CHECK(ctx, justMissed.slot == 301 && justMissed.skippedSlots == 1);
}

void testPlannerFixedDelay(TestContext& ctx, const TestEnvironment&) {
    const Clock::time_point anchor{};
    auto next = planNextRun(SchedulePolicy::FixedDelay, 10ms, anchor, 4, anchor + 123ms);
    CHECK(ctx, next.nextDue == anchor + 133ms && next.slot == 5 && next.skippedSlots == 0);
    auto longRun = planNextRun(SchedulePolicy::FixedDelay, 10ms, anchor, 0, anchor + 10s);
    CHECK(ctx, longRun.nextDue == anchor + 10s + 10ms && longRun.skippedSlots == 0);
}

// ---------------------------------------------------------------- configuration and state errors

void testConfigurationAndStateErrors(TestContext& ctx, const TestEnvironment&) {
    PeriodicTask noFunction{TaskFunction{}};
    auto missing = noFunction.configure(config("t", 10ms));
    REQUIRE_ERROR(ctx, missing, ErrorCode::InvalidArgument);

    Recorder recorder;
    PeriodicTask task{recorder.function()};
    auto notConfigured = task.start();
    REQUIRE_ERROR(ctx, notConfigured, ErrorCode::InvalidState);
    auto notRunning = task.trigger();
    REQUIRE_ERROR(ctx, notRunning, ErrorCode::InvalidState);

    TaskConfig bad = config("t", 10ms);
    bad.interval = 0ns;
    auto zero = task.configure(bad);
    REQUIRE_ERROR(ctx, zero, ErrorCode::InvalidArgument);
    bad.interval = -5ms;
    auto negative = task.configure(bad);
    REQUIRE_ERROR(ctx, negative, ErrorCode::InvalidArgument);
    bad = config("", 10ms);
    auto unnamed = task.configure(bad);
    REQUIRE_ERROR(ctx, unnamed, ErrorCode::InvalidArgument);
    bad = config("t", 10ms);
    bad.initialDelay = -1ms;
    auto delay = task.configure(bad);
    REQUIRE_ERROR(ctx, delay, ErrorCode::InvalidArgument);
    bad = config("t", 10ms);
    bad.policy = static_cast<SchedulePolicy>(9);
    auto policy = task.configure(bad);
    REQUIRE_ERROR(ctx, policy, ErrorCode::InvalidArgument);

    TaskConfig good = config("t", 10ms);
    good.initialDelay = 10s; // Never actually runs during this test.
    REQUIRE_OK(ctx, task.configure(good));
    CHECK(ctx, task.status().state == TaskState::Idle);
    REQUIRE_OK(ctx, task.start());
    CHECK(ctx, task.status().state == TaskState::Running);
    auto twice = task.start();
    REQUIRE_ERROR(ctx, twice, ErrorCode::InvalidState);
    auto reconfigure = task.configure(good);
    REQUIRE_ERROR(ctx, reconfigure, ErrorCode::InvalidState);
    auto badInterval = task.setInterval(0ns);
    REQUIRE_ERROR(ctx, badInterval, ErrorCode::InvalidArgument);
    REQUIRE(ctx, task.status().lastError.has_value());
    CHECK(ctx, task.status().lastError->code == ErrorCode::InvalidArgument);

    const auto stopStarted = Clock::now();
    REQUIRE_OK(ctx, task.stop(1000ms));
    CHECK(ctx, Clock::now() - stopStarted < within(500ms)); // A waiting worker wakes immediately.
    CHECK(ctx, task.status().state == TaskState::Stopped);
    CHECK(ctx, task.status().runs == 0u);
    REQUIRE_OK(ctx, task.stop()); // Idempotent.
}

// ---------------------------------------------------------------- intervals and timestamps

void testFixedRateIntervalAccuracy(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    TaskConfig settings = config("rate", 20ms);
    settings.maxRuns = 15;
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(15, 5000ms));
    REQUIRE_OK(ctx, task.stop(1000ms));

    const TaskStatus status = task.status();
    CHECK(ctx, status.state == TaskState::Completed);
    CHECK(ctx, status.runs == 15u && status.successes == 15u && status.skippedSlots == 0u);

    const std::vector<TaskContext> runs = recorder.contexts();
    REQUIRE(ctx, runs.size() == 15u);
    nanoseconds worstLateness{0};
    for (std::size_t i = 0; i < runs.size(); ++i) {
        CHECK(ctx, runs[i].sequence == i + 1);
        // Scheduled times are exactly on the grid: anchor + i * 20 ms.
        CHECK(ctx, runs[i].scheduledTime - runs[0].scheduledTime == 20ms * static_cast<int>(i));
        CHECK(ctx, runs[i].startTime >= runs[i].scheduledTime);
        worstLateness = std::max(worstLateness, std::chrono::duration_cast<nanoseconds>(runs[i].startTime - runs[i].scheduledTime));
    }
    const auto span = runs.back().startTime - runs.front().startTime;
    const double meanPeriod = toMs(span) / 14.0;
    ctx.note("mean period " + std::to_string(meanPeriod) + " ms, worst lateness " + ms(worstLateness) +
             ", max lateness reported " + ms(status.maxLateness));
    CHECK(ctx, meanPeriod > 20.0 - withinValue(2.0) && meanPeriod < 20.0 + withinValue(2.0));
    CHECK(ctx, worstLateness < within(15ms));
    CHECK(ctx, status.maxLateness >= worstLateness);
}

void testTimestampsAndSequence(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function(1ms)};
    TaskConfig settings = config("timestamps", 3ms);
    settings.maxRuns = 30;
    REQUIRE_OK(ctx, task.configure(settings));
    const auto wallBefore = WallClock::now();
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(30, 5000ms));
    const auto wallAfter = WallClock::now();

    const std::vector<TaskContext> runs = recorder.contexts();
    const std::vector<Clock::time_point> finishes = recorder.finishes();
    REQUIRE(ctx, runs.size() == 30u);
    bool ordered = true;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        ordered = ordered && runs[i].sequence == i + 1 && runs[i].scheduledTime <= runs[i].startTime &&
                  runs[i].startTime <= finishes[i] && runs[i].wallStartTime >= wallBefore &&
                  runs[i].wallStartTime <= wallAfter;
        if (i > 0) {
            ordered = ordered && finishes[i - 1] <= runs[i].startTime && runs[i - 1].wallStartTime <= runs[i].wallStartTime;
        }
    }
    CHECK(ctx, ordered);

    const TaskStatus status = task.status();
    REQUIRE(ctx, status.lastRun.has_value());
    CHECK(ctx, status.lastRun->sequence == 30u);
    CHECK(ctx, status.lastRun->startTime == runs.back().startTime);
    CHECK(ctx, status.lastRun->duration() >= 1ms);
    CHECK(ctx, status.totalDuration >= 30ms);
    CHECK(ctx, status.maxDuration >= status.lastRun->duration());
}

void testFixedDelaySpacing(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function(15ms)};
    TaskConfig settings = config("delay", 10ms, SchedulePolicy::FixedDelay);
    settings.maxRuns = 8;
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(8, 5000ms));

    const std::vector<TaskContext> runs = recorder.contexts();
    const std::vector<Clock::time_point> finishes = recorder.finishes();
    nanoseconds minimumGap = nanoseconds::max();
    for (std::size_t i = 1; i < runs.size(); ++i) {
        // Each run is due 10 ms after the previous one finished.
        minimumGap = std::min(minimumGap, std::chrono::duration_cast<nanoseconds>(runs[i].startTime - finishes[i - 1]));
        CHECK(ctx, runs[i].scheduledTime >= finishes[i - 1] + 10ms - 1ms); // finish recorded just before the scheduler's
    }
    ctx.note("minimum gap between a finish and the next start: " + ms(minimumGap));
    CHECK(ctx, minimumGap >= 9ms);
    CHECK(ctx, task.status().skippedSlots == 0u);
}

void testSetIntervalWhileRunning(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    REQUIRE_OK(ctx, task.configure(config("retime", 100ms)));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(1, 2000ms)); // Slot 0 runs immediately.

    const auto changedAt = Clock::now();
    REQUIRE_OK(ctx, task.setInterval(5ms)); // Without re-planning, the next run would wait ~100 ms.
    REQUIRE_OK(ctx, task.waitForRuns(11, 2000ms));
    const auto elapsed = Clock::now() - changedAt;
    REQUIRE_OK(ctx, task.stop(1000ms));

    const std::vector<TaskContext> runs = recorder.contexts();
    ctx.note("10 runs at the new interval took " + ms(elapsed));
    CHECK(ctx, elapsed < within(90ms));
    CHECK(ctx, task.status().interval == 5ms);
    for (std::size_t i = 2; i < 11; ++i) {
        CHECK(ctx, runs[i].scheduledTime - runs[i - 1].scheduledTime == 5ms); // New grid is exact.
    }
}

// ---------------------------------------------------------------- overlap prevention

void testNoOverlapWithinTask(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function(23ms)}; // Every run overruns the 5 ms interval.
    REQUIRE_OK(ctx, task.configure(config("overrun", 5ms)));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.trigger()); // Manual requests must not overlap either.
    REQUIRE_OK(ctx, task.waitForRuns(8, 5000ms));
    REQUIRE_OK(ctx, task.trigger());
    REQUIRE_OK(ctx, task.stop(2000ms));

    const TaskStatus status = task.status();
    const std::vector<TaskContext> runs = recorder.contexts();
    const std::vector<Clock::time_point> finishes = recorder.finishes();
    CHECK(ctx, recorder.maxActive() == 1);
    for (std::size_t i = 1; i < runs.size(); ++i) {
        CHECK(ctx, runs[i].startTime >= finishes[i - 1]);
        if (!runs[i].manual && !runs[i - 1].manual) {
            // Scheduled runs stay on the 5 ms grid even when slots are skipped.
            const auto offset = runs[i].scheduledTime - runs[0].scheduledTime;
            CHECK(ctx, offset.count() % std::chrono::duration_cast<Clock::duration>(5ms).count() == 0);
        }
    }
    ctx.note(std::to_string(status.runs) + " runs, " + std::to_string(status.skippedSlots) + " skipped slots, " +
             std::to_string(status.manualRuns) + " manual");
    CHECK(ctx, status.skippedSlots >= 4u * (status.runs - status.manualRuns - 1));
}

void testExclusionGroup(TestContext& ctx, const TestEnvironment&) {
    // Control: two independent tasks really do run in parallel on their own threads.
    {
        std::atomic<int> shared{0};
        Recorder a{&shared};
        Recorder b{&shared};
        PeriodicTask taskA{a.function(3ms)};
        PeriodicTask taskB{b.function(3ms)};
        REQUIRE_OK(ctx, taskA.configure(config("a", 2ms)));
        REQUIRE_OK(ctx, taskB.configure(config("b", 2ms)));
        REQUIRE_OK(ctx, taskA.start());
        REQUIRE_OK(ctx, taskB.start());
        const auto deadline = Clock::now() + 2s;
        while (std::max(a.maxActive(), b.maxActive()) < 2 && Clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        REQUIRE_OK(ctx, taskA.stop(1000ms));
        REQUIRE_OK(ctx, taskB.stop(1000ms));
        CHECK(ctx, std::max(a.maxActive(), b.maxActive()) == 2);
    }

    // With a shared group, the same tasks never overlap.
    std::atomic<int> shared{0};
    Recorder a{&shared};
    Recorder b{&shared};
    auto group = std::make_shared<ExclusionGroup>("reader");
    TaskConfig configA = config("a", 2ms);
    TaskConfig configB = config("b", 2ms);
    configA.exclusion = group;
    configB.exclusion = group;
    PeriodicTask taskA{a.function(3ms)};
    PeriodicTask taskB{b.function(3ms)};
    REQUIRE_OK(ctx, taskA.configure(configA));
    REQUIRE_OK(ctx, taskB.configure(configB));
    REQUIRE_OK(ctx, taskA.start());
    REQUIRE_OK(ctx, taskB.start());
    REQUIRE_OK(ctx, taskA.waitForRuns(30, 5000ms));
    REQUIRE_OK(ctx, taskB.waitForRuns(30, 5000ms));
    REQUIRE_OK(ctx, taskA.stop(1000ms));
    REQUIRE_OK(ctx, taskB.stop(1000ms));

    CHECK(ctx, a.maxActive() == 1 && b.maxActive() == 1);
    const nanoseconds waited = taskA.status().totalExclusionWait + taskB.status().totalExclusionWait;
    ctx.note("total exclusion wait " + ms(waited));
    CHECK(ctx, waited > 0ns);
    REQUIRE(ctx, taskA.status().lastRun.has_value());
    CHECK(ctx, taskA.status().lastRun->exclusionWait >= 0ns);
}

// ---------------------------------------------------------------- cancellation

void testCooperativeCancellation(TestContext& ctx, const TestEnvironment&) {
    std::atomic<bool> entered{false};
    PeriodicTask task{[&](const TaskContext& context) -> Result<void> {
        entered = true;
        while (context.cancellation.sleepFor(5ms)) {
        }
        return context.cancellation.check(); // Cancelled
    }};
    REQUIRE_OK(ctx, task.configure(config("cooperative", 10ms)));
    REQUIRE_OK(ctx, task.start());
    const auto deadline = Clock::now() + 2s;
    while (!entered && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(ctx, entered.load());

    const auto stopStarted = Clock::now();
    REQUIRE_OK(ctx, task.stop(2000ms));
    const auto stopTook = Clock::now() - stopStarted;
    const TaskStatus status = task.status();
    ctx.note("stop during a run took " + ms(stopTook));
    CHECK(ctx, stopTook < within(200ms));
    CHECK(ctx, status.state == TaskState::Stopped);
    CHECK(ctx, status.cancelled == 1u);
    CHECK(ctx, status.failures == 0u);
    CHECK(ctx, !status.lastError.has_value()); // Cancellation is not a failure.

    // Tokens on their own.
    CancellationSource source;
    CancellationToken token = source.token();
    CHECK(ctx, !token.isCancellationRequested());
    CHECK(ctx, token.check().hasValue());
    source.requestCancellation();
    CHECK(ctx, token.isCancellationRequested());
    CHECK(ctx, !token.sleepFor(1s)); // Returns immediately.
    auto checked = token.check();
    REQUIRE_ERROR(ctx, checked, ErrorCode::Cancelled);
    CHECK(ctx, !CancellationToken{}.isCancellationRequested());
}

void testStopTimeoutWithUncooperativeTask(TestContext& ctx, const TestEnvironment&) {
    std::atomic<bool> entered{false};
    PeriodicTask task{[&](const TaskContext&) -> Result<void> {
        entered = true;
        std::this_thread::sleep_for(300ms); // Ignores its token.
        return {};
    }};
    REQUIRE_OK(ctx, task.configure(config("stubborn", 10ms)));
    REQUIRE_OK(ctx, task.start());
    const auto deadline = Clock::now() + 2s;
    while (!entered && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    auto timedOut = task.stop(50ms);
    REQUIRE_ERROR(ctx, timedOut, ErrorCode::Timeout);
    ctx.note("expected failure: " + timedOut.error().describe());
    CHECK(ctx, task.status().state == TaskState::Stopping);
    auto restart = task.start();
    REQUIRE_ERROR(ctx, restart, ErrorCode::InvalidState);

    REQUIRE_OK(ctx, task.stop()); // Waits for the run to return.
    CHECK(ctx, task.status().state == TaskState::Stopped);
    CHECK(ctx, task.status().runs == 1u);
}

void testControlFromInsideTask(TestContext& ctx, const TestEnvironment&) {
    std::atomic<int> stopCode{-1};
    std::atomic<int> startCode{-1};
    PeriodicTask* self = nullptr;
    PeriodicTask task{[&](const TaskContext&) -> Result<void> {
        auto stopped = self->stop(100ms);
        stopCode = stopped ? 0 : static_cast<int>(stopped.error().code);
        auto started = self->start();
        startCode = started ? 0 : static_cast<int>(started.error().code);
        self->requestStop(); // The supported way to stop from inside.
        return {};
    }};
    self = &task;
    REQUIRE_OK(ctx, task.configure(config("self", 10ms)));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(1, 2000ms));
    REQUIRE_OK(ctx, task.stop(1000ms));
    CHECK(ctx, stopCode == static_cast<int>(ErrorCode::InvalidState));
    CHECK(ctx, startCode == static_cast<int>(ErrorCode::InvalidState));
    CHECK(ctx, task.status().runs == 1u);
    CHECK(ctx, task.status().state == TaskState::Stopped);
}

// ---------------------------------------------------------------- failures, triggers, completion, restart

void testFailuresAreRecordedAndScheduleContinues(TestContext& ctx, const TestEnvironment&) {
    PeriodicTask task{[](const TaskContext& context) -> Result<void> {
        if (context.sequence == 5) {
            throw std::runtime_error("sensor offline");
        }
        if (context.sequence % 3 == 0) {
            return makeError(ErrorCode::MemoryInaccessible, "simulated read failure");
        }
        return {};
    }};
    TaskConfig settings = config("flaky", 2ms);
    settings.maxRuns = 12;
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(12, 5000ms));

    const TaskStatus status = task.status();
    CHECK(ctx, status.state == TaskState::Completed);
    CHECK(ctx, status.runs == 12u);
    CHECK(ctx, status.failures == 5u);   // Runs 3, 5 (throw), 6, 9, 12.
    CHECK(ctx, status.successes == 7u);
    REQUIRE(ctx, status.lastError.has_value());
    CHECK(ctx, status.lastError->code == ErrorCode::MemoryInaccessible); // Run 12.
    REQUIRE(ctx, status.lastRun.has_value());
    CHECK(ctx, status.lastRun->error.has_value());

    // The exception itself was captured with its message.
    PeriodicTask thrower{[](const TaskContext&) -> Result<void> { throw std::runtime_error("sensor offline"); }};
    TaskConfig once = config("thrower", 1ms);
    once.maxRuns = 1;
    REQUIRE_OK(ctx, thrower.configure(once));
    REQUIRE_OK(ctx, thrower.start());
    REQUIRE_OK(ctx, thrower.waitForRuns(1, 2000ms));
    REQUIRE(ctx, thrower.status().lastError.has_value());
    CHECK(ctx, thrower.status().lastError->code == ErrorCode::TaskFailed);
    CHECK(ctx, thrower.status().lastError->context.find("sensor offline") != std::string::npos);
}

void testManualTriggers(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function(20ms)};
    TaskConfig settings = config("manual", 10s);
    settings.initialDelay = 10s; // Only triggers run.
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());

    REQUIRE_OK(ctx, task.trigger());
    REQUIRE_OK(ctx, task.waitForRuns(1, 2000ms));
    // Five requests while nothing is pending and one run is executing coalesce.
    REQUIRE_OK(ctx, task.trigger());
    std::this_thread::sleep_for(5ms);
    for (int i = 0; i < 4; ++i) {
        REQUIRE_OK(ctx, task.trigger());
    }
    REQUIRE_OK(ctx, task.waitForRuns(3, 2000ms));
    std::this_thread::sleep_for(60ms);
    REQUIRE_OK(ctx, task.stop(1000ms));

    const TaskStatus status = task.status();
    ctx.note(std::to_string(status.runs) + " runs from 6 trigger requests");
    CHECK(ctx, status.runs == 3u);
    CHECK(ctx, status.manualRuns == status.runs);
    CHECK(ctx, recorder.maxActive() == 1);
    for (const TaskContext& context : recorder.contexts()) {
        CHECK(ctx, context.manual && context.scheduledTime == context.startTime);
    }
    auto stoppedTrigger = task.trigger();
    REQUIRE_ERROR(ctx, stoppedTrigger, ErrorCode::InvalidState);
}

void testCompletionAndWaiting(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    TaskConfig settings = config("bounded", 2ms);
    settings.maxRuns = 3;
    REQUIRE_OK(ctx, task.configure(settings));

    auto beforeStart = task.waitForRuns(1, 10ms);
    REQUIRE_ERROR(ctx, beforeStart, ErrorCode::InvalidState);

    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(3, 2000ms));
    auto beyond = task.waitForRuns(5, 200ms);
    REQUIRE_ERROR(ctx, beyond, ErrorCode::InvalidState); // Completed at 3; 5 can never happen.
    CHECK(ctx, task.status().state == TaskState::Completed);
    CHECK(ctx, task.status().runs == 3u);

    Recorder slow;
    PeriodicTask waiting{slow.function()};
    REQUIRE_OK(ctx, waiting.configure(config("slow", 1s)));
    REQUIRE_OK(ctx, waiting.start());
    auto timeout = waiting.waitForRuns(2, 50ms);
    REQUIRE_ERROR(ctx, timeout, ErrorCode::Timeout);
}

void testRestartContinuesSequence(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    REQUIRE_OK(ctx, task.configure(config("restart", 2ms)));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(5, 2000ms));
    REQUIRE_OK(ctx, task.stop(1000ms));
    const std::uint64_t firstRuns = task.status().runs;

    REQUIRE_OK(ctx, task.setInterval(3ms)); // Allowed while stopped.
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(firstRuns + 5, 2000ms));
    REQUIRE_OK(ctx, task.stop(1000ms));

    const std::vector<TaskContext> runs = recorder.contexts();
    bool contiguous = true;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        contiguous = contiguous && runs[i].sequence == i + 1;
    }
    CHECK(ctx, contiguous);
    CHECK(ctx, task.status().runs == runs.size());
    CHECK(ctx, task.status().interval == 3ms);
}

void testStatusSnapshotsUnderLoad(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    REQUIRE_OK(ctx, task.configure(config("observed", 1ms)));
    REQUIRE_OK(ctx, task.start());

    // Readers spin without pausing. Leave the worker a core of its own: more
    // spinning threads than cores would starve ANY timed thread at the OS
    // scheduler, which is not what this test is about. (Contention for the
    // task's lock is what it is about: status() no longer takes it.)
    // Cores this process may actually use (affinity), not the machine total.
    DWORD_PTR processMask = 0, systemMask = 0;
    unsigned usable = 0;
    if (::GetProcessAffinityMask(::GetCurrentProcess(), &processMask, &systemMask)) {
        for (DWORD_PTR bits = processMask; bits != 0; bits &= bits - 1) {
            ++usable;
        }
    }
    const unsigned cores = std::max(2u, usable != 0 ? usable : std::thread::hardware_concurrency());
    const int readerCount = static_cast<int>(std::min(4u, cores - 1));
    std::atomic<bool> stopReaders{false};
    std::atomic<int> inconsistencies{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < readerCount; ++r) {
        readers.emplace_back([&] {
            std::uint64_t lastRuns = 0;
            while (!stopReaders) {
                const TaskStatus status = task.status();
                const bool sane = status.runs >= lastRuns &&
                                  status.runs == status.successes + status.failures + status.cancelled &&
                                  (!status.lastRun || status.lastRun->sequence <= status.runs + 1);
                inconsistencies += sane ? 0 : 1;
                lastRuns = status.runs;
            }
        });
    }
    std::this_thread::sleep_for(300ms);
    stopReaders = true;
    for (std::thread& reader : readers) {
        reader.join();
    }
    REQUIRE_OK(ctx, task.stop(1000ms));
    ctx.note(std::to_string(task.status().runs) + " runs observed by " + std::to_string(readerCount) +
             " concurrent readers on " + std::to_string(cores) + " cores");
    CHECK(ctx, inconsistencies == 0);
    CHECK(ctx, task.status().runs >= atLeast(50));
}

void testDestructorStopsWorker(TestContext& ctx, const TestEnvironment&) {
    std::atomic<int> runs{0};
    {
        PeriodicTask task{[&](const TaskContext& context) -> Result<void> {
            ++runs;
            context.cancellation.sleepFor(50ms);
            return {};
        }};
        REQUIRE_OK(ctx, task.configure(config("scoped", 1ms)));
        REQUIRE_OK(ctx, task.start());
        std::this_thread::sleep_for(10ms);
    } // Destructor requests stop and joins.
    const int afterDestruction = runs.load();
    std::this_thread::sleep_for(30ms);
    CHECK(ctx, runs.load() == afterDestruction);
    CHECK(ctx, afterDestruction >= 1);
}

// ---------------------------------------------------------------- failure backoff

FailureBackoff backoff(double multiplier, milliseconds maxDelay) {
    FailureBackoff result;
    result.enabled = true;
    result.multiplier = multiplier;
    result.maxDelay = maxDelay;
    return result;
}

void testBackoffDelayArithmetic(TestContext& ctx, const TestEnvironment&) {
    const FailureBackoff doubling = backoff(2.0, 50ms);
    CHECK(ctx, backoffDelay(FailureBackoff{}, 10ms, 3) == 0ns);       // Disabled.
    CHECK(ctx, backoffDelay(doubling, 10ms, 0) == 0ns);               // No failures.
    CHECK(ctx, backoffDelay(doubling, 10ms, 1) == 20ms);
    CHECK(ctx, backoffDelay(doubling, 10ms, 2) == 40ms);
    CHECK(ctx, backoffDelay(doubling, 10ms, 3) == 50ms);              // Capped (80 ms > 50 ms).
    CHECK(ctx, backoffDelay(doubling, 10ms, 1'000'000) == 50ms);      // No overflow, still the cap.
    CHECK(ctx, backoffDelay(backoff(1.5, 1000ms), 10ms, 2) == 22'500us);
    CHECK(ctx, backoffDelay(backoff(1.0, 1000ms), 10ms, 7) == 10ms);  // Multiplier 1: constant delay.
    CHECK(ctx, backoffDelay(backoff(2.0, 1ms), 10ms, 4) == 10ms);     // Cap below the interval: the interval.
}

void testBackoffConfiguration(TestContext& ctx, const TestEnvironment&) {
    Recorder recorder;
    PeriodicTask task{recorder.function()};
    TaskConfig settings = config("backoff", 10ms);
    settings.failureBackoff = backoff(0.5, 100ms);
    auto shrinking = task.configure(settings);
    REQUIRE_ERROR(ctx, shrinking, ErrorCode::InvalidArgument);
    settings.failureBackoff = backoff(std::numeric_limits<double>::quiet_NaN(), 100ms);
    auto nan = task.configure(settings);
    REQUIRE_ERROR(ctx, nan, ErrorCode::InvalidArgument);
    settings.failureBackoff = backoff(2.0, 5ms);
    auto smallCap = task.configure(settings);
    REQUIRE_ERROR(ctx, smallCap, ErrorCode::InvalidArgument);
    settings.failureBackoff = backoff(0.5, 1ms);
    settings.failureBackoff.enabled = false; // Ignored while disabled.
    REQUIRE_OK(ctx, task.configure(settings));
}

void testBackoffSlowsDownAndRecovers(TestContext& ctx, const TestEnvironment&) {
    std::mutex mutex;
    std::vector<Clock::time_point> starts;
    std::vector<Clock::time_point> finishes;
    PeriodicTask task{[&](const TaskContext& context) -> Result<void> {
        const auto started = Clock::now();
        Result<void> outcome = context.sequence <= 5 ? Result<void>{makeError(ErrorCode::ProcessTerminated, "down")}
                                                     : Result<void>{};
        std::lock_guard<std::mutex> lock(mutex);
        starts.push_back(started);
        finishes.push_back(Clock::now());
        return outcome;
    }};
    TaskConfig settings = config("recovering", 5ms);
    settings.failureBackoff = backoff(2.0, 40ms);
    settings.maxRuns = 12;
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(5, 5000ms));
    const TaskStatus failing = task.status();
    CHECK(ctx, failing.consecutiveFailures >= 5u);
    CHECK(ctx, failing.currentBackoff == 40ms);
    REQUIRE_OK(ctx, task.waitForRuns(12, 5000ms));

    // Runs 1-5 fail: the waits after them are 10, 20, 40 (cap), 40, 40 ms.
    const milliseconds expected[] = {10ms, 20ms, 40ms, 40ms, 40ms};
    std::string gaps;
    for (std::size_t i = 0; i < 5; ++i) {
        const auto gap = starts[i + 1] - finishes[i];
        gaps += ms(std::chrono::duration_cast<nanoseconds>(gap)) + " ";
        CHECK(ctx, gap >= expected[i] - 1ms);
        CHECK(ctx, gap <= expected[i] + within(15ms));
    }
    ctx.note("waits after failures: " + gaps);
    // From run 6 on it succeeds: back to the 5 ms schedule.
    for (std::size_t i = 6; i < 11; ++i) {
        CHECK(ctx, starts[i + 1] - starts[i] < within(15ms));
    }
    const TaskStatus recovered = task.status();
    CHECK(ctx, recovered.consecutiveFailures == 0u);
    CHECK(ctx, recovered.currentBackoff == 0ns);
    CHECK(ctx, recovered.backoffDelays == 5u);
    CHECK(ctx, recovered.failures == 5u && recovered.successes == 7u);
}

void testBackoffBoundsWorkWhileFailing(TestContext& ctx, const TestEnvironment&) {
    const auto failingRuns = [&](bool withBackoff) -> std::uint64_t {
        PeriodicTask task{[](const TaskContext&) -> Result<void> {
            return makeError(ErrorCode::ProcessTerminated, "target gone");
        }};
        TaskConfig settings = config("dead-target", 2ms);
        if (withBackoff) {
            settings.failureBackoff = backoff(2.0, 50ms);
        }
        if (!task.configure(settings) || !task.start()) {
            return 0;
        }
        std::this_thread::sleep_for(500ms);
        (void)task.stop(1000ms);
        return task.status().runs;
    };
    const std::uint64_t without = failingRuns(false);
    const std::uint64_t with = failingRuns(true);
    // With backoff: waits of 4, 8, 16, 32, then 50 ms: about 13 attempts in 500 ms.
    ctx.note("attempts in 500 ms against a dead target: " + std::to_string(without) + " without backoff, " +
             std::to_string(with) + " with backoff");
    CHECK(ctx, without >= atLeast(100));
    CHECK(ctx, with >= 5u && with <= 20u);
}

void testCancelledRunsAreNotFailures(TestContext& ctx, const TestEnvironment&) {
    std::atomic<bool> entered{false};
    PeriodicTask task{[&](const TaskContext& context) -> Result<void> {
        entered = true;
        while (context.cancellation.sleepFor(2ms)) {
        }
        return context.cancellation.check();
    }};
    TaskConfig settings = config("cancel", 5ms);
    settings.failureBackoff = backoff(2.0, 100ms);
    REQUIRE_OK(ctx, task.configure(settings));
    REQUIRE_OK(ctx, task.start());
    const auto deadline = Clock::now() + 2s;
    while (!entered && Clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE_OK(ctx, task.stop(1000ms));
    const TaskStatus status = task.status();
    CHECK(ctx, status.cancelled == 1u);
    CHECK(ctx, status.consecutiveFailures == 0u);
    CHECK(ctx, status.backoffDelays == 0u);
}

const TestCase kTests[] = {
    {"Planner.FixedRate", testPlannerFixedRate},
    {"Planner.FixedDelay", testPlannerFixedDelay},
    {"Config.ValidationAndStates", testConfigurationAndStateErrors},
    {"Interval.FixedRateAccuracy", testFixedRateIntervalAccuracy},
    {"Interval.TimestampsAndSequence", testTimestampsAndSequence},
    {"Interval.FixedDelaySpacing", testFixedDelaySpacing},
    {"Interval.ChangeWhileRunning", testSetIntervalWhileRunning},
    {"Overlap.WithinTask", testNoOverlapWithinTask},
    {"Overlap.ExclusionGroup", testExclusionGroup},
    {"Cancel.Cooperative", testCooperativeCancellation},
    {"Cancel.StopTimeout", testStopTimeoutWithUncooperativeTask},
    {"Cancel.ControlFromInsideTask", testControlFromInsideTask},
    {"Errors.FailuresRecorded", testFailuresAreRecordedAndScheduleContinues},
    {"Trigger.ManualRunsCoalesce", testManualTriggers},
    {"Sync.CompletionAndWaiting", testCompletionAndWaiting},
    {"Sync.RestartContinuesSequence", testRestartContinuesSequence},
    {"Sync.StatusSnapshotsUnderLoad", testStatusSnapshotsUnderLoad},
    {"Cleanup.DestructorStopsWorker", testDestructorStopsWorker},
    {"Backoff.DelayArithmetic", testBackoffDelayArithmetic},
    {"Backoff.Configuration", testBackoffConfiguration},
    {"Backoff.SlowsDownAndRecovers", testBackoffSlowsDownAndRecovers},
    {"Backoff.BoundsWorkWhileFailing", testBackoffBoundsWorkWhileFailing},
    {"Backoff.CancelledRunsAreNotFailures", testCancelledRunsAreNotFailures},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module E (Acquisition Scheduling) tests", std::begin(kTests), std::end(kTests), argc, argv);
}
