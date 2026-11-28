#include "dai/scheduling/SchedulePlanner.h"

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

} // namespace dai::scheduling
