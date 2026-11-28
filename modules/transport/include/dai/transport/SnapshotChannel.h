// SnapshotChannel.h - Thread-safe producer/consumer exchange of immutable snapshots.
//
// Lifecycle (shared module interface):
//   Initialization / Configuration  SnapshotChannel<T>::create(ChannelConfig)
//   Execution     producer: publish(), publishFailure(), close()
//                 consumer: latest(), latestValid(), waitForNewer(), readSince()
//   Status        status(), freshness()
//   Error         Result<T> return values; failure snapshots carry the producer's Error
//   Cleanup       close(); the channel is freed when the last shared_ptr goes
//
// Semantics:
//   - Latest-value channel: a consumer always reads the most recent snapshot.
//     A slow consumer may skip intermediate snapshots; readSince() (with a
//     history) reports exactly how many it missed.
//   - Publication is atomic: a snapshot becomes visible fully built or not at all.
//   - Sequence numbers increase by 1 per published snapshot; acquisition times
//     never go backwards (out-of-order publications are rejected).
//   - When updates stop, the last snapshot stays readable and unchanged;
//     freshness() turns Stale after staleAfter; waitForNewer() times out.
//     After close(), waiters wake at once with ChannelClosed.
//   - Change-only publishing: publishIfChanged() does not create a snapshot
//     when the value equals the latest one; it records a confirmation
//     instead. dataAge()/freshness() of the latest snapshot are measured from
//     its most recent confirmation, so unchanged data that is still being
//     acquired remains valid and Fresh, and turns Stale only when acquisition
//     stops.
//
// Thread safety: every member may be called concurrently from any number of
// producer and consumer threads. A short mutex protects only the pointer swap,
// sequence number and counters: records are built before it is taken, and
// consumers only copy a shared pointer while holding it.
#pragma once

#include "dai/common/Result.h"
#include "dai/transport/Snapshot.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dai::transport {

struct ChannelConfig {
    std::string name;
    // A valid snapshot older than this (by acquisition time) is Stale. 0 = never stale.
    std::chrono::nanoseconds staleAfter{0};
    // Number of recent snapshots kept for readSince(). 0 = no history.
    std::size_t historyCapacity = 0;
    // When true, a failure with the same ErrorCode as the current (failed)
    // latest snapshot is counted but not published again, so a producer that
    // keeps failing (e.g. target exited) does not wake consumers or create
    // snapshots on every attempt.
    bool coalesceRepeatedFailures = true;
};

enum class Freshness {
    NoData, // Nothing published yet.
    Fresh,  // Valid and within staleAfter.
    Stale,  // Valid but older than staleAfter.
    Failed, // The snapshot reports a failed acquisition.
};

constexpr const char* toString(Freshness freshness) noexcept {
    switch (freshness) {
    case Freshness::NoData: return "NoData";
    case Freshness::Fresh: return "Fresh";
    case Freshness::Stale: return "Stale";
    case Freshness::Failed: return "Failed";
    }
    return "Unknown";
}

struct ChannelStatus {
    std::string name;
    std::uint64_t latestSequence = 0;
    std::uint64_t valuesPublished = 0;
    std::uint64_t failuresPublished = 0;
    std::uint64_t failuresSuppressed = 0;  // Coalesced repeats (counted, not published).
    std::uint64_t consecutiveFailures = 0; // Live count, including suppressed ones.
    std::uint64_t rejectedPublications = 0;
    std::uint64_t confirmations = 0; // publishIfChanged() calls that found the value unchanged.
    // Acquisition time of the newest data (latest publication or confirmation).
    std::optional<Clock::time_point> lastConfirmedTime;
    std::optional<Clock::time_point> lastPublishTime;
    std::optional<Clock::time_point> lastAttemptTime; // Includes suppressed failures.
    bool closed = false;
    std::optional<Error> closeReason;
};

template <typename T>
struct HistoryRead {
    std::vector<Snapshot<T>> snapshots; // Ascending sequence, all newer than the requested one.
    std::uint64_t missed = 0;           // Newer snapshots that already left the history.
};

