#include "dai/acquisition/MemoryReader.h"

#include "Win32Support.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

namespace dai::acquisition {

namespace {

struct SystemLimits {
    std::uint64_t pageSize = 0;
    Address userEnd = 0; // Exclusive end of the user-mode address space.
};

SystemLimits systemLimits() noexcept {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    return SystemLimits{info.dwPageSize, reinterpret_cast<std::uintptr_t>(info.lpMaximumApplicationAddress) + 1};
}

bool isUsableHandle(NativeHandle process) noexcept {
    return process != nullptr && process != INVALID_HANDLE_VALUE;
}

// True only when the process has definitely exited (needs
// PROCESS_QUERY_LIMITED_INFORMATION; otherwise "unknown" = false).
bool hasExited(NativeHandle process) noexcept {
    DWORD exitCode = 0;
    return ::GetExitCodeProcess(process, &exitCode) && exitCode != STILL_ACTIVE;
}

struct RawRead {
    bool ok = false;
    DWORD systemError = 0;
};

RawRead readRange(NativeHandle process, Address address, std::uint8_t* destination, std::uint64_t size) noexcept {
    SIZE_T copied = 0;
    if (::ReadProcessMemory(process, reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(address)), destination,
                            static_cast<SIZE_T>(size), &copied) &&
        copied == size) {
        return {true, 0};
    }
    const DWORD systemError = ::GetLastError();
    return {false, systemError != 0 ? systemError : static_cast<DWORD>(ERROR_PARTIAL_COPY)};
}

void appendUnreadable(std::vector<ByteRange>& ranges, std::uint64_t offset, std::uint64_t size) {
    if (!ranges.empty() && ranges.back().offset + ranges.back().size == offset) {
        ranges.back().size += size;
    } else {
        ranges.push_back(ByteRange{offset, size});
    }
}

std::string rangeText(Address address, std::uint64_t size) {
    return "[" + detail::hex(address) + ", " + detail::hex(address + size) + ")";
}

// Adds the elapsed time of one public read call to the statistics.
class ReadTimer {
public:
    explicit ReadTimer(std::chrono::nanoseconds& total) noexcept
        : total_(total), started_(std::chrono::steady_clock::now()) {}
    ~ReadTimer() { total_ += std::chrono::steady_clock::now() - started_; }
    ReadTimer(const ReadTimer&) = delete;
    ReadTimer& operator=(const ReadTimer&) = delete;

private:
    std::chrono::nanoseconds& total_;
    std::chrono::steady_clock::time_point started_;
};

} // namespace

Result<void> MemoryReader::configure(const ReaderConfig& config) {
    if (config.maxReadSize == 0 || config.chunkSize == 0) {
        return recordError(makeError(ErrorCode::InvalidArgument, "configure: maxReadSize and chunkSize must be >= 1"));
    }
    config_ = config;
    return {};
}

void MemoryReader::resetStatistics() noexcept {
    statistics_ = AcquisitionStatistics{};
    lastError_.reset();
}

Error MemoryReader::recordError(Error error) {
    lastError_ = error;
    return error;
}

Error MemoryReader::recordFailure(Error error) {
    ++statistics_.readsFailed;
    return recordError(std::move(error));
}

Error MemoryReader::partialReadError(Address address, std::size_t size, const TransferOutcome& outcome) {
    const Address firstUnreadable = address + outcome.unreadable.front().offset;
    return recordError(makeError(ErrorCode::PartialRead,
                                 "read " + rangeText(address, size) + ": " + std::to_string(outcome.bytesRead) +
                                     " of " + std::to_string(size) + " bytes readable; first unreadable byte at " +
                                     detail::hex(firstUnreadable)));
}

Error MemoryReader::validationError(Address address, std::string_view description) {
    ++statistics_.validationFailures;
    return recordError(makeError(ErrorCode::ValidationFailed, "value at " + detail::hex(address) +
                                                                  " failed check: " + std::string(description)));
}

