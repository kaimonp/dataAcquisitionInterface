#include "dai/scheduling/Cancellation.h"

#include <thread>

namespace dai::scheduling {

bool CancellationToken::isCancellationRequested() const noexcept {
    if (!state_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->cancelled;
}

Result<void> CancellationToken::check() const {
    if (isCancellationRequested()) {
        return makeError(ErrorCode::Cancelled, "cancellation requested");
    }
    return {};
}

bool CancellationToken::sleepFor(std::chrono::nanoseconds duration) const {
    if (!state_) {
        std::this_thread::sleep_for(duration);
        return true;
    }
    std::unique_lock<std::mutex> lock(state_->mutex);
    return !state_->changed.wait_for(lock, duration, [this] { return state_->cancelled; });
}

CancellationSource::CancellationSource() : state_(std::make_shared<CancellationToken::State>()) {}

void CancellationSource::requestCancellation() noexcept {
    try {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->cancelled = true;
    } catch (...) {
        // std::mutex::lock only throws on system errors; nothing else to do.
    }
    state_->changed.notify_all();
}

bool CancellationSource::isCancellationRequested() const noexcept {
    return CancellationToken{state_}.isCancellationRequested();
}

void CancellationSource::reset() {
    state_ = std::make_shared<CancellationToken::State>();
}

} // namespace dai::scheduling
