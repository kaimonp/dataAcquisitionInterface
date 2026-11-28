// MemoryReader.h - Reads bytes and typed values from another process.
//
// Lifecycle (shared module interface):
//   Initialization  MemoryReader{processHandle}   - borrowed handle, must outlive the reader
//   Configuration   configure(ReaderConfig)
//   Execution       readInto / readBytes / readBytesAllowPartial / read<T> /
//                   readArray<T> / readValidated<T> / readFinite<T>
//   Status          statistics()
//   Error           return values, plus lastError() (most recent failure)
//   Cleanup         resetStatistics(); the reader owns no resources
//
// Windows behavior:
//   - Needs a handle with PROCESS_VM_READ (and PROCESS_QUERY_LIMITED_INFORMATION
//     to tell a terminated target apart from unreadable memory).
//     dai::process::ProcessAccess::Inspect provides both.
//   - ReadProcessMemory is all-or-nothing per call. When a chunk fails, the
//     reader retries it page by page to find exactly which bytes are readable,
//     so partial reads are reported with page precision.
//   - The target keeps running: a multi-chunk read is not atomic.
//   - Reads never change the target's memory or protections.
//
// Thread safety: not internally synchronized. Use one reader per thread, or
// guard it externally.
#pragma once

#include "dai/acquisition/AcquisitionTypes.h"
#include "dai/common/Result.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace dai::acquisition {

class MemoryReader {
public:
    explicit MemoryReader(NativeHandle process) noexcept : process_(process) {}

    // InvalidArgument when maxReadSize or chunkSize is 0.
    Result<void> configure(const ReaderConfig& config);
    const ReaderConfig& config() const noexcept { return config_; }

    // Strict read: succeeds only when every byte was read.
    // Errors: InvalidArgument (null/pseudo handle, null destination, size 0),
    //         LimitExceeded (size > maxReadSize), InvalidAddress (range leaves the
    //         user address space), AccessDenied (handle lacks PROCESS_VM_READ),
    //         ProcessTerminated, MemoryInaccessible (no byte readable),
    //         PartialRead (some bytes readable; the destination then holds the
    //         readable bytes and zeros elsewhere).
    Result<void> readInto(Address address, void* destination, std::size_t size);

    // Strict read into a new buffer. Same errors as readInto.
    Result<std::vector<std::uint8_t>> readBytes(Address address, std::size_t size);

    // Lenient read: a partly readable range succeeds and reports which bytes
    // were unreadable. Fails like readInto, except that PartialRead is never
    // returned; MemoryInaccessible still is when no byte was readable.
    Result<PartialReadResult> readBytesAllowPartial(Address address, std::size_t size);

    // Integer, floating-point or enum value (little-endian, unaligned allowed).
    template <typename T>
    Result<T> read(Address address);

    // `count` consecutive values. InvalidArgument for count 0; LimitExceeded when
    // count * sizeof(T) exceeds maxReadSize.
    template <typename T>
    Result<std::vector<T>> readArray(Address address, std::size_t count);

    // read<T>, then ValidationFailed unless isValid(value) is true.
    template <typename T, typename Predicate>
    Result<T> readValidated(Address address, Predicate&& isValid, std::string_view description);

    // Floating-point value that must be finite (not NaN or infinity).
    template <typename T>
    Result<T> readFinite(Address address);

    const AcquisitionStatistics& statistics() const noexcept { return statistics_; }
    // Zeroes the statistics and clears lastError().
    void resetStatistics() noexcept;

    const std::optional<Error>& lastError() const noexcept { return lastError_; }
    NativeHandle process() const noexcept { return process_; }

private:
    struct TransferOutcome {
        std::uint64_t bytesRead = 0;
        std::vector<ByteRange> unreadable;
    };

    // Shared engine for every read. Validates arguments, reads in chunks with a
    // page-by-page fallback, zero-fills unreadable bytes and updates statistics.
    // Complete and partial reads succeed; everything else is an error.
    Result<TransferOutcome> transfer(Address address, std::uint8_t* destination, std::size_t size);

    Error recordError(Error error);
    Error recordFailure(Error error); // recordError + readsFailed
    Error partialReadError(Address address, std::size_t size, const TransferOutcome& outcome);
    Error validationError(Address address, std::string_view description);

    template <typename T>
    static constexpr bool kReadableType =
        (std::is_arithmetic_v<T> || std::is_enum_v<T>) && !std::is_same_v<std::remove_cv_t<T>, bool>;

    NativeHandle process_ = nullptr;
    ReaderConfig config_{};
    AcquisitionStatistics statistics_{};
    std::optional<Error> lastError_;
};

// ------------------------------------------------------------------ templates

template <typename T>
Result<T> MemoryReader::read(Address address) {
    static_assert(kReadableType<T>,
                  "read<T>: T must be an integer, floating-point or enum type (not bool); "
                  "structures are interpreted by Module D");
    T value{};
    auto status = readInto(address, &value, sizeof(T));
    if (!status) {
        return status.error();
    }
    return value;
}

template <typename T>
Result<std::vector<T>> MemoryReader::readArray(Address address, std::size_t count) {
    static_assert(kReadableType<T>, "readArray<T>: T must be an integer, floating-point or enum type (not bool)");
    const std::size_t size =
        count > (std::numeric_limits<std::size_t>::max)() / sizeof(T) ? (std::numeric_limits<std::size_t>::max)()
                                                                     : count * sizeof(T);
    // Allocate only for sizes the reader will accept; readInto reports the rest.
    std::vector<T> values(size <= config_.maxReadSize ? count : 0);
    auto status = readInto(address, values.data(), size);
    if (!status) {
        return status.error();
    }
    return values;
}

template <typename T, typename Predicate>
Result<T> MemoryReader::readValidated(Address address, Predicate&& isValid, std::string_view description) {
    auto value = read<T>(address);
    if (!value) {
        return value.error();
    }
    if (!std::forward<Predicate>(isValid)(value.value())) {
        return validationError(address, description);
    }
    return value;
}

template <typename T>
Result<T> MemoryReader::readFinite(Address address) {
    static_assert(std::is_floating_point_v<T>, "readFinite<T>: T must be float, double or long double");
    return readValidated<T>(address, [](T value) { return std::isfinite(value); }, "finite floating-point value");
}

} // namespace dai::acquisition
