#include "dai/process/UniqueHandle.h"

#include "Win32Support.h"

#include <utility>

namespace dai::process {

namespace {

NativeHandle normalize(NativeHandle handle) noexcept {
    return handle == INVALID_HANDLE_VALUE ? nullptr : handle;
}

} // namespace

UniqueHandle::UniqueHandle(NativeHandle handle) noexcept : handle_(normalize(handle)) {}

UniqueHandle::~UniqueHandle() {
    reset();
}

UniqueHandle::UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.release()) {}

UniqueHandle& UniqueHandle::operator=(UniqueHandle&& other) noexcept {
    if (this != &other) {
        reset(other.release());
    }
    return *this;
}

NativeHandle UniqueHandle::release() noexcept {
    return std::exchange(handle_, nullptr);
}

void UniqueHandle::reset(NativeHandle handle) noexcept {
    const NativeHandle previous = std::exchange(handle_, normalize(handle));
    if (previous != nullptr) {
        // Failure cannot be reported from here; use close() when it matters.
        ::CloseHandle(previous);
    }
}

Result<void> UniqueHandle::close() noexcept {
    const NativeHandle previous = release();
    if (previous == nullptr) {
        return {};
    }
    if (!::CloseHandle(previous)) {
        const DWORD systemError = ::GetLastError();
        try {
            return detail::makeSystemError(ErrorCode::SystemError, systemError, "CloseHandle");
        } catch (...) {
            // Allocation failed while describing the error; report the code alone.
            return Error{ErrorCode::SystemError, static_cast<std::uint32_t>(systemError), {}};
        }
    }
    return {};
}

} // namespace dai::process
