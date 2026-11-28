// Result.h - Shared error type and Result<T> used by every DAI module.
//
// Header-only, no Windows dependency. C++17 has no std::expected, so this is a
// deliberately small subset of its behavior:
//   - Result<T> holds either a T or an Error.
//   - Result<void> holds either nothing (success) or an Error.
//   - value() on an error result throws std::bad_variant_access, and error() on a
//     success result throws std::bad_variant_access / std::bad_optional_access.
//     Always check hasValue() (or operator bool) first.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace dai {

// Error categories shared across modules. New modules may append values; existing
// values must never be renumbered.
enum class ErrorCode : std::uint32_t {
    None = 0,
    InvalidArgument,       // Caller passed a value the operation cannot accept.
    NotConnected,          // Operation requires an open process connection.
    AlreadyConnected,      // Operation requires the connection to be closed first.
    ProcessNotFound,       // No process with the requested identifier exists.
    AccessDenied,          // The OS refused the requested access rights.
    ProcessTerminated,     // The target process has exited.
    ArchitectureMismatch,  // Target architecture differs from the host and that was disallowed.
    Timeout,               // A wait finished before the awaited condition occurred.
    SystemError,           // Any other operating-system failure; see Error::systemError.
    // Added for Module B (memory region inspection).
    InvalidAddress,        // Address lies outside the target's user-mode address space or allocation.
    LimitExceeded,         // A configured safety limit (e.g. maximum region count) was reached.
    // Added for Module C (memory acquisition).
    MemoryInaccessible,    // No byte of the requested range could be read.
    PartialRead,           // Only part of the requested range could be read.
    ValidationFailed,      // Bytes were read but the value failed a validation check.
    // Added for Module D (data interpretation). These never come from a memory
    // read, so a code alone tells whether reading or interpreting failed.
    InvalidLayout,         // A structure layout / field descriptor is inconsistent.
    OutOfBounds,           // Interpretation would access bytes outside the supplied buffer.
    MalformedData,         // Bytes are present but violate the layout's rules or constraints.
    // Added for Module E (acquisition scheduling).
    InvalidState,          // Operation not allowed in the object's current state.
    Cancelled,             // Work stopped because cancellation was requested.
    TaskFailed,            // A scheduled task threw an exception.
    // Added for Module F (data transport).
    ChannelClosed,         // The producer closed the channel; no further snapshots will arrive.
};

constexpr const char* toString(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "None";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::NotConnected: return "NotConnected";
    case ErrorCode::AlreadyConnected: return "AlreadyConnected";
    case ErrorCode::ProcessNotFound: return "ProcessNotFound";
    case ErrorCode::AccessDenied: return "AccessDenied";
    case ErrorCode::ProcessTerminated: return "ProcessTerminated";
    case ErrorCode::ArchitectureMismatch: return "ArchitectureMismatch";
    case ErrorCode::Timeout: return "Timeout";
    case ErrorCode::SystemError: return "SystemError";
    case ErrorCode::InvalidAddress: return "InvalidAddress";
    case ErrorCode::LimitExceeded: return "LimitExceeded";
    case ErrorCode::MemoryInaccessible: return "MemoryInaccessible";
    case ErrorCode::PartialRead: return "PartialRead";
    case ErrorCode::ValidationFailed: return "ValidationFailed";
    case ErrorCode::InvalidLayout: return "InvalidLayout";
    case ErrorCode::OutOfBounds: return "OutOfBounds";
    case ErrorCode::MalformedData: return "MalformedData";
    case ErrorCode::InvalidState: return "InvalidState";
    case ErrorCode::Cancelled: return "Cancelled";
    case ErrorCode::TaskFailed: return "TaskFailed";
    case ErrorCode::ChannelClosed: return "ChannelClosed";
    }
    return "Unknown";
}

struct Error {
    ErrorCode code = ErrorCode::None;
    // Raw OS error value (Win32 GetLastError()) when the failure came from the OS; 0 otherwise.
    std::uint32_t systemError = 0;
    // Human-readable description of the failed operation, e.g. "OpenProcess(pid=1234)".
    std::string context;

    std::string describe() const {
        std::string text = toString(code);
        if (systemError != 0) {
            text += " (system error ";
            text += std::to_string(systemError);
            text += ')';
        }
        if (!context.empty()) {
            text += ": ";
            text += context;
        }
        return text;
    }
};

inline Error makeError(ErrorCode code, std::string context) {
    return Error{code, 0, std::move(context)};
}

template <typename T>
class [[nodiscard]] Result {
public:
    using ValueType = T;

    Result(const T& value) : storage_(std::in_place_index<0>, value) {}
    Result(T&& value) : storage_(std::in_place_index<0>, std::move(value)) {}
    Result(Error error) : storage_(std::in_place_index<1>, std::move(error)) {}

    bool hasValue() const noexcept { return storage_.index() == 0; }
    explicit operator bool() const noexcept { return hasValue(); }

    T& value() & { return std::get<0>(storage_); }
    const T& value() const& { return std::get<0>(storage_); }
    T&& value() && { return std::get<0>(std::move(storage_)); }

    T* operator->() { return &value(); }
    const T* operator->() const { return &value(); }
    T& operator*() & { return value(); }
    const T& operator*() const& { return value(); }

    const Error& error() const { return std::get<1>(storage_); }

private:
    std::variant<T, Error> storage_;
};

template <>
class [[nodiscard]] Result<void> {
public:
    using ValueType = void;

    Result() noexcept = default;
    Result(Error error) : error_(std::move(error)) {}

    bool hasValue() const noexcept { return !error_.has_value(); }
    explicit operator bool() const noexcept { return hasValue(); }

    const Error& error() const { return error_.value(); }

private:
    std::optional<Error> error_;
};

} // namespace dai