template <typename T>
class SnapshotChannel {
public:
    using Pointer = std::shared_ptr<SnapshotChannel<T>>;

    // InvalidArgument for an empty name or negative staleAfter.
    static Result<Pointer> create(ChannelConfig config) {
        if (config.name.empty()) {
            return makeError(ErrorCode::InvalidArgument, "SnapshotChannel: name is empty");
        }
        if (config.staleAfter.count() < 0) {
            return makeError(ErrorCode::InvalidArgument, "SnapshotChannel '" + config.name + "': staleAfter is negative");
        }
        return Pointer(new SnapshotChannel(std::move(config)));
    }

    SnapshotChannel(const SnapshotChannel&) = delete;
    SnapshotChannel& operator=(const SnapshotChannel&) = delete;

    const ChannelConfig& config() const noexcept { return config_; }

    // ---------------------------------------------------------------- producer

    // Publishes a value. Without an explicit acquisition time the channel uses
    // the publication time, taken under its lock, so concurrent producers can
    // never publish out of order.
    // Errors: ChannelClosed; with an explicit time, InvalidArgument when it is
    // in the future or earlier than the latest snapshot's.
    Result<Snapshot<T>> publish(T value) {
        return publishRecord(std::optional<T>(std::move(value)), std::nullopt, std::nullopt);
    }
    Result<Snapshot<T>> publish(T value, Clock::time_point acquisitionTime) {
        return publishRecord(std::optional<T>(std::move(value)), std::nullopt, acquisitionTime);
    }

    // Publishes a failed acquisition. With coalesceRepeatedFailures, a repeat
    // of the current failure's ErrorCode is only counted; the returned
    // snapshot is then the existing (unchanged) latest one.
    Result<Snapshot<T>> publishFailure(Error error) {
        return publishRecord(std::nullopt, std::optional<Error>(std::move(error)), std::nullopt);
    }
    Result<Snapshot<T>> publishFailure(Error error, Clock::time_point acquisitionTime) {
        return publishRecord(std::nullopt, std::optional<Error>(std::move(error)), acquisitionTime);
    }

    // Change-only publishing. When the latest snapshot is valid and its value
    // equals `value` (T::operator==), no snapshot is created: the call counts
    // a confirmation, refreshes the latest snapshot's data age, and returns
    // the existing snapshot (same sequence; consumers are not woken).
    // Otherwise it behaves exactly like publish(). The comparison runs
    // outside the channel lock. Errors as publish().
    Result<Snapshot<T>> publishIfChanged(T value) { return publishChanged(std::move(value), std::nullopt); }
    Result<Snapshot<T>> publishIfChanged(T value, Clock::time_point acquisitionTime) {
        return publishChanged(std::move(value), acquisitionTime);
    }

