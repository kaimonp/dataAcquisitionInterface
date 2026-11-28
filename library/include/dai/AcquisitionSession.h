// AcquisitionSession.h - Module G facade: the complete pipeline in one object.
//
//   attach (A) -> addPoint: validate region (B) -> start: per point, a scheduled
//   task (E) reads (C), interprets (D), optionally validates, and publishes (F)
//   -> consumers read the point's SnapshotChannel.
//
// Each acquisition point gets its own MemoryReader, PeriodicTask (own worker
// thread) and SnapshotChannel, so points never share mutable state.
//
// Failure policy (repeated failures):
//   - Identical consecutive failures are coalesced by the channel: consumers
//     see one failure snapshot, not one per run.
//   - After SessionConfig::maxConsecutiveFailures failed runs in a row, the
//     point stops itself and closes its channel with the last error (e.g.
//     ProcessTerminated), so a dead target causes no further reads.
//
// Lifecycle (shared module interface):
//   Initialization  attach(pid) / attachByName(name)
//   Configuration   SessionConfig, addPoint(AcquisitionPoint) (before start)
//   Execution       start()
//   Status          status(), target(), channel(name)
//   Error           Result<T> return values; per-point task/channel status
//   Cleanup         stop(timeout), destructor (stops, closes channels)
//
// Thread safety: all members may be called from any thread. Consumers use the
// returned channels directly (see SnapshotChannel for its guarantees).
#pragma once

#include "dai/BuildConfig.h"
#include "dai/acquisition/AcquisitionTypes.h"
#include "dai/common/Result.h"
#include "dai/interpretation/StructLayout.h"
#include "dai/interpretation/Value.h"
#include "dai/process/ProcessConnection.h"
#include "dai/process/ProcessTypes.h"
#include "dai/scheduling/SchedulingTypes.h"
#include "dai/transport/SnapshotChannel.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace dai {

// One acquisition of a point: `count` interpreted structures.
using Sample = std::vector<interpretation::StructValue>;
using SampleChannel = transport::SnapshotChannel<Sample>;

struct AcquisitionPoint {
    std::string name;                                         // Channel name; unique per session.
    std::uint64_t address = 0;                                // Documented address in the target.
    std::shared_ptr<const interpretation::StructLayout> layout;
    std::size_t count = 1;                                    // Structures per sample.
    std::size_t stride = 0;                                   // 0 = layout size.
    std::chrono::nanoseconds interval{std::chrono::milliseconds(100)};
    scheduling::SchedulePolicy policy = scheduling::SchedulePolicy::FixedRate;
    std::chrono::nanoseconds staleAfter{0};                   // Channel freshness; 0 = never stale.
    std::size_t historyCapacity = 0;                          // Channel history for readSince().
    // Optional cross-field check of an interpreted sample (e.g. a sequence
    // lock). Runs on the point's worker thread. A failing check or an
    // interpretation error is retried within the same run up to
    // attemptsPerRun times; read errors are not retried.
    std::function<Result<void>(const Sample&)> validate;
    std::uint32_t attemptsPerRun = 1;
    // Publish only when the sample differs from the latest one. Unchanged
    // samples are recorded as confirmations: consumers are not woken, but
    // SampleChannel::dataAge()/freshness() still report the data as Fresh as
    // long as it keeps being acquired. Off by default.
    bool publishOnlyChanges = false;
};

struct SessionConfig {
    bool requireSameArchitecture = true;
    // Check with Module B that every point's range is committed and readable
    // when it is added (MemoryInaccessible otherwise).
    bool verifyRegions = true;
    // Failed runs in a row after which a point stops and closes its channel. 0 = never.
    std::uint32_t maxConsecutiveFailures = 10;
    // 1 ms timer resolution for the workers (see Module E).
    bool highResolutionTimer = true;
    // Slow a failing point down before (or instead of) stopping it; see
    // scheduling::FailureBackoff. Off by default.
    scheduling::FailureBackoff failureBackoff;
    acquisition::ReaderConfig reader{};
};

// The task, channel and read figures are separate snapshots taken one after
// the other. While a point is running they may differ by the one run in
// progress (e.g. a confirmation already counted by the channel but not yet as
// a task success). After stop() they agree exactly.
struct PointStatus {
    std::string name;
    scheduling::TaskStatus task;
    transport::ChannelStatus channel;
    acquisition::AcquisitionStatistics reads; // As of the point's last completed run.
    bool stoppedByFailures = false;
};

struct SessionStatus {
    process::ConnectionStatus process;
    bool started = false;
    bool stopped = false;
    std::vector<PointStatus> points;
};

class AcquisitionSession {
public:
    // Connects with ProcessAccess::Inspect. Errors are Module A's
    // (ProcessNotFound, AccessDenied, ArchitectureMismatch, ...).
    static Result<std::unique_ptr<AcquisitionSession>> attach(process::ProcessId pid, SessionConfig config = {});

    // As attach(), for the single process with this executable name.
    // ProcessNotFound if none; InvalidArgument if several (attach by pid).
    static Result<std::unique_ptr<AcquisitionSession>> attachByName(std::wstring_view executableName,
                                                                    SessionConfig config = {});

    ~AcquisitionSession();
    AcquisitionSession(const AcquisitionSession&) = delete;
    AcquisitionSession& operator=(const AcquisitionSession&) = delete;

    // Validates and registers a point; returns its channel for consumers.
    // InvalidState after start(); InvalidArgument for an invalid point
    // (name, layout, count, stride, interval, attempts, misaligned address);
    // LimitExceeded if larger than ReaderConfig::maxReadSize; with
    // verifyRegions, Module B errors or MemoryInaccessible.
    Result<std::shared_ptr<const SampleChannel>> addPoint(AcquisitionPoint point);

    // Starts every point. InvalidState if already started/stopped or no points;
    // ProcessTerminated if the target has exited.
    Result<void> start();

    // Stops every point and closes every channel (reason Cancelled unless a
    // point already closed its channel). A stopped session cannot be restarted.
    Result<void> stop(std::chrono::milliseconds timeout = std::chrono::milliseconds(5000));

    Result<std::shared_ptr<const SampleChannel>> channel(std::string_view name) const;
    SessionStatus status() const;
    const process::ProcessMetadata& target() const noexcept { return metadata_; }

private:
    struct Point;

    AcquisitionSession(process::ProcessConnection connection, SessionConfig config);
    Result<void> runPoint(Point& point, const scheduling::TaskContext& context);

    const SessionConfig config_;
    mutable std::mutex mutex_;                     // Guards connection_, started_, stopped_, points_ list.
    mutable process::ProcessConnection connection_;
    process::ProcessMetadata metadata_;
    bool started_ = false;
    bool stopped_ = false;
    std::vector<std::unique_ptr<Point>> points_;
};

} // namespace dai
