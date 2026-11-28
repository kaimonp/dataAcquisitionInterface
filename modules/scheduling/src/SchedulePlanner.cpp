#include "dai/scheduling/SchedulePlanner.h"

#include <cmath>

namespace dai::scheduling {

ScheduleDecision planNextRun(SchedulePolicy policy, std::chrono::nanoseconds interval, Clock::time_point anchor,
                             std::uint64_t currentSlot, Clock::time_point finishedAt) noexcept {
    if (policy == SchedulePolicy::FixedDelay) {
        return ScheduleDecision{finishedAt + interval, currentSlot + 1, 0};
    }

    std::uint64_t slot = currentSlot + 1;
    if (finishedAt > anchor) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(finishedAt - anchor).count();
        // Smallest grid slot due at or after finishedAt (ceiling division).
        const auto firstNotPassed = static_cast<std::uint64_t>((elapsed + interval.count() - 1) / interval.count());
        if (firstNotPassed > slot) {
            slot = firstNotPassed;
        }
    }
    const auto nextDue = anchor + std::chrono::duration_cast<Clock::duration>(interval * static_cast<std::int64_t>(slot));
    return ScheduleDecision{nextDue, slot, slot - currentSlot - 1};
}

std::chrono::nanoseconds backoffDelay(const FailureBackoff& backoff, std::chrono::nanoseconds interval,
                                      std::uint64_t consecutiveFailures) noexcept {
    if (!backoff.enabled || consecutiveFailures == 0) {
        return std::chrono::nanoseconds{0};
    }
    const std::chrono::nanoseconds cap = backoff.maxDelay > interval ? backoff.maxDelay : interval;
    // pow() grows without bound; anything at or beyond the cap is the cap.
    if (backoff.multiplier > 1.0 && consecutiveFailures >= 1100) {
        return cap;
    }
    const double delay = static_cast<double>(interval.count()) *
                         std::pow(backoff.multiplier, static_cast<double>(consecutiveFailures));
    if (!(delay < static_cast<double>(cap.count()))) {
        return cap;
    }
    return std::chrono::nanoseconds{std::llround(delay)};
}

} // namespace dai::scheduling
