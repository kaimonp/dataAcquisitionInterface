// Snapshot.h - Immutable, timestamped, sequenced data published by Module F.
//
// A Snapshot is a cheap, copyable handle to a record that is never modified
// after publication: the record is fully built, then published as one
// shared pointer, so a consumer can never observe a partially written value.
// Holding a snapshot keeps it alive and unchanged regardless of later
// publications.
#pragma once

#include "dai/common/Result.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

namespace dai::transport {

using Clock = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;

template <typename T>
class SnapshotChannel;

template <typename T>
class Snapshot {
public:
    // Empty snapshot: sequence 0, no value, no error (nothing published yet).
    Snapshot() = default;

    bool empty() const noexcept { return !record_; }

    // 1, 2, 3, ... per channel; 0 for an empty snapshot.
    std::uint64_t sequence() const noexcept { return record_ ? record_->sequence : 0; }

    // True when the snapshot carries a value (acquisition succeeded).
    bool isValid() const noexcept { return record_ && record_->value.has_value(); }

    // The published value, or nullptr for a failure or empty snapshot. Always const.
    const T* value() const noexcept { return isValid() ? &*record_->value : nullptr; }

    // Why the acquisition failed; empty for valid and empty snapshots.
    const std::optional<Error>& error() const noexcept { return record_ ? record_->error : kNoError; }

    // When the data was acquired (supplied by the producer, e.g. a scheduled
    // run's start time) and when it was published.
    Clock::time_point acquisitionTime() const noexcept { return record_ ? record_->acquisitionTime : Clock::time_point{}; }
    Clock::time_point publishTime() const noexcept { return record_ ? record_->publishTime : Clock::time_point{}; }
    WallClock::time_point wallTime() const noexcept { return record_ ? record_->wallTime : WallClock::time_point{}; }

    // Failures in a row (including this one) at the time of publication; 0 for valid snapshots.
    std::uint64_t consecutiveFailures() const noexcept { return record_ ? record_->consecutiveFailures : 0; }

    // Age of the data: now - acquisitionTime. Zero for an empty snapshot.
    std::chrono::nanoseconds age(Clock::time_point now = Clock::now()) const noexcept {
        return record_ ? std::chrono::duration_cast<std::chrono::nanoseconds>(now - record_->acquisitionTime)
                       : std::chrono::nanoseconds{0};
    }

    // Two handles to the same published record.
    bool sameAs(const Snapshot& other) const noexcept { return record_ == other.record_; }

private:
    friend class SnapshotChannel<T>;

    struct Record {
        std::uint64_t sequence = 0;
        Clock::time_point acquisitionTime;
        Clock::time_point publishTime;
        WallClock::time_point wallTime;
        std::optional<T> value;
        std::optional<Error> error;
        std::uint64_t consecutiveFailures = 0;
    };

    explicit Snapshot(std::shared_ptr<const Record> record) : record_(std::move(record)) {}

    inline static const std::optional<Error> kNoError{};

    std::shared_ptr<const Record> record_;
};

} // namespace dai::transport
