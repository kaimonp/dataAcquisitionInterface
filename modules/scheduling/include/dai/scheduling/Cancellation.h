// Cancellation.h - Cooperative cancellation for scheduled tasks.
//
// A running task cannot be interrupted from outside (C++ has no safe thread
// abort). Instead the task polls its token, or sleeps through it, and returns
// early when cancellation is requested.
#pragma once

#include "dai/common/Result.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace dai::scheduling {

class CancellationSource;

// Copyable, cheap handle observed by a task. A default-constructed token is
// never cancelled.
class CancellationToken {
public:
    CancellationToken() = default;

    bool isCancellationRequested() const noexcept;

    // Cancelled if cancellation was requested, success otherwise. Lets a task
    // write `if (auto c = token.check(); !c) return c;`.
    Result<void> check() const;

    // Sleeps up to `duration`, waking immediately on cancellation. Returns
    // false when cancelled (before or during the sleep).
    bool sleepFor(std::chrono::nanoseconds duration) const;

private:
    friend class CancellationSource;
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        bool cancelled = false; // Guarded by mutex.
    };
    explicit CancellationToken(std::shared_ptr<State> state) : state_(std::move(state)) {}

    std::shared_ptr<State> state_;
};

// Owner side: issues tokens and requests cancellation.
class CancellationSource {
public:
    CancellationSource();

    CancellationToken token() const { return CancellationToken{state_}; }
    void requestCancellation() noexcept;
    bool isCancellationRequested() const noexcept;
    // Starts a fresh, uncancelled generation; earlier tokens stay cancelled if they were.
    void reset();

private:
    std::shared_ptr<CancellationToken::State> state_;
};

} // namespace dai::scheduling
