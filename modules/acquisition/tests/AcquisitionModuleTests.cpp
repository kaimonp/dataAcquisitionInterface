// AcquisitionModuleTests.cpp - Independent test executable for Module C (Memory Acquisition).
//
// Every target-based test starts its own TestTarget.exe --serve. Expected values
// come from TestTargetLayout.h (documented typed values and byte patterns) and
// the addresses the target reports. Each feature is tested with both successful
// reads and deliberately invalid reads.
//
// Usage: AcquisitionModuleTests.exe [--target <TestTarget.exe>] [--filter <substring>]

#include "dai/acquisition/AcquisitionTypes.h"
#include "dai/acquisition/MemoryReader.h"
#include "dai/testing/TestHarness.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

using namespace dai;
using namespace dai::acquisition;
using namespace dai::testing;
namespace v = dai::testing::layout::values;

namespace {

// ---------------------------------------------------------------- helpers

bool matchesPattern(TestContext& ctx, const std::uint8_t* bytes, std::uint64_t size, std::uint32_t seed,
                    std::uint64_t blockOffset, const std::string& label) {
    for (std::uint64_t i = 0; i < size; ++i) {
        const std::uint8_t expected = layout::patternByte(seed, blockOffset + i);
        if (bytes[i] != expected) {
            ctx.fail(label + ": byte " + std::to_string(i) + " is " + hex(bytes[i]) + ", expected " + hex(expected));
            return false;
        }
    }
    return true;
}

bool allZero(const std::uint8_t* bytes, std::uint64_t size) {
    for (std::uint64_t i = 0; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

std::string rangesText(const std::vector<ByteRange>& ranges) {
    std::string text;
    for (const ByteRange& range : ranges) {
        text += "{" + hex(range.offset) + "," + hex(range.size) + "}";
    }
    return text.empty() ? "{}" : text;
}

bool checkRanges(TestContext& ctx, const std::vector<ByteRange>& actual, const std::vector<ByteRange>& expected,
                 const std::string& label) {
    if (actual != expected) {
        ctx.fail(label + ": unreadable ranges " + rangesText(actual) + ", expected " + rangesText(expected));
        return false;
    }
    return true;
}

ScopedHandle openSelf(DWORD access = kInspectAccess) {
    return ScopedHandle{::OpenProcess(access, FALSE, ::GetCurrentProcessId())};
}

enum class Color16 : std::uint16_t { Beef = 0xBEEF };

// ---------------------------------------------------------------- configuration and arguments

void testConfigValidation(TestContext& ctx, const TestEnvironment&) {
    MemoryReader reader{nullptr};
    CHECK(ctx, reader.config().maxReadSize == 16u * 1024u * 1024u);
    CHECK(ctx, reader.config().chunkSize == 64u * 1024u);

    auto zeroChunk = reader.configure(ReaderConfig{1024, 0});
    REQUIRE_ERROR(ctx, zeroChunk, ErrorCode::InvalidArgument);
    auto zeroMax = reader.configure(ReaderConfig{0, 1024});
    REQUIRE_ERROR(ctx, zeroMax, ErrorCode::InvalidArgument);
    CHECK(ctx, reader.config().chunkSize == 64u * 1024u); // Unchanged after rejection.

    REQUIRE_OK(ctx, reader.configure(ReaderConfig{4096, 1}));
    CHECK(ctx, reader.config().maxReadSize == 4096u);
    CHECK(ctx, reader.config().chunkSize == 1u);
}

void testArgumentErrors(TestContext& ctx, const TestEnvironment&) {
    ScopedHandle self = openSelf();
    REQUIRE(ctx, self);
    const std::uint32_t local = 0x12345678;
    const Address localAddress = reinterpret_cast<std::uintptr_t>(&local);

    MemoryReader nullReader{nullptr};
    auto nullHandle = nullReader.read<std::uint32_t>(localAddress);
    REQUIRE_ERROR(ctx, nullHandle, ErrorCode::InvalidArgument);

    MemoryReader pseudoReader{::GetCurrentProcess()};
    auto pseudo = pseudoReader.read<std::uint32_t>(localAddress);
    REQUIRE_ERROR(ctx, pseudo, ErrorCode::InvalidArgument);

    MemoryReader reader{self.get()};
    REQUIRE_OK(ctx, reader.configure(ReaderConfig{1024, 64 * 1024}));

    // Sanity: the same reader succeeds on valid input.
    auto valid = reader.read<std::uint32_t>(localAddress);
    REQUIRE_OK(ctx, valid);
    CHECK(ctx, valid.value() == 0x12345678u);

    auto zeroSize = reader.readBytes(localAddress, 0);
    REQUIRE_ERROR(ctx, zeroSize, ErrorCode::InvalidArgument);
    auto nullDestination = reader.readInto(localAddress, nullptr, 4);
    REQUIRE_ERROR(ctx, nullDestination, ErrorCode::InvalidArgument);
    auto tooLarge = reader.readBytes(localAddress, 2048);
    REQUIRE_ERROR(ctx, tooLarge, ErrorCode::LimitExceeded);
    auto zeroCount = reader.readArray<std::uint32_t>(localAddress, 0);
    REQUIRE_ERROR(ctx, zeroCount, ErrorCode::InvalidArgument);
    auto overflowCount = reader.readArray<std::uint64_t>(localAddress, std::numeric_limits<std::size_t>::max() / 4);
    REQUIRE_ERROR(ctx, overflowCount, ErrorCode::LimitExceeded);

    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    const Address userEnd = reinterpret_cast<std::uintptr_t>(info.lpMaximumApplicationAddress) + 1;
    auto aboveUser = reader.read<std::uint32_t>(userEnd);
    REQUIRE_ERROR(ctx, aboveUser, ErrorCode::InvalidAddress);
    auto kernel = reader.read<std::uint32_t>(0xFFFF800000000000ull);
    REQUIRE_ERROR(ctx, kernel, ErrorCode::InvalidAddress);
    auto crossesEnd = reader.readBytes(userEnd - 2, 4);
    REQUIRE_ERROR(ctx, crossesEnd, ErrorCode::InvalidAddress);

    // The null page is inside the address range but never mapped.
    auto nullPage = reader.read<std::uint32_t>(0x1000);
    REQUIRE_ERROR(ctx, nullPage, ErrorCode::MemoryInaccessible);

    const AcquisitionStatistics& stats = reader.statistics();
    CHECK(ctx, stats.readsAttempted == 10);
    CHECK(ctx, stats.readsComplete == 1);
    CHECK(ctx, stats.readsFailed == 9);
    CHECK(ctx, stats.readsPartial == 0);
    REQUIRE(ctx, reader.lastError().has_value());
    CHECK(ctx, reader.lastError()->code == ErrorCode::MemoryInaccessible);
}

// ---------------------------------------------------------------- typed reads

void testTypedIntegers(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto u8 = reader.read<std::uint8_t>(base + v::kU8Offset);
    auto i8 = reader.read<std::int8_t>(base + v::kI8Offset);
    auto u16 = reader.read<std::uint16_t>(base + v::kU16Offset);
    auto i16 = reader.read<std::int16_t>(base + v::kI16Offset);
    auto u32 = reader.read<std::uint32_t>(base + v::kU32Offset);
    auto i32 = reader.read<std::int32_t>(base + v::kI32Offset);
    auto u64 = reader.read<std::uint64_t>(base + v::kU64Offset);
    auto i64 = reader.read<std::int64_t>(base + v::kI64Offset);
    REQUIRE_OK(ctx, u8);
    REQUIRE_OK(ctx, i8);
    REQUIRE_OK(ctx, u16);
    REQUIRE_OK(ctx, i16);
    REQUIRE_OK(ctx, u32);
    REQUIRE_OK(ctx, i32);
    REQUIRE_OK(ctx, u64);
    REQUIRE_OK(ctx, i64);
    CHECK(ctx, u8.value() == v::kU8);
    CHECK(ctx, i8.value() == v::kI8);
    CHECK(ctx, u16.value() == v::kU16);
    CHECK(ctx, i16.value() == v::kI16);
    CHECK(ctx, u32.value() == v::kU32);
    CHECK(ctx, i32.value() == v::kI32);
    CHECK(ctx, u64.value() == v::kU64);
    CHECK(ctx, i64.value() == v::kI64);

    // Reinterpreting the same bytes with a different type is the caller's choice.
    auto u32AsI32 = reader.read<std::int32_t>(base + v::kU32Offset);
    REQUIRE_OK(ctx, u32AsI32);
    CHECK(ctx, static_cast<std::uint32_t>(u32AsI32.value()) == v::kU32);

    // Deliberately invalid: the same typed read on a no-access page.
    auto denied = reader.read<std::uint64_t>(session->block("noaccess").base);
    REQUIRE_ERROR(ctx, denied, ErrorCode::MemoryInaccessible);
}

void testTypedFloatingPoint(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto f32 = reader.read<float>(base + v::kF32Offset);
    auto f64 = reader.read<double>(base + v::kF64Offset);
    REQUIRE_OK(ctx, f32);
    REQUIRE_OK(ctx, f64);
    CHECK(ctx, f32.value() == v::kF32);
    CHECK(ctx, f64.value() == v::kF64);

    // read<T> returns special values as they are...
    auto nan = reader.read<float>(base + v::kF32NaNOffset);
    auto inf = reader.read<double>(base + v::kF64InfOffset);
    REQUIRE_OK(ctx, nan);
    REQUIRE_OK(ctx, inf);
    CHECK(ctx, std::isnan(nan.value()));
    CHECK(ctx, std::isinf(inf.value()) && inf.value() > 0);

    // ...readFinite rejects them.
    auto finiteOk = reader.readFinite<double>(base + v::kF64Offset);
    REQUIRE_OK(ctx, finiteOk);
    CHECK(ctx, finiteOk.value() == v::kF64);
    auto finiteNaN = reader.readFinite<float>(base + v::kF32NaNOffset);
    REQUIRE_ERROR(ctx, finiteNaN, ErrorCode::ValidationFailed);
    auto finiteInf = reader.readFinite<double>(base + v::kF64InfOffset);
    REQUIRE_ERROR(ctx, finiteInf, ErrorCode::ValidationFailed);
    CHECK(ctx, reader.statistics().validationFailures == 2);

    // Deliberately invalid: floating-point read from a reserved page.
    auto reserved = reader.read<double>(session->block("reserved").base);
    REQUIRE_ERROR(ctx, reserved, ErrorCode::MemoryInaccessible);
}

void testTypedUnalignedAndEnum(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto unaligned = reader.read<std::uint32_t>(base + v::kUnalignedU32Offset);
    REQUIRE_OK(ctx, unaligned);
    CHECK(ctx, unaligned.value() == v::kUnalignedU32);

    auto color = reader.read<Color16>(base + v::kU16Offset);
    REQUIRE_OK(ctx, color);
    CHECK(ctx, color.value() == Color16::Beef);

    // Typed reads at every misalignment inside the documented array.
    for (std::uint64_t shift = 1; shift < 4; ++shift) {
        auto value = reader.read<std::uint32_t>(base + v::kArrayOffset + shift);
        REQUIRE_OK(ctx, value);
        std::uint8_t expected[8];
        const std::uint32_t pair[2] = {v::arrayElement(0), v::arrayElement(1)};
        std::memcpy(expected, pair, sizeof(pair));
        std::uint32_t expectedValue = 0;
        std::memcpy(&expectedValue, expected + shift, sizeof(expectedValue));
        CHECK(ctx, value.value() == expectedValue);
    }
}

void testTypedArray(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto array = reader.readArray<std::uint32_t>(base + v::kArrayOffset, v::kArrayCount);
    REQUIRE_OK(ctx, array);
    REQUIRE(ctx, array->size() == v::kArrayCount);
    bool allMatch = true;
    for (std::uint32_t i = 0; i < v::kArrayCount; ++i) {
        allMatch = allMatch && array.value()[i] == v::arrayElement(i);
    }
    CHECK(ctx, allMatch);

    auto single = reader.readArray<std::uint32_t>(base + v::kArrayOffset + 10 * sizeof(std::uint32_t), 1);
    REQUIRE_OK(ctx, single);
    CHECK(ctx, single.value()[0] == v::arrayElement(10));

    // Deliberately invalid: an array that runs off the end of the page is a strict-read failure.
    const std::size_t tailCount = 4; // 16 bytes starting 8 bytes before the end of the page.
    auto runsOff = reader.readArray<std::uint32_t>(base + session->pageSize() - 8, tailCount);
    REQUIRE_ERROR(ctx, runsOff, ErrorCode::PartialRead);
}

void testValidatedReads(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto accepted = reader.readValidated<std::uint32_t>(
        base + v::kU32Offset, [](std::uint32_t value) { return value == v::kU32; }, "equals 0xDEADBEEF");
    REQUIRE_OK(ctx, accepted);
    CHECK(ctx, accepted.value() == v::kU32);

    auto inRange = reader.readValidated<std::int16_t>(
        base + v::kI16Offset, [](std::int16_t value) { return value < 0; }, "negative");
    REQUIRE_OK(ctx, inRange);

    auto rejected = reader.readValidated<std::uint32_t>(
        base + v::kU32Offset, [](std::uint32_t value) { return value < 1000; }, "below 1000");
    REQUIRE_ERROR(ctx, rejected, ErrorCode::ValidationFailed);
    ctx.note("expected failure: " + rejected.error().describe());
    CHECK(ctx, rejected.error().context.find("below 1000") != std::string::npos);
    REQUIRE(ctx, reader.lastError().has_value());
    CHECK(ctx, reader.lastError()->code == ErrorCode::ValidationFailed);

    // A failed read is reported as a read error, not a validation failure.
    auto unreadable = reader.readValidated<std::uint32_t>(
        session->block("noaccess").base, [](std::uint32_t) { return true; }, "anything");
    REQUIRE_ERROR(ctx, unreadable, ErrorCode::MemoryInaccessible);

    const AcquisitionStatistics& stats = reader.statistics();
    CHECK(ctx, stats.validationFailures == 1);
    CHECK(ctx, stats.readsComplete == 3);
    CHECK(ctx, stats.readsFailed == 1);
}

// ---------------------------------------------------------------- byte reads and read sizes

void testFullBlockAllChunkSizes(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const TargetBlock rw = session->block("rw");
    const std::uint64_t size = session->pages(rw.pages);

    struct Case {
        std::size_t chunkSize;
        std::uint64_t expectedCalls;
    };
    const Case cases[] = {
        {64 * 1024, (size + 64 * 1024 - 1) / (64 * 1024)},
        {4096, size / 4096},
        {1000, (size + 999) / 1000},
        {1024 * 1024, 1},
    };
    for (const Case& test : cases) {
        MemoryReader reader{handle.get()};
        REQUIRE_OK(ctx, reader.configure(ReaderConfig{16u * 1024u * 1024u, test.chunkSize}));
        auto bytes = reader.readBytes(rw.base, static_cast<std::size_t>(size));
        REQUIRE_OK(ctx, bytes);
        REQUIRE(ctx, bytes->size() == size);
        matchesPattern(ctx, bytes->data(), size, layout::kPatternSeedRw, 0,
                       "rw with chunk " + std::to_string(test.chunkSize));
        CHECK(ctx, reader.statistics().systemCalls == test.expectedCalls);
        CHECK(ctx, reader.statistics().bytesRead == size);
    }

    // Deliberately invalid: the same block with a read-size limit below its size.
    MemoryReader limited{handle.get()};
    REQUIRE_OK(ctx, limited.configure(ReaderConfig{4096, 4096}));
    auto tooLarge = limited.readBytes(rw.base, static_cast<std::size_t>(size));
    REQUIRE_ERROR(ctx, tooLarge, ErrorCode::LimitExceeded);
    CHECK(ctx, limited.statistics().systemCalls == 0); // Rejected before any system call.
}

void testReadSizesAndPageBoundaries(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("rw").base;
    const std::uint64_t page = session->pageSize();
    MemoryReader reader{handle.get()};

    const std::uint64_t sizes[] = {1, 2, 3, 7, page - 1, page, page + 1, 2 * page - 1, 3 * page};
    const std::uint64_t offsets[] = {0, 1, page - 1, page - 3, 5 * page + 17};
    int combinations = 0;
    for (std::uint64_t offset : offsets) {
        for (std::uint64_t size : sizes) {
            auto bytes = reader.readBytes(base + offset, static_cast<std::size_t>(size));
            REQUIRE_OK(ctx, bytes);
            if (!matchesPattern(ctx, bytes->data(), size, layout::kPatternSeedRw, offset,
                                "offset " + std::to_string(offset) + " size " + std::to_string(size))) {
                return;
            }
            ++combinations;
        }
    }
    ctx.note(std::to_string(combinations) + " offset/size combinations verified");

    // Deliberately invalid: a read that ends exactly one byte past a mapped page.
    // Only the end of "values" is guaranteed unmapped (one page in a 64 KiB granule);
    // the OS may place another allocation directly after a full-granule block like "rw".
    const Address valuesEnd = session->block("values").base + page;
    auto pastEnd = reader.readBytesAllowPartial(valuesEnd - 1, 2);
    REQUIRE_OK(ctx, pastEnd);
    CHECK(ctx, pastEnd->bytesRead == 1u);
    checkRanges(ctx, pastEnd->unreadable, {ByteRange{1, 1}}, "one byte past values");
    auto strictPastEnd = reader.readBytes(valuesEnd - 1, 2);
    REQUIRE_ERROR(ctx, strictPastEnd, ErrorCode::PartialRead);
}

// ---------------------------------------------------------------- deliberately invalid reads

void testInaccessiblePages(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    MemoryReader reader{handle.get()};

    for (const char* name : {"noaccess", "reserved"}) {
        const Address base = session->block(name).base;
        auto strict = reader.readBytes(base, 16);
        REQUIRE_ERROR(ctx, strict, ErrorCode::MemoryInaccessible);
        ctx.note(std::string(name) + ": " + strict.error().describe());
        CHECK(ctx, strict.error().systemError != 0u);

        auto lenient = reader.readBytesAllowPartial(base, 16);
        REQUIRE_ERROR(ctx, lenient, ErrorCode::MemoryInaccessible);

        auto typed = reader.read<std::uint32_t>(base + 100);
        REQUIRE_ERROR(ctx, typed, ErrorCode::MemoryInaccessible);
    }

    // Mixed: pages 6-7 are committed PAGE_NOACCESS inside a readable allocation.
    const Address mixed = session->block(layout::kMixedName).base;
    auto noAccessSegment = reader.read<std::uint64_t>(mixed + session->pages(6));
    REQUIRE_ERROR(ctx, noAccessSegment, ErrorCode::MemoryInaccessible);
    // ...while page 0 of the same allocation is readable.
    auto readableSegment = reader.read<std::uint8_t>(mixed);
    REQUIRE_OK(ctx, readableSegment);
    CHECK(ctx, readableSegment.value() == layout::patternByte(layout::kPatternSeedMixed, 0));

    CHECK(ctx, reader.statistics().readsFailed == 7);
    CHECK(ctx, reader.statistics().readsComplete == 1);
}

void testFreeAndReleasedMemory(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    MemoryReader reader{handle.get()};

    // "values" is one page in a 64 KiB granule: the rest of the granule is never mapped.
    const Address afterValues = session->block("values").base + session->pageSize();
    auto unmapped = reader.read<std::uint32_t>(afterValues);
    REQUIRE_ERROR(ctx, unmapped, ErrorCode::MemoryInaccessible);

    // "ro" is readable (all zero) until the target releases it.
    const Address ro = session->block("ro").base;
    auto before = reader.readBytes(ro, static_cast<std::size_t>(session->pages(4)));
    REQUIRE_OK(ctx, before);
    CHECK(ctx, allZero(before->data(), before->size()));

    // Decommitted: the address stays reserved (nothing else can be placed
    // there), so the read must fail - deterministic.
    TARGET_COMMAND(ctx, session, "decommit ro 0 4", decommitted);
    auto afterDecommit = reader.readBytes(ro, 16);
    REQUIRE_ERROR(ctx, afterDecommit, ErrorCode::MemoryInaccessible);

    // Released: the address range is free, and the target itself may reuse
    // it immediately for a new allocation (its heap, for example). Our block
    // must be unreadable; something else being mapped there is legitimate.
    TARGET_COMMAND(ctx, session, "release ro", released);
    auto after = reader.readBytes(ro, 16);
    if (after.hasValue()) {
        MEMORY_BASIC_INFORMATION info{};
        REQUIRE(ctx, ::VirtualQueryEx(handle.get(), reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(ro)), &info,
                                      sizeof(info)) == sizeof(info));
        const bool stillOurBlock = info.AllocationProtect == PAGE_READONLY && info.RegionSize == session->pages(4);
        ctx.note("released address reused by the target: allocation protect " + hex(info.AllocationProtect) +
                 ", region " + hex(info.RegionSize) + " bytes");
        CHECK(ctx, !stillOurBlock);
    } else {
        CHECK(ctx, after.error().code == ErrorCode::MemoryInaccessible);
    }
}

void testGuardPageIsNotTouched(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    MemoryReader reader{handle.get()};
    const Address guard = session->block("guard").base;

    auto strict = reader.readBytes(guard, 16);
    REQUIRE_ERROR(ctx, strict, ErrorCode::MemoryInaccessible);
    ctx.note("guard read: " + strict.error().describe());
    auto second = reader.read<std::uint32_t>(guard + 8);
    REQUIRE_ERROR(ctx, second, ErrorCode::MemoryInaccessible);

    // The target's own view: the guard flag must still be set on every page.
    for (int page = 0; page < 4; ++page) {
        TARGET_COMMAND(ctx, session, "query guard " + std::to_string(page), state);
        if (state.find("protect=0x104") == std::string::npos) {
            ctx.fail("guard page " + std::to_string(page) + " changed by the read: " + state);
        }
    }
}

// ---------------------------------------------------------------- partial reads

void testPartialStrictFails(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address tail = session->block("values").base + session->pageSize() - v::kTailBytesFromEnd;
    MemoryReader reader{handle.get()};

    // Success first: the 4 bytes that are inside the page.
    auto inside = reader.read<std::uint32_t>(tail);
    REQUIRE_OK(ctx, inside);
    CHECK(ctx, inside.value() == v::kTailU32);

    // Deliberately invalid: 8 bytes, the last 4 past the page.
    auto typed = reader.read<std::uint64_t>(tail);
    REQUIRE_ERROR(ctx, typed, ErrorCode::PartialRead);
    ctx.note("expected failure: " + typed.error().describe());
    CHECK(ctx, typed.error().context.find("4 of 8 bytes readable") != std::string::npos);
    CHECK(ctx, typed.error().context.find(hex(tail + 4)) != std::string::npos);

    auto bytes = reader.readBytes(tail, 8);
    REQUIRE_ERROR(ctx, bytes, ErrorCode::PartialRead);

    const AcquisitionStatistics& stats = reader.statistics();
    CHECK(ctx, stats.readsComplete == 1);
    CHECK(ctx, stats.readsPartial == 2);
    CHECK(ctx, stats.readsFailed == 0);
    CHECK(ctx, stats.bytesRead == 4u + 4u + 4u);
}

void testPartialLenientTail(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address tail = session->block("values").base + session->pageSize() - v::kTailBytesFromEnd;
    MemoryReader reader{handle.get()};

    auto result = reader.readBytesAllowPartial(tail, 8);
    REQUIRE_OK(ctx, result);
    CHECK(ctx, !result->complete());
    CHECK(ctx, result->address == tail);
    CHECK(ctx, result->bytes.size() == 8u);
    CHECK(ctx, result->bytesRead == 4u);
    checkRanges(ctx, result->unreadable, {ByteRange{4, 4}}, "values tail");
    std::uint32_t readable = 0;
    std::memcpy(&readable, result->bytes.data(), sizeof(readable));
    CHECK(ctx, readable == v::kTailU32);
    CHECK(ctx, allZero(result->bytes.data() + 4, 4));

    // A complete read through the lenient API reports no unreadable ranges.
    auto complete = reader.readBytesAllowPartial(session->block("values").base, 64);
    REQUIRE_OK(ctx, complete);
    CHECK(ctx, complete->complete());
    CHECK(ctx, complete->bytesRead == 64u);
}

void testPartialMixedSpan(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address mixed = session->block(layout::kMixedName).base;
    const std::uint64_t page = session->pageSize();

    // Pages 1..7: readable 1-3 (RW, RO), unreadable 4-5 (reserved) and 6-7 (no access).
    for (std::size_t chunk : {std::size_t{64 * 1024}, std::size_t{4096}, std::size_t{3000}}) {
        MemoryReader reader{handle.get()};
        REQUIRE_OK(ctx, reader.configure(ReaderConfig{16u * 1024u * 1024u, chunk}));
        auto result = reader.readBytesAllowPartial(mixed + page, static_cast<std::size_t>(7 * page));
        REQUIRE_OK(ctx, result);
        const std::string label = "mixed pages 1-7, chunk " + std::to_string(chunk);
        CHECK(ctx, result->bytesRead == 3 * page);
        checkRanges(ctx, result->unreadable, {ByteRange{3 * page, 4 * page}}, label);
        matchesPattern(ctx, result->bytes.data(), 3 * page, layout::kPatternSeedMixed, page, label);
        CHECK(ctx, allZero(result->bytes.data() + 3 * page, 4 * page));
    }

    // Unaligned start and end across the RO -> reserved boundary.
    MemoryReader reader{handle.get()};
    auto boundary = reader.readBytesAllowPartial(mixed + 4 * page - 96, 200);
    REQUIRE_OK(ctx, boundary);
    CHECK(ctx, boundary->bytesRead == 96u);
    checkRanges(ctx, boundary->unreadable, {ByteRange{96, 104}}, "RO/reserved boundary");
    matchesPattern(ctx, boundary->bytes.data(), 96, layout::kPatternSeedMixed, 4 * page - 96, "RO/reserved boundary");
}

void testPartialHoleInMiddle(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address dynamic = session->block("dynamic").base;
    const std::uint64_t page = session->pageSize();
    MemoryReader reader{handle.get()};

    auto before = reader.readBytes(dynamic, static_cast<std::size_t>(4 * page));
    REQUIRE_OK(ctx, before);
    matchesPattern(ctx, before->data(), 4 * page, layout::kPatternSeedDynamic, 0, "dynamic before");

    TARGET_COMMAND(ctx, session, "protect dynamic 1 1 1", toNoAccess);

    auto lenient = reader.readBytesAllowPartial(dynamic, static_cast<std::size_t>(4 * page));
    REQUIRE_OK(ctx, lenient);
    CHECK(ctx, lenient->bytesRead == 3 * page);
    checkRanges(ctx, lenient->unreadable, {ByteRange{page, page}}, "dynamic with page 1 no-access");
    matchesPattern(ctx, lenient->bytes.data(), page, layout::kPatternSeedDynamic, 0, "dynamic page 0");
    matchesPattern(ctx, lenient->bytes.data() + 2 * page, 2 * page, layout::kPatternSeedDynamic, 2 * page,
                   "dynamic pages 2-3");
    CHECK(ctx, allZero(lenient->bytes.data() + page, page));

    auto strict = reader.readBytes(dynamic, static_cast<std::size_t>(4 * page));
    REQUIRE_ERROR(ctx, strict, ErrorCode::PartialRead);
    CHECK(ctx, strict.error().context.find(hex(dynamic + page)) != std::string::npos);

    // Reads that avoid the hole are complete.
    auto after = reader.readBytes(dynamic + 2 * page, static_cast<std::size_t>(2 * page));
    REQUIRE_OK(ctx, after);

    TARGET_COMMAND(ctx, session, "protect dynamic 1 1 4", restored);
    auto restoredRead = reader.readBytes(dynamic, static_cast<std::size_t>(4 * page));
    REQUIRE_OK(ctx, restoredRead);
    matchesPattern(ctx, restoredRead->data(), 4 * page, layout::kPatternSeedDynamic, 0, "dynamic restored");
}

// ---------------------------------------------------------------- repeated acquisition

void testObservesTargetChanges(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address values = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto original = reader.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_OK(ctx, original);
    CHECK(ctx, original.value() == v::kU32);

    TARGET_COMMAND(ctx, session, "write values " + std::to_string(v::kU32Offset) + " 44332211", wrote);
    auto changed = reader.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_OK(ctx, changed);
    CHECK(ctx, changed.value() == 0x11223344u);

    // Neighbouring values are untouched.
    auto neighbour = reader.read<std::int32_t>(values + v::kI32Offset);
    REQUIRE_OK(ctx, neighbour);
    CHECK(ctx, neighbour.value() == v::kI32);

    // Deliberately invalid write target: the target refuses to write a read-only block.
    std::string error;
    const std::string refused = session->command("write ro 0 01", error);
    CHECK(ctx, refused.rfind("ERR", 0) == 0);
}

void testRepeatedReadsReliable(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address values = session->block("values").base;
    const Address noAccess = session->block("noaccess").base;
    MemoryReader reader{handle.get()};

    // Warm up, then measure handle count.
    REQUIRE_OK(ctx, reader.read<std::uint32_t>(values));
    reader.resetStatistics();
    const DWORD handlesBefore = currentHandleCount();

    constexpr int kIterations = 1000;
    int mismatches = 0;
    int unexpected = 0;
    for (int i = 0; i < kIterations; ++i) {
        auto u32 = reader.read<std::uint32_t>(values + v::kU32Offset);
        auto f64 = reader.read<double>(values + v::kF64Offset);
        auto array = reader.readArray<std::uint32_t>(values + v::kArrayOffset, v::kArrayCount);
        auto failure = reader.read<std::uint32_t>(noAccess); // Must fail every time.
        if (!u32 || !f64 || !array) {
            ++unexpected;
            continue;
        }
        if (u32.value() != v::kU32 || f64.value() != v::kF64 || array.value()[63] != v::arrayElement(63)) {
            ++mismatches;
        }
        if (failure.hasValue() || failure.error().code != ErrorCode::MemoryInaccessible) {
            ++unexpected;
        }
    }
    const DWORD handlesAfter = currentHandleCount();
    const AcquisitionStatistics& stats = reader.statistics();
    ctx.note(std::to_string(stats.readsAttempted) + " reads, " + std::to_string(stats.systemCalls) +
             " system calls, total " + std::to_string(stats.totalReadTime.count() / 1000) + " us");

    CHECK(ctx, mismatches == 0);
    CHECK(ctx, unexpected == 0);
    CHECK(ctx, stats.readsAttempted == 4u * kIterations);
    CHECK(ctx, stats.readsComplete == 3u * kIterations);
    CHECK(ctx, stats.readsFailed == 1u * kIterations);
    CHECK(ctx, stats.bytesRead == static_cast<std::uint64_t>(kIterations) * (4 + 8 + 4 * v::kArrayCount));
    CHECK(ctx, stats.totalReadTime.count() > 0);
    CHECK(ctx, handlesAfter == handlesBefore);
}

// ---------------------------------------------------------------- access and termination

void testHandleWithoutVmRead(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address values = session->block("values").base;

    ScopedHandle queryOnly = session->open(PROCESS_QUERY_INFORMATION);
    REQUIRE(ctx, queryOnly);
    MemoryReader denied{queryOnly.get()};
    auto result = denied.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_ERROR(ctx, result, ErrorCode::AccessDenied);
    ctx.note("expected failure: " + result.error().describe());
    CHECK(ctx, result.error().systemError == static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));

    // The full inspection handle reads the same address.
    MemoryReader allowed{handle.get()};
    auto value = allowed.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_OK(ctx, value);
    CHECK(ctx, value.value() == v::kU32);

    // A read-only handle without query rights still reads, and still reports unreadable memory.
    ScopedHandle readOnly = session->open(PROCESS_VM_READ);
    REQUIRE(ctx, readOnly);
    MemoryReader readOnlyReader{readOnly.get()};
    auto viaReadOnly = readOnlyReader.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_OK(ctx, viaReadOnly);
    auto noAccess = readOnlyReader.read<std::uint32_t>(session->block("noaccess").base);
    REQUIRE_ERROR(ctx, noAccess, ErrorCode::MemoryInaccessible);
}

void testReadAfterTermination(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address values = session->block("values").base;
    MemoryReader reader{handle.get()};

    auto alive = reader.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_OK(ctx, alive);

    TARGET_COMMAND(ctx, session, "exit 0", exited);
    REQUIRE(ctx, session->waitForExit(5000));

    auto typed = reader.read<std::uint32_t>(values + v::kU32Offset);
    REQUIRE_ERROR(ctx, typed, ErrorCode::ProcessTerminated);
    ctx.note("expected failure: " + typed.error().describe());
    auto lenient = reader.readBytesAllowPartial(values, 64);
    REQUIRE_ERROR(ctx, lenient, ErrorCode::ProcessTerminated);
    auto array = reader.readArray<std::uint32_t>(values + v::kArrayOffset, 4);
    REQUIRE_ERROR(ctx, array, ErrorCode::ProcessTerminated);

    CHECK(ctx, reader.statistics().readsComplete == 1);
    CHECK(ctx, reader.statistics().readsFailed == 3);
}

// ---------------------------------------------------------------- statistics

void testStatisticsExactCounts(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address values = session->block("values").base;
    MemoryReader reader{handle.get()};

    REQUIRE_OK(ctx, reader.read<std::uint32_t>(values + v::kU32Offset));                    // complete, 4 B
    REQUIRE_OK(ctx, reader.readBytesAllowPartial(values + session->pageSize() - 4, 8));      // partial, 4 of 8 B
    auto failed = reader.readBytes(session->block("noaccess").base, 16);                     // failed, 0 of 16 B
    REQUIRE_ERROR(ctx, failed, ErrorCode::MemoryInaccessible);
    auto rejected = reader.readFinite<float>(values + v::kF32NaNOffset);                      // complete + validation
    REQUIRE_ERROR(ctx, rejected, ErrorCode::ValidationFailed);

    const AcquisitionStatistics& stats = reader.statistics();
    CHECK(ctx, stats.readsAttempted == 4);
    CHECK(ctx, stats.readsComplete == 2);
    CHECK(ctx, stats.readsPartial == 1);
    CHECK(ctx, stats.readsFailed == 1);
    CHECK(ctx, stats.validationFailures == 1);
    CHECK(ctx, stats.bytesRequested == 4u + 8u + 16u + 4u);
    CHECK(ctx, stats.bytesRead == 4u + 4u + 0u + 4u);
    CHECK(ctx, stats.systemCalls >= 4);
    CHECK(ctx, stats.totalReadTime.count() > 0);
    REQUIRE(ctx, reader.lastError().has_value());
    CHECK(ctx, reader.lastError()->code == ErrorCode::ValidationFailed);

    // Success does not clear lastError; resetStatistics does.
    REQUIRE_OK(ctx, reader.read<std::uint8_t>(values));
    CHECK(ctx, reader.lastError().has_value());
    reader.resetStatistics();
    CHECK(ctx, !reader.lastError().has_value());
    CHECK(ctx, reader.statistics().readsAttempted == 0);
    CHECK(ctx, reader.statistics().bytesRead == 0);
    CHECK(ctx, reader.statistics().totalReadTime.count() == 0);
}

const TestCase kTests[] = {
    {"Config.Validation", testConfigValidation},
    {"Arguments.InvalidRequests", testArgumentErrors},
    {"Typed.Integers", testTypedIntegers},
    {"Typed.FloatingPoint", testTypedFloatingPoint},
    {"Typed.UnalignedAndEnum", testTypedUnalignedAndEnum},
    {"Typed.Array", testTypedArray},
    {"Typed.Validated", testValidatedReads},
    {"Bytes.FullBlockAllChunkSizes", testFullBlockAllChunkSizes},
    {"Bytes.ReadSizesAndPageBoundaries", testReadSizesAndPageBoundaries},
    {"Invalid.InaccessiblePages", testInaccessiblePages},
    {"Invalid.FreeAndReleasedMemory", testFreeAndReleasedMemory},
    {"Invalid.GuardPageNotTouched", testGuardPageIsNotTouched},
    {"Partial.StrictReadFails", testPartialStrictFails},
    {"Partial.LenientTail", testPartialLenientTail},
    {"Partial.MixedSpan", testPartialMixedSpan},
    {"Partial.HoleInMiddle", testPartialHoleInMiddle},
    {"Repeated.ObservesTargetChanges", testObservesTargetChanges},
    {"Repeated.ReliableUnderLoad", testRepeatedReadsReliable},
    {"Access.HandleWithoutVmRead", testHandleWithoutVmRead},
    {"Termination.ReadAfterExit", testReadAfterTermination},
    {"Statistics.ExactCounts", testStatisticsExactCounts},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module C (Memory Acquisition) tests", std::begin(kTests), std::end(kTests), argc, argv);
}
