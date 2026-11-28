#include "dai/AcquisitionSession.h"

#include "dai/acquisition/MemoryReader.h"
#include "dai/interpretation/Interpreter.h"
#include "dai/memory/RegionInspector.h"
#include "dai/process/ProcessEnumerator.h"
#include "dai/scheduling/PeriodicTask.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <limits>
#include <optional>

namespace dai {

namespace {

std::string hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
    return text;
}

} // namespace

struct AcquisitionSession::Point {
    AcquisitionPoint spec;
    std::size_t stride = 0;
    std::size_t extent = 0;
    std::shared_ptr<SampleChannel> channel;
    std::unique_ptr<acquisition::MemoryReader> reader;
    mutable std::mutex readStatsMutex;
    acquisition::AcquisitionStatistics readStats; // Copied from the reader after each run.
    std::atomic<bool> stoppedByFailures{false};
    // Declared last: destroyed (stopped and joined) before the reader and
    // channel its task function uses.
    std::unique_ptr<scheduling::PeriodicTask> task;
};

AcquisitionSession::AcquisitionSession(process::ProcessConnection connection, SessionConfig config)
    : config_(std::move(config)), connection_(std::move(connection)) {
    if (connection_.metadata()) {
        metadata_ = *connection_.metadata();
    }
}

AcquisitionSession::~AcquisitionSession() {
    (void)stop();
}

Result<std::unique_ptr<AcquisitionSession>> AcquisitionSession::attach(process::ProcessId pid, SessionConfig config) {
    process::ProcessConnection connection{
        process::ProcessConnectionConfig{process::ProcessAccess::Inspect, config.requireSameArchitecture}};
    if (auto connected = connection.connect(pid); !connected) {
        return connected.error();
    }
    return std::unique_ptr<AcquisitionSession>(new AcquisitionSession(std::move(connection), std::move(config)));
}

Result<std::unique_ptr<AcquisitionSession>> AcquisitionSession::attachByName(std::wstring_view executableName,
                                                                             SessionConfig config) {
    auto matches = process::findProcessesByName(executableName);
    if (!matches) {
        return matches.error();
    }
    if (matches->empty()) {
        return makeError(ErrorCode::ProcessNotFound, "attachByName: no running process has that executable name");
    }
    if (matches->size() > 1) {
        std::string pids;
        for (const process::ProcessEntry& entry : matches.value()) {
            pids += (pids.empty() ? "" : ", ") + std::to_string(entry.pid);
        }
        return makeError(ErrorCode::InvalidArgument, "attachByName: " + std::to_string(matches->size()) +
                                                         " processes match (pids " + pids + "); attach by pid");
    }
    return attach(matches->front().pid, std::move(config));
}

Result<std::shared_ptr<const SampleChannel>> AcquisitionSession::addPoint(AcquisitionPoint spec) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string label = "addPoint '" + spec.name + "'";
    if (started_ || stopped_) {
        return makeError(ErrorCode::InvalidState, label + ": session already started");
    }
    if (spec.name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "addPoint: name is empty");
    }
    for (const auto& existing : points_) {
        if (existing->spec.name == spec.name) {
            return makeError(ErrorCode::InvalidArgument, label + ": duplicate name");
        }
    }
    if (!spec.layout) {
        return makeError(ErrorCode::InvalidArgument, label + ": no layout");
    }
    if (spec.count == 0) {
        return makeError(ErrorCode::InvalidArgument, label + ": count is 0");
    }
    const std::size_t size = spec.layout->size();
    const std::size_t stride = spec.stride != 0 ? spec.stride : size;
    if (stride < size) {
        return makeError(ErrorCode::InvalidArgument, label + ": stride " + std::to_string(stride) +
                                                         " is smaller than the layout size " + std::to_string(size));
    }
    if (spec.interval.count() <= 0) {
        return makeError(ErrorCode::InvalidArgument, label + ": interval must be positive");
    }
    if (spec.attemptsPerRun == 0) {
        return makeError(ErrorCode::InvalidArgument, label + ": attemptsPerRun is 0");
    }
    if (spec.layout->options().alignment == interpretation::AlignmentPolicy::RequireNatural &&
        spec.address % spec.layout->alignment() != 0) {
        return makeError(ErrorCode::InvalidArgument, label + ": address " + hex(spec.address) +
                                                         " is not aligned to " +
                                                         std::to_string(spec.layout->alignment()));
    }
    if (spec.count - 1 > (std::numeric_limits<std::size_t>::max() - size) / stride) {
        return makeError(ErrorCode::LimitExceeded, label + ": size overflows");
    }
    const std::size_t extent = (spec.count - 1) * stride + size;
    if (extent > config_.reader.maxReadSize) {
        return makeError(ErrorCode::LimitExceeded, label + ": " + std::to_string(extent) +
                                                       " bytes exceed maxReadSize " +
                                                       std::to_string(config_.reader.maxReadSize));
    }

    if (config_.verifyRegions) {
        // Every byte of [address, address + extent) must be committed and readable now.
        std::uint64_t cursor = spec.address;
        const std::uint64_t end = spec.address + extent;
        while (cursor < end) {
            auto region = memory::queryRegion(connection_.nativeHandle(), cursor);
            if (!region) {
                Error error = region.error();
                error.context = label + ": " + error.context;
                return error;
            }
            if (!region->isReadable()) {
                return makeError(ErrorCode::MemoryInaccessible,
                                 label + ": " + hex(cursor) + " is in a " + memory::toString(region->state) +
                                     " region with protection " + memory::protection::describe(region->protection) +
                                     " (" + memory::toString(region->accessibility()) + ")");
            }
            cursor = region->end();
        }
    }

    transport::ChannelConfig channelConfig;
    channelConfig.name = spec.name;
    channelConfig.staleAfter = spec.staleAfter;
    channelConfig.historyCapacity = spec.historyCapacity;
    channelConfig.coalesceRepeatedFailures = true;
    auto channel = SampleChannel::create(channelConfig);
    if (!channel) {
        return channel.error();
    }

    auto point = std::make_unique<Point>();
    point->spec = std::move(spec);
    point->stride = stride;
    point->extent = extent;
    point->channel = std::move(channel).value();
    point->reader = std::make_unique<acquisition::MemoryReader>(connection_.nativeHandle());
    if (auto configured = point->reader->configure(config_.reader); !configured) {
        return configured.error();
    }

    Point* raw = point.get();
    point->task = std::make_unique<scheduling::PeriodicTask>(
        [this, raw](const scheduling::TaskContext& context) { return runPoint(*raw, context); });
    scheduling::TaskConfig taskConfig;
    taskConfig.name = point->spec.name;
    taskConfig.interval = point->spec.interval;
    taskConfig.policy = point->spec.policy;
    taskConfig.highResolutionTimer = config_.highResolutionTimer;
    taskConfig.failureBackoff = config_.failureBackoff;
    if (auto configured = point->task->configure(taskConfig); !configured) {
        return configured.error();
    }

    std::shared_ptr<const SampleChannel> consumerView = point->channel;
    points_.push_back(std::move(point));
    return consumerView;
}

