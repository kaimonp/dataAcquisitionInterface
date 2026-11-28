// ExclusionGroup.h - Mutual exclusion between tasks.
//
// Every PeriodicTask already runs its own invocations one at a time. Tasks
// whose configs share an ExclusionGroup additionally never run at the same
// time as each other: each run acquires the group before calling the task
// function and releases it afterwards. Waiting time is reported per run.
#pragma once

#include <mutex>
#include <string>

namespace dai::scheduling {

class ExclusionGroup {
public:
    explicit ExclusionGroup(std::string name) : name_(std::move(name)) {}
    ExclusionGroup(const ExclusionGroup&) = delete;
    ExclusionGroup& operator=(const ExclusionGroup&) = delete;

    const std::string& name() const noexcept { return name_; }

    // Acquired by PeriodicTask around each run. Callers outside the scheduler
    // may also lock it (e.g. to reconfigure a shared reader safely).
    std::mutex& mutex() noexcept { return mutex_; }

private:
    std::string name_;
    std::mutex mutex_;
};

} // namespace dai::scheduling
