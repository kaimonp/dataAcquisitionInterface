#include "dai/process/ProcessConnection.h"

#include "dai/process/ProcessQuery.h"
#include "Win32Support.h"

#include <algorithm>
#include <string>
#include <utility>

namespace dai::process {

namespace {

std::string pidText(ProcessId pid) {
    return "pid=" + std::to_string(pid);
}

} // namespace

ProcessConnection::ProcessConnection(const ProcessConnectionConfig& config) : config_(config) {}

ProcessConnection::~ProcessConnection() {
    disconnect();
}

ProcessConnection::ProcessConnection(ProcessConnection&& other) noexcept {
    takeFrom(other);
}

ProcessConnection& ProcessConnection::operator=(ProcessConnection&& other) noexcept {
    if (this != &other) {
        disconnect();
        takeFrom(other);
    }
    return *this;
}

void ProcessConnection::takeFrom(ProcessConnection& other) noexcept {
    config_ = other.config_;
    handle_ = std::move(other.handle_);
    pid_ = std::exchange(other.pid_, 0);
    state_ = std::exchange(other.state_, ConnectionState::Disconnected);
    metadata_ = std::move(other.metadata_);
    exitCode_ = std::move(other.exitCode_);
    lastError_ = std::move(other.lastError_);
    other.metadata_.reset();
    other.exitCode_.reset();
    other.lastError_.reset();
}

Error ProcessConnection::recordError(Error error) {
    lastError_ = error;
    return error;
}

Result<void> ProcessConnection::configure(const ProcessConnectionConfig& config) {
    if (state_ != ConnectionState::Disconnected) {
        return recordError(makeError(ErrorCode::AlreadyConnected,
                                     "configure: call disconnect() before changing the configuration"));
    }
    if (detail::toDesiredAccess(config.access) == 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: unknown ProcessAccess value"));
    }
    config_ = config;
    return {};
}

Result<void> ProcessConnection::connect(ProcessId pid) {
    if (state_ != ConnectionState::Disconnected) {
        return recordError(makeError(ErrorCode::AlreadyConnected,
                                     "connect(" + pidText(pid) + "): already attached to " + pidText(pid_) +
                                         "; call disconnect() first"));
    }
    if (pid == 0) {
        return recordError(makeError(ErrorCode::InvalidArgument,
                                     "connect: pid 0 is the System Idle Process and cannot be opened"));
    }
    const DWORD desiredAccess = detail::toDesiredAccess(config_.access);
    if (desiredAccess == 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "connect: unknown ProcessAccess value"));
    }

    UniqueHandle handle{::OpenProcess(desiredAccess, FALSE, pid)};
    if (!handle) {
        const DWORD systemError = ::GetLastError();
        return recordError(detail::makeSystemError(
            detail::classifyOpenProcessError(systemError), systemError,
            "OpenProcess(" + pidText(pid) + ", access=" + toString(config_.access) + ")"));
    }

    // OpenProcess succeeds for an exited process while any other handle keeps it
    // alive, but some metadata queries (QueryFullProcessImageNameW) then fail.
    // Check liveness first so the caller gets ProcessTerminated, not SystemError.
    const auto checkAlive = [&]() -> Result<void> {
        const DWORD waitResult = ::WaitForSingleObject(handle.get(), 0);
        if (waitResult == WAIT_OBJECT_0) {
            return makeError(ErrorCode::ProcessTerminated,
                             "connect(" + pidText(pid) + "): process has already exited");
        }
        if (waitResult != WAIT_TIMEOUT) {
            const DWORD systemError = ::GetLastError();
            return detail::makeSystemError(ErrorCode::SystemError, systemError,
                                           "WaitForSingleObject(" + pidText(pid) + ")");
        }
        return {};
    };

    if (auto alive = checkAlive(); !alive) {
        return recordError(alive.error());
    }

    auto metadata = queryProcessMetadata(handle.get());
    if (!metadata) {
        // The process may have exited during the query; report that instead.
        if (auto alive = checkAlive(); !alive && alive.error().code == ErrorCode::ProcessTerminated) {
            return recordError(alive.error());
        }
        return recordError(metadata.error());
    }

    if (config_.requireSameArchitecture && metadata->architecture != hostArchitecture()) {
        return recordError(makeError(ErrorCode::ArchitectureMismatch,
                                     "connect(" + pidText(pid) + "): target is " +
                                         toString(metadata->architecture) + ", host is " +
                                         toString(hostArchitecture())));
    }

    handle_ = std::move(handle);
    pid_ = pid;
    state_ = ConnectionState::Connected;
    metadata_ = std::move(metadata).value();
    exitCode_.reset();
    lastError_.reset();
    return {};
}

void ProcessConnection::disconnect() noexcept {
    handle_.reset();
    pid_ = 0;
    state_ = ConnectionState::Disconnected;
    metadata_.reset();
    exitCode_.reset();
}

Result<void> ProcessConnection::markTerminated() {
    state_ = ConnectionState::Terminated;
    DWORD exitCode = 0;
    if (!::GetExitCodeProcess(handle_.get(), &exitCode)) {
        const DWORD systemError = ::GetLastError();
        return recordError(detail::makeSystemError(ErrorCode::SystemError, systemError,
                                                   "GetExitCodeProcess(" + pidText(pid_) + ")"));
    }
    exitCode_ = static_cast<std::uint32_t>(exitCode);
    return {};
}

Result<ConnectionState> ProcessConnection::refreshState() {
    if (state_ != ConnectionState::Connected) {
        return state_;
    }
    const DWORD waitResult = ::WaitForSingleObject(handle_.get(), 0);
    switch (waitResult) {
    case WAIT_TIMEOUT:
        return state_;
    case WAIT_OBJECT_0: {
        auto marked = markTerminated();
        if (!marked) {
            return marked.error();
        }
        return state_;
    }
    default: {
        const DWORD systemError = ::GetLastError();
        return recordError(detail::makeSystemError(ErrorCode::SystemError, systemError,
                                                   "WaitForSingleObject(" + pidText(pid_) + ")"));
    }
    }
}

Result<void> ProcessConnection::waitForExit(std::chrono::milliseconds timeout) {
    if (state_ == ConnectionState::Disconnected) {
        return recordError(makeError(ErrorCode::NotConnected, "waitForExit: no process connected"));
    }
    if (state_ == ConnectionState::Terminated) {
        return {};
    }
    if (timeout.count() < 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "waitForExit: negative timeout"));
    }

    // INFINITE (0xFFFFFFFF) is reserved; clamp just below it.
    const long long maxWait = static_cast<long long>(INFINITE) - 1;
    const DWORD waitMs = static_cast<DWORD>(std::min<long long>(timeout.count(), maxWait));

    const DWORD waitResult = ::WaitForSingleObject(handle_.get(), waitMs);
    switch (waitResult) {
    case WAIT_OBJECT_0:
        return markTerminated();
    case WAIT_TIMEOUT:
        return recordError(makeError(ErrorCode::Timeout, "waitForExit(" + pidText(pid_) + "): still running after " +
                                                             std::to_string(waitMs) + " ms"));
    default: {
        const DWORD systemError = ::GetLastError();
        return recordError(detail::makeSystemError(ErrorCode::SystemError, systemError,
                                                   "WaitForSingleObject(" + pidText(pid_) + ")"));
    }
    }
}

ConnectionStatus ProcessConnection::status() const {
    ConnectionStatus result;
    result.state = state_;
    result.pid = pid_;
    result.exitCode = exitCode_;
    return result;
}

} // namespace dai::process