    // No further publications; wakes every waiter. Idempotent (the first reason is kept).
    void close(std::optional<Error> reason = std::nullopt) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (status_.closed) {
                return;
            }
            status_.closed = true;
            status_.closeReason = std::move(reason);
        }
        changed_.notify_all();
    }

    // ---------------------------------------------------------------- consumer

    // The most recent snapshot (valid or failed); empty before the first publication.
    Snapshot<T> latest() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return Snapshot<T>{latest_};
    }

    // The most recent valid snapshot; empty if no value was ever published.
    Snapshot<T> latestValid() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return Snapshot<T>{latestValid_};
    }

    // Waits for a snapshot with sequence > afterSequence and returns the latest one.
    // A newer snapshot is always delivered, even after close(). Otherwise:
    // ChannelClosed (with the close reason) or Timeout.
    Result<Snapshot<T>> waitForNewer(std::uint64_t afterSequence, std::chrono::milliseconds timeout) const {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto ready = [&] { return status_.latestSequence > afterSequence || status_.closed; };
        if (timeout == (std::chrono::milliseconds::max)()) {
            changed_.wait(lock, ready);
        } else {
            changed_.wait_for(lock, timeout, ready);
        }
        if (status_.latestSequence > afterSequence) {
            return Snapshot<T>{latest_};
        }
        if (status_.closed) {
            std::string reason = status_.closeReason ? ": " + status_.closeReason->describe() : std::string{};
            return Error{ErrorCode::ChannelClosed, 0, "channel '" + config_.name + "' closed" + reason};
        }
        return makeError(ErrorCode::Timeout, "channel '" + config_.name + "': no snapshot after " +
                                                 std::to_string(afterSequence) + " within " +
                                                 std::to_string(timeout.count()) + " ms");
    }

    // Every retained snapshot newer than afterSequence, oldest first, plus how
    // many newer ones were already dropped from the history. InvalidState
    // without a history (historyCapacity 0).
    Result<HistoryRead<T>> readSince(std::uint64_t afterSequence) const {
        if (config_.historyCapacity == 0) {
            return makeError(ErrorCode::InvalidState, "channel '" + config_.name + "' keeps no history");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        HistoryRead<T> result;
        if (!history_.empty() && history_.front()->sequence > afterSequence + 1) {
            result.missed = history_.front()->sequence - afterSequence - 1;
        }
        for (const auto& record : history_) {
            if (record->sequence > afterSequence) {
                result.snapshots.push_back(Snapshot<T>{record});
            }
        }
        return result;
    }

    // How old the information in `snapshot` is: for the channel's latest
    // snapshot, the time since it was last published or confirmed; for an
    // older snapshot, its own age. Zero for an empty snapshot.
    std::chrono::nanoseconds dataAge(const Snapshot<T>& snapshot, Clock::time_point now = Clock::now()) const {
        if (snapshot.empty()) {
            return std::chrono::nanoseconds{0};
        }
        Clock::time_point basis = snapshot.acquisitionTime();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (snapshot.record_ == latest_ && status_.lastConfirmedTime) {
                basis = *status_.lastConfirmedTime;
            }
        }
        return std::chrono::duration_cast<std::chrono::nanoseconds>(now - basis);
    }

    // NoData / Failed / Stale (dataAge > staleAfter) / Fresh.
    Freshness freshness(const Snapshot<T>& snapshot, Clock::time_point now = Clock::now()) const {
        if (snapshot.empty()) {
            return Freshness::NoData;
        }
        if (!snapshot.isValid()) {
            return Freshness::Failed;
        }
        if (config_.staleAfter.count() > 0 && dataAge(snapshot, now) > config_.staleAfter) {
            return Freshness::Stale;
        }
        return Freshness::Fresh;
    }

    ChannelStatus status() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

