// UniqueHandle.h - Move-only RAII owner of a Win32 kernel HANDLE.
//
// Windows behavior:
//   - Win32 APIs report failure either as NULL (OpenProcess, CreateEvent) or as
//     INVALID_HANDLE_VALUE (CreateToolhelp32Snapshot, CreateFile). Both are
//     stored as "no handle", so valid() is meaningful for either convention.
//   - Pseudo-handles such as GetCurrentProcess() (value -1, identical to
//     INVALID_HANDLE_VALUE) must NOT be wrapped; they are not closable.
//   - The destructor and reset() cannot report CloseHandle failures. Call
//     close() when the result must be checked.
#pragma once

#include "dai/common/Result.h"
#include "dai/process/ProcessTypes.h"

namespace dai::process {

class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(NativeHandle handle) noexcept;
    ~UniqueHandle();

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& other) noexcept;
    UniqueHandle& operator=(UniqueHandle&& other) noexcept;

    NativeHandle get() const noexcept { return handle_; }
    bool valid() const noexcept { return handle_ != nullptr; }
    explicit operator bool() const noexcept { return valid(); }

    // Gives up ownership without closing. The caller must close the result.
    NativeHandle release() noexcept;

    // Closes the current handle (if any) and takes ownership of `handle`.
    void reset(NativeHandle handle = nullptr) noexcept;

    // Closes the current handle and reports CloseHandle failure. Closing an
    // empty UniqueHandle succeeds. The object is empty afterwards in all cases.
    Result<void> close() noexcept;

private:
    NativeHandle handle_ = nullptr;
};

} // namespace dai::process
