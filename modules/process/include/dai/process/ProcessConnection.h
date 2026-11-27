// ProcessConnection.h - Owns one open handle to one process and tracks its state.
//
// Lifecycle (maps to the framework's shared module interface):
//   Initialization  ProcessConnection{} or ProcessConnection{config}
//   Configuration   configure(config)            - only while Disconnected
//   Execution       connect(pid), refreshState(), waitForExit(timeout)
//   Status          status(), metadata()
//   Error           lastError()                  - most recent failed operation
//   Cleanup         disconnect() / destructor
//
// State machine:
//   Disconnected --connect()--> Connected --process exits, observed by
//   refreshState()/waitForExit()--> Terminated --disconnect()--> Disconnected
//   Connected --disconnect()--> Disconnected
//
// Windows behavior:
//   - The handle stays open in the Terminated state. While it is open the
//     process object (and its exit code) stays alive and its PID cannot be
//     reused, so nativeHandle() never silently refers to a different process.
//   - Exit is detected by waiting on the process handle (needs SYNCHRONIZE,
//     which both ProcessAccess levels include).
//
// Thread safety: not internally synchronized. Use one instance from one thread,
// or guard it externally. The value returned by nativeHandle() may be used
// concurrently by other threads as long as disconnect() is not called meanwhile.
#pragma once

#include "dai/common/Result.h"
#include "dai/process/ProcessTypes.h"
#include "dai/process/UniqueHandle.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace dai::process {

struct ProcessConnectionConfig {
    ProcessAccess access = ProcessAccess::QueryLimited;
    // When true, connect() fails with ArchitectureMismatch unless the target's
    // architecture equals hostArchitecture() (e.g. rejects WOW64 targets from
    // an x64 build).
    bool requireSameArchitecture = false;
};

struct ConnectionStatus {
    ConnectionState state = ConnectionState::Disconnected;
    ProcessId pid = 0;                        // 0 while Disconnected.
    std::optional<std::uint32_t> exitCode;    // Set once Terminated.
};

class ProcessConnection {
public:
    ProcessConnection() = default;
    explicit ProcessConnection(const ProcessConnectionConfig& config);
    ~ProcessConnection();

    ProcessConnection(const ProcessConnection&) = delete;
    ProcessConnection& operator=(const ProcessConnection&) = delete;
    // The moved-from object is left Disconnected with no error recorded.
    ProcessConnection(ProcessConnection&& other) noexcept;
    ProcessConnection& operator=(ProcessConnection&& other) noexcept;

    // Replaces the configuration. AlreadyConnected unless Disconnected;
    // InvalidArgument for an out-of-range access value.
    Result<void> configure(const ProcessConnectionConfig& config);
    const ProcessConnectionConfig& config() const noexcept { return config_; }

    // Opens `pid` with the configured access and reads its metadata.
    // Errors: AlreadyConnected, InvalidArgument (pid 0), ProcessNotFound,
    // AccessDenied, ArchitectureMismatch, ProcessTerminated (already exited),
    // SystemError. On failure the connection stays Disconnected.
    Result<void> connect(ProcessId pid);

    // Closes the handle (if any) and returns to Disconnected. Idempotent.
    // lastError() is preserved.
    void disconnect() noexcept;

    // Non-blocking liveness check. Moves Connected -> Terminated when the process
    // has exited. Returns the (possibly updated) state; in Disconnected and
    // Terminated it returns immediately without a system call.
    Result<ConnectionState> refreshState();

    // Blocks up to `timeout` for the process to exit. Success means the state is
    // Terminated. Errors: NotConnected, InvalidArgument (negative timeout),
    // Timeout (still running; state stays Connected), SystemError.
    Result<void> waitForExit(std::chrono::milliseconds timeout);

    // Cached state; call refreshState() first for a fresh liveness check.
    ConnectionStatus status() const;

    // Metadata captured at connect(); empty while Disconnected.
    const std::optional<ProcessMetadata>& metadata() const noexcept { return metadata_; }

    // The most recent failure of any member function; cleared by a successful connect().
    const std::optional<Error>& lastError() const noexcept { return lastError_; }

    // Borrowed handle for other modules (memory inspection / acquisition).
    // nullptr while Disconnected. Do not close it.
    NativeHandle nativeHandle() const noexcept { return handle_.get(); }

private:
    Error recordError(Error error);
    Result<void> markTerminated();
    void takeFrom(ProcessConnection& other) noexcept;

    ProcessConnectionConfig config_{};
    UniqueHandle handle_;
    ProcessId pid_ = 0;
    ConnectionState state_ = ConnectionState::Disconnected;
    std::optional<ProcessMetadata> metadata_;
    std::optional<std::uint32_t> exitCode_;
    std::optional<Error> lastError_;
};

} // namespace dai::process