private:
    using Record = typename Snapshot<T>::Record;

    explicit SnapshotChannel(ChannelConfig config) : config_(std::move(config)) { status_.name = config_.name; }

    // Builds a complete record outside the lock; nobody can see it until it
    // is committed with a single pointer assignment.
    static std::shared_ptr<Record> buildRecord(std::optional<T> value, std::optional<Error> error) {
        auto record = std::make_shared<Record>();
        record->wallTime = WallClock::now();
        record->value = std::move(value);
        record->error = std::move(error);
        return record;
    }

    // Validates and publishes `record` (or coalesces a repeated failure).
    // Caller holds mutex_. `published` is set when waiters must be notified.
    Result<Snapshot<T>> commitLocked(std::shared_ptr<Record>& record,
                                     std::optional<Clock::time_point> explicitAcquisitionTime, bool& published) {
        record->publishTime = Clock::now();
        const Clock::time_point acquisitionTime = explicitAcquisitionTime.value_or(record->publishTime);
        record->acquisitionTime = acquisitionTime;
        status_.lastAttemptTime = record->publishTime;
        if (status_.closed) {
            ++status_.rejectedPublications;
            return makeError(ErrorCode::ChannelClosed, "channel '" + config_.name + "' is closed");
        }
        if (acquisitionTime > record->publishTime) {
            ++status_.rejectedPublications;
            return makeError(ErrorCode::InvalidArgument,
                             "channel '" + config_.name + "': acquisition time is in the future");
        }
        if (status_.lastConfirmedTime && acquisitionTime < *status_.lastConfirmedTime) {
            ++status_.rejectedPublications;
            return makeError(ErrorCode::InvalidArgument, "channel '" + config_.name +
                                                             "': acquisition time is older than snapshot " +
                                                             std::to_string(status_.latestSequence) +
                                                             " or its latest confirmation");
        }

        if (record->error) {
            ++status_.consecutiveFailures;
            const bool repeat = config_.coalesceRepeatedFailures && latest_ && latest_->error &&
                                latest_->error->code == record->error->code;
            if (repeat) {
                ++status_.failuresSuppressed;
                return Snapshot<T>{latest_};
            }
        } else {
            status_.consecutiveFailures = 0;
        }

        record->sequence = status_.latestSequence + 1;
        record->consecutiveFailures = record->error ? status_.consecutiveFailures : 0;
        latest_ = record; // Publication: one pointer assignment.
        if (record->value) {
            latestValid_ = record;
            ++status_.valuesPublished;
        } else {
            ++status_.failuresPublished;
        }
        status_.latestSequence = record->sequence;
        status_.lastPublishTime = record->publishTime;
        status_.lastConfirmedTime = acquisitionTime;
        if (config_.historyCapacity > 0) {
            history_.push_back(record);
            while (history_.size() > config_.historyCapacity) {
                history_.pop_front();
            }
        }
        published = true;
        return Snapshot<T>{std::shared_ptr<const Record>(record)};
    }

    Result<Snapshot<T>> publishRecord(std::optional<T> value, std::optional<Error> error,
                                      std::optional<Clock::time_point> explicitAcquisitionTime) {
        auto record = buildRecord(std::move(value), std::move(error));
        bool published = false;
        Result<Snapshot<T>> result = [&] {
            std::lock_guard<std::mutex> lock(mutex_);
            return commitLocked(record, explicitAcquisitionTime, published);
        }();
        if (published) {
            changed_.notify_all();
        }
        return result;
    }

    // Change-only publication. The value comparison runs outside the lock;
    // the decision is committed only if the snapshot it was compared with is
    // still the latest (otherwise it compares again), so concurrent producers
    // can never publish two consecutive snapshots with equal values.
    Result<Snapshot<T>> publishChanged(T value, std::optional<Clock::time_point> explicitAcquisitionTime) {
        auto record = buildRecord(std::optional<T>(std::move(value)), std::nullopt);
        for (;;) {
            std::shared_ptr<const Record> current;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                current = latest_;
            }
            const bool unchanged = current && current->value && *current->value == *record->value;

            std::unique_lock<std::mutex> lock(mutex_);
            if (latest_ != current) {
                continue; // Something was published meanwhile: compare against it instead.
            }
            if (unchanged) {
                const Clock::time_point now = Clock::now();
                const Clock::time_point acquisitionTime = explicitAcquisitionTime.value_or(now);
                status_.lastAttemptTime = now;
                if (status_.closed) {
                    ++status_.rejectedPublications;
                    return makeError(ErrorCode::ChannelClosed, "channel '" + config_.name + "' is closed");
                }
                if (acquisitionTime > now ||
                    (status_.lastConfirmedTime && acquisitionTime < *status_.lastConfirmedTime)) {
                    ++status_.rejectedPublications;
                    return makeError(ErrorCode::InvalidArgument, "channel '" + config_.name +
                                                                     "': confirmation time out of order");
                }
                ++status_.confirmations;
                status_.lastConfirmedTime = acquisitionTime;
                return Snapshot<T>{current};
            }
            bool published = false;
            Result<Snapshot<T>> result = commitLocked(record, explicitAcquisitionTime, published);
            lock.unlock();
            if (published) {
                changed_.notify_all();
            }
            return result;
        }
    }

    const ChannelConfig config_;
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    // Guarded by mutex_.
    std::shared_ptr<const Record> latest_;
    std::shared_ptr<const Record> latestValid_;
    std::deque<std::shared_ptr<const Record>> history_;
    ChannelStatus status_;
};

} // namespace dai::transport
