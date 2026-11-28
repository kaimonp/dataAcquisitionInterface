// SchedulePlanner.h - Pure scheduling arithmetic (no threads, no clocks read).
//
// PeriodicTask uses this to decide when the next run is due, so the policy
// rules can be tested exactly with synthetic time points.
#pragma once

#include "dai/scheduling/SchedulingTypes.h"

#include <chrono>
#include <cstdint>

namespace dai::scheduling {

struct ScheduleDecision {
    Clock::time_point nextDue;
    std::uint64_t slot = 0;         // FixedRate: grid index of nextDue relative to the anchor.
    std::uint64_t skippedSlots = 0; // FixedRate: slots passed over because the run overran.
};

// After the run for `currentSlot` finished at `finishedAt`:
//   FixedRate   nextDue = anchor + k * interval for the smallest k > currentSlot
//               with nextDue >= finishedAt; skippedSlots = k - currentSlot - 1.
//   FixedDelay  nextDue = finishedAt + interval; slot = currentSlot + 1.
// `interval` must be positive.
ScheduleDecision planNextRun(SchedulePolicy policy, std::chrono::nanoseconds interval, Clock::time_point anchor,
                             std::uint64_t currentSlot, Clock::time_point finishedAt) noexcept;

// Backoff delay after `consecutiveFailures` failed runs in a row:
// min(interval * multiplier^k, max(maxDelay, interval)). Zero when backoff is
// disabled or k is 0. `interval` must be positive.
std::chrono::nanoseconds backoffDelay(const FailureBackoff& backoff, std::chrono::nanoseconds interval,
                                      std::uint64_t consecutiveFailures) noexcept;

} // namespace dai::scheduling