Result<void> AcquisitionSession::runPoint(Point& point, const scheduling::TaskContext& context) {
    const AcquisitionPoint& spec = point.spec;
    std::optional<Error> failure;
    bool published = false;

    for (std::uint32_t attempt = 0; attempt < spec.attemptsPerRun; ++attempt) {
        auto bytes = point.reader->readBytes(spec.address, point.extent); // C
        if (!bytes) {
            failure = bytes.error(); // Read errors are not retried within a run.
            break;
        }
        auto sample = interpretation::interpretArray(*spec.layout, bytes.value(), spec.count, point.stride,
                                                     interpretation::InterpretOptions{spec.address}); // D
        if (!sample) {
            failure = sample.error();
            continue; // Possibly read mid-update; try again.
        }
        if (spec.validate) {
            if (auto valid = spec.validate(sample.value()); !valid) {
                failure = valid.error();
                continue;
            }
        }
        auto publication = spec.publishOnlyChanges
                               ? point.channel->publishIfChanged(std::move(sample).value(), context.startTime)
                               : point.channel->publish(std::move(sample).value(), context.startTime); // F
        if (!publication) {
            failure = publication.error();
            break;
        }
        published = true;
        break;
    }

    {
        std::lock_guard<std::mutex> lock(point.readStatsMutex);
        point.readStats = point.reader->statistics();
    }
    if (published) {
        return {};
    }

    (void)point.channel->publishFailure(*failure, context.startTime); // Coalesced when repeated.
    if (config_.maxConsecutiveFailures != 0 &&
        point.channel->status().consecutiveFailures >= config_.maxConsecutiveFailures) {
        point.stoppedByFailures = true;
        point.channel->close(*failure);
        point.task->requestStop(); // No further work for a point that keeps failing.
    }
    return *failure;
}

Result<void> AcquisitionSession::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_ || stopped_) {
        return makeError(ErrorCode::InvalidState, "start: session already started");
    }
    if (points_.empty()) {
        return makeError(ErrorCode::InvalidState, "start: no acquisition points");
    }
    auto state = connection_.refreshState();
    if (!state) {
        return state.error();
    }
    if (state.value() != process::ConnectionState::Connected) {
        return makeError(ErrorCode::ProcessTerminated, "start: target process has exited");
    }
    for (std::size_t i = 0; i < points_.size(); ++i) {
        if (auto startedTask = points_[i]->task->start(); !startedTask) {
            for (std::size_t j = 0; j < i; ++j) {
                (void)points_[j]->task->stop();
            }
            return startedTask.error();
        }
    }
    started_ = true;
    return {};
}

Result<void> AcquisitionSession::stop(std::chrono::milliseconds timeout) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
        return {};
    }
    std::optional<Error> firstError;
    for (const auto& point : points_) {
        if (auto stoppedTask = point->task->stop(timeout); !stoppedTask && !firstError) {
            firstError = stoppedTask.error();
        }
        point->channel->close(makeError(ErrorCode::Cancelled, "acquisition session stopped")); // Keeps an earlier reason.
    }
    stopped_ = true;
    if (firstError) {
        return *firstError;
    }
    return {};
}

Result<std::shared_ptr<const SampleChannel>> AcquisitionSession::channel(std::string_view name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& point : points_) {
        if (point->spec.name == name) {
            return std::shared_ptr<const SampleChannel>(point->channel);
        }
    }
    return makeError(ErrorCode::InvalidArgument, "channel: no point named '" + std::string(name) + "'");
}

SessionStatus AcquisitionSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    SessionStatus status;
    (void)connection_.refreshState(); // Failure is reflected in the returned status/lastError.
    status.process = connection_.status();
    status.started = started_;
    status.stopped = stopped_;
    for (const auto& point : points_) {
        PointStatus entry;
        entry.name = point->spec.name;
        entry.task = point->task->status();
        entry.channel = point->channel->status();
        {
            std::lock_guard<std::mutex> statsLock(point->readStatsMutex);
            entry.reads = point->readStats;
        }
        entry.stoppedByFailures = point->stoppedByFailures.load();
        status.points.push_back(std::move(entry));
    }
    return status;
}

} // namespace dai