Result<MemoryReader::TransferOutcome> MemoryReader::transfer(Address address, std::uint8_t* destination,
                                                             std::size_t size) {
    ReadTimer timer{statistics_.totalReadTime};
    ++statistics_.readsAttempted;
    statistics_.bytesRequested += size;

    if (!isUsableHandle(process_)) {
        return recordFailure(makeError(ErrorCode::InvalidArgument, "read: null or pseudo process handle"));
    }
    if (size == 0) {
        return recordFailure(makeError(ErrorCode::InvalidArgument, "read: size is 0"));
    }
    if (size > config_.maxReadSize) {
        return recordFailure(makeError(ErrorCode::LimitExceeded, "read: size " + std::to_string(size) +
                                                                     " exceeds maxReadSize " +
                                                                     std::to_string(config_.maxReadSize)));
    }
    if (destination == nullptr) {
        return recordFailure(makeError(ErrorCode::InvalidArgument, "read: destination is null"));
    }
    const SystemLimits limits = systemLimits();
    if (address >= limits.userEnd || size > limits.userEnd - address) {
        return recordFailure(makeError(ErrorCode::InvalidAddress, "read " + rangeText(address, size) +
                                                                      " leaves the user address space (end " +
                                                                      detail::hex(limits.userEnd) + ")"));
    }

    TransferOutcome outcome;
    DWORD firstSystemError = 0;

    for (std::uint64_t offset = 0; offset < size;) {
        const std::uint64_t chunk = std::min<std::uint64_t>(config_.chunkSize, size - offset);
        ++statistics_.systemCalls;
        const RawRead whole = readRange(process_, address + offset, destination + offset, chunk);
        if (whole.ok) {
            offset += chunk;
            continue;
        }

        if (hasExited(process_)) {
            return recordFailure(makeError(ErrorCode::ProcessTerminated,
                                           "read " + rangeText(address, size) + ": target process has exited"));
        }
        if (whole.systemError == ERROR_ACCESS_DENIED) {
            return recordFailure(detail::makeSystemError(ErrorCode::AccessDenied, whole.systemError,
                                                         "ReadProcessMemory " + rangeText(address + offset, chunk) +
                                                             " (handle needs PROCESS_VM_READ)"));
        }
        if (firstSystemError == 0) {
            firstSystemError = whole.systemError;
        }

        // Page-by-page retry to find exactly which bytes of this chunk are readable.
        const std::uint64_t chunkEnd = offset + chunk;
        std::uint64_t position = offset;
        while (position < chunkEnd) {
            const Address pieceAddress = address + position;
            const Address nextPage = (pieceAddress / limits.pageSize + 1) * limits.pageSize;
            const std::uint64_t piece = std::min<std::uint64_t>(chunkEnd, nextPage - address) - position;
            ++statistics_.systemCalls;
            if (!readRange(process_, pieceAddress, destination + position, piece).ok) {
                std::memset(destination + position, 0, static_cast<std::size_t>(piece));
                appendUnreadable(outcome.unreadable, position, piece);
            }
            position += piece;
        }
        offset = chunkEnd;
    }

    std::uint64_t unreadableBytes = 0;
    for (const ByteRange& range : outcome.unreadable) {
        unreadableBytes += range.size;
    }
    outcome.bytesRead = size - unreadableBytes;

    if (outcome.bytesRead == 0) {
        // A target that exited during the page-by-page retry looks unreadable too.
        if (hasExited(process_)) {
            return recordFailure(makeError(ErrorCode::ProcessTerminated,
                                           "read " + rangeText(address, size) + ": target process has exited"));
        }
        return recordFailure(detail::makeSystemError(ErrorCode::MemoryInaccessible, firstSystemError,
                                                     "read " + rangeText(address, size) + ": no byte is readable"));
    }

    statistics_.bytesRead += outcome.bytesRead;
    if (outcome.unreadable.empty()) {
        ++statistics_.readsComplete;
    } else {
        ++statistics_.readsPartial;
    }
    return outcome;
}

Result<void> MemoryReader::readInto(Address address, void* destination, std::size_t size) {
    auto outcome = transfer(address, static_cast<std::uint8_t*>(destination), size);
    if (!outcome) {
        return outcome.error();
    }
    if (!outcome->unreadable.empty()) {
        return partialReadError(address, size, outcome.value());
    }
    return {};
}

Result<std::vector<std::uint8_t>> MemoryReader::readBytes(Address address, std::size_t size) {
    // Allocate only for sizes the reader will accept; transfer() reports the rest.
    std::vector<std::uint8_t> bytes(size <= config_.maxReadSize ? size : 0);
    auto status = readInto(address, bytes.data(), size);
    if (!status) {
        return status.error();
    }
    return bytes;
}

Result<PartialReadResult> MemoryReader::readBytesAllowPartial(Address address, std::size_t size) {
    PartialReadResult result;
    result.address = address;
    result.bytes.resize(size <= config_.maxReadSize ? size : 0);
    auto outcome = transfer(address, result.bytes.data(), size);
    if (!outcome) {
        return outcome.error();
    }
    result.bytesRead = outcome->bytesRead;
    result.unreadable = std::move(outcome->unreadable);
    return result;
}

} // namespace dai::acquisition
