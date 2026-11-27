// MemoryModuleTests.cpp - Independent test executable for Module B (Memory Region Inspection).
//
// Every target-based test starts its own TestTarget.exe in --serve mode. The
// target builds the layout from TestTargetLayout.h, reports the addresses it got,
// and applies protection changes on request. Expected results therefore come
// from known allocations, never from arbitrary process memory.
//
// Usage:
//   MemoryModuleTests.exe [--target <path-to-TestTarget.exe>] [--filter <substring>]
// Exit code: 0 when every test passes, 1 otherwise.

#include "dai/memory/MemoryTypes.h"
#include "dai/memory/Protection.h"
#include "dai/memory/RegionInspector.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dai;
using namespace dai::memory;
namespace layout = dai::testing::layout;

namespace {

// ---------------------------------------------------------------- framework

class TestContext {
public:
    void check(bool condition, const char* expression, const char* file, int line) {
        if (!condition) {
            fail(std::string(expression) + " (" + file + ":" + std::to_string(line) + ")");
        }
    }
    void fail(const std::string& message) {
        ++failures_;
        std::printf("    CHECK FAILED: %s\n", message.c_str());
    }
    void note(const std::string& text) { std::printf("    note: %s\n", text.c_str()); }
    int failures() const { return failures_; }

private:
    int failures_ = 0;
};

#define CHECK(ctx, condition) (ctx).check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define REQUIRE(ctx, condition)                                                    \
    do {                                                                           \
        const bool requireOk_ = static_cast<bool>(condition);                      \
        (ctx).check(requireOk_, #condition, __FILE__, __LINE__);                   \
        if (!requireOk_) {                                                         \
            return;                                                                \
        }                                                                          \
    } while (false)

// Requires a successful Result; prints its error otherwise.
#define REQUIRE_OK(ctx, result)                                                    \
    do {                                                                           \
        if (!(result).hasValue()) {                                                \
            (ctx).fail(std::string(#result) + " failed: " + (result).error().describe() + \
                       " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")");   \
            return;                                                                \
        }                                                                          \
    } while (false)

struct TestEnvironment {
    std::wstring targetPath;
    bool targetAvailable = false;
};

using TestFunction = void (*)(TestContext&, const TestEnvironment&);

struct TestCase {
    const char* name;
    TestFunction function;
};

// ---------------------------------------------------------------- helpers

class ScopedHandle {
public:
    ScopedHandle() = default;
    explicit ScopedHandle(HANDLE handle) : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~ScopedHandle() { reset(); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ScopedHandle(ScopedHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    ScopedHandle& operator=(ScopedHandle&& other) noexcept {
        if (this != &other) {
            reset(std::exchange(other.handle_, nullptr));
        }
        return *this;
    }

    HANDLE get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }
    void reset(HANDLE handle = nullptr) {
        if (handle_ != nullptr) {
            ::CloseHandle(handle_);
        }
        handle_ = handle;
    }

private:
    HANDLE handle_ = nullptr;
};

std::string narrow(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                           nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr,
                          nullptr);
    return result;
}

std::wstring currentExecutablePath() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(length);
    return buffer;
}

std::wstring directoryOf(const std::wstring& path) {
    const auto separator = path.find_last_of(L"\\/");
    return separator == std::wstring::npos ? std::wstring{L"."} : path.substr(0, separator);
}

std::string hex(std::uint64_t value) {
    char text[2 + 16 + 1];
    std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
    return text;
}

std::string describe(const MemoryRegion& region) {
    return "base=" + hex(region.baseAddress) + " size=" + hex(region.size) + " state=" + toString(region.state) +
           " protect=" + protection::describe(region.protection) + " allocBase=" + hex(region.allocationBase) +
           " allocProtect=" + protection::describe(region.allocationProtection) + " type=" + toString(region.type);
}

struct ExpectedRegion {
    Address base;
    std::uint64_t size;
    RegionState state;
    std::uint32_t protection;
    Address allocationBase;
    std::uint32_t allocationProtection;
    RegionType type;
};

std::string describe(const ExpectedRegion& region) {
    return "base=" + hex(region.base) + " size=" + hex(region.size) + " state=" + toString(region.state) +
           " protect=" + protection::describe(region.protection) + " allocBase=" + hex(region.allocationBase) +
           " allocProtect=" + protection::describe(region.allocationProtection) + " type=" + toString(region.type);
}

bool checkRegion(TestContext& ctx, const MemoryRegion& actual, const ExpectedRegion& expected,
                 const std::string& label) {
    const bool matches = actual.baseAddress == expected.base && actual.size == expected.size &&
                         actual.state == expected.state && actual.protection == expected.protection &&
                         actual.allocationBase == expected.allocationBase &&
                         actual.allocationProtection == expected.allocationProtection &&
                         actual.type == expected.type;
    if (!matches) {
        ctx.fail(label + "\n      expected " + describe(expected) + "\n      actual   " + describe(actual));
    }
    return matches;
}

void checkRegions(TestContext& ctx, const std::vector<MemoryRegion>& actual,
                  const std::vector<ExpectedRegion>& expected, const std::string& label) {
    if (actual.size() != expected.size()) {
        ctx.fail(label + ": expected " + std::to_string(expected.size()) + " regions, got " +
                 std::to_string(actual.size()));
        for (const MemoryRegion& region : actual) {
            ctx.note("  " + describe(region));
        }
        return;
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        checkRegion(ctx, actual[i], expected[i], label + " [" + std::to_string(i) + "]");
    }
}

const layout::SimpleBlock& simpleBlock(std::string_view name) {
    for (const layout::SimpleBlock& block : layout::kSimpleBlocks) {
        if (name == block.name) {
            return block;
        }
    }
    std::printf("FATAL: block %.*s not in layout\n", static_cast<int>(name.size()), name.data());
    std::abort();
}

// ---------------------------------------------------------------- target session

struct TargetBlock {
    Address base = 0;
    std::uint32_t pages = 0;
};

// TestTarget.exe --serve with stdin/stdout redirected to pipes.
class TargetSession {
public:
    static std::unique_ptr<TargetSession> launch(const std::wstring& executable, std::string& error) {
        SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE rawOutRead = nullptr, rawOutWrite = nullptr, rawInRead = nullptr, rawInWrite = nullptr;
        if (!::CreatePipe(&rawOutRead, &rawOutWrite, &inheritable, 0)) {
            error = "CreatePipe(stdout) failed: " + std::to_string(::GetLastError());
            return nullptr;
        }
        ScopedHandle outRead{rawOutRead}, outWrite{rawOutWrite};
        if (!::CreatePipe(&rawInRead, &rawInWrite, &inheritable, 0)) {
            error = "CreatePipe(stdin) failed: " + std::to_string(::GetLastError());
            return nullptr;
        }
        ScopedHandle inRead{rawInRead}, inWrite{rawInWrite};
        // The parent's ends must not leak into the child, or EOF never arrives.
        ::SetHandleInformation(outRead.get(), HANDLE_FLAG_INHERIT, 0);
        ::SetHandleInformation(inWrite.get(), HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = inRead.get();
        startup.hStdOutput = outWrite.get();
        startup.hStdError = outWrite.get();
        PROCESS_INFORMATION info{};
        std::wstring commandLine = L"\"" + executable + L"\" --serve --exit-after-ms 60000";
        if (!::CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                              nullptr, nullptr, &startup, &info)) {
            error = "CreateProcessW failed: " + std::to_string(::GetLastError());
            return nullptr;
        }

        auto session = std::unique_ptr<TargetSession>(new TargetSession());
        session->process_.reset(info.hProcess);
        ::CloseHandle(info.hThread);
        session->pid_ = info.dwProcessId;
        session->stdinWrite_ = std::move(inWrite);
        session->stdoutRead_ = std::move(outRead);
        // inRead / outWrite close here; only the child holds them now.

        std::string line;
        for (;;) {
            if (!session->readLine(line, 10000, error)) {
                error = "waiting for READY: " + error;
                return nullptr;
            }
            std::istringstream input(line);
            std::string keyword;
            input >> keyword;
            if (keyword == "READY") {
                break;
            }
            if (keyword == "PAGESIZE") {
                input >> session->pageSize_;
            } else if (keyword == "REGION") {
                std::string name, baseText;
                TargetBlock block;
                input >> name >> baseText >> block.pages;
                block.base = std::stoull(baseText, nullptr, 16);
                session->blocks_[name] = block;
            } else if (keyword == "ERR") {
                error = "target failed to build its layout: " + line;
                return nullptr;
            }
        }
        if (session->pageSize_ == 0 || session->blocks_.size() != std::size(layout::kSimpleBlocks) + 1) {
            error = "incomplete manifest from target";
            return nullptr;
        }
        return session;
    }

    ~TargetSession() {
        stdinWrite_.reset(); // EOF on the target's stdin ends it.
        if (process_ && ::WaitForSingleObject(process_.get(), 5000) == WAIT_TIMEOUT) {
            ::TerminateProcess(process_.get(), 1);
            ::WaitForSingleObject(process_.get(), 5000);
        }
    }

    DWORD pid() const { return pid_; }
    std::uint32_t pageSize() const { return pageSize_; }
    std::uint64_t pages(std::uint32_t count) const { return static_cast<std::uint64_t>(count) * pageSize_; }

    TargetBlock block(const std::string& name) const {
        const auto found = blocks_.find(name);
        return found == blocks_.end() ? TargetBlock{} : found->second;
    }

    // Sends one command and returns the reply line (or an empty string with `error` set).
    std::string command(const std::string& line, std::string& error) {
        const std::string text = line + "\n";
        DWORD written = 0;
        if (!::WriteFile(stdinWrite_.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
            written != text.size()) {
            error = "WriteFile to target failed: " + std::to_string(::GetLastError());
            return {};
        }
        std::string reply;
        if (!readLine(reply, 10000, error)) {
            return {};
        }
        return reply;
    }

    bool waitForExit(DWORD timeoutMs) const { return ::WaitForSingleObject(process_.get(), timeoutMs) == WAIT_OBJECT_0; }

    // A handle with exactly the requested rights, like a real consumer would hold.
    ScopedHandle open(DWORD access) const { return ScopedHandle{::OpenProcess(access, FALSE, pid_)}; }

private:
    TargetSession() = default;

    bool readLine(std::string& line, DWORD timeoutMs, std::string& error) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
            const auto newline = buffer_.find('\n');
            if (newline != std::string::npos) {
                line = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                return true;
            }
            DWORD available = 0;
            if (!::PeekNamedPipe(stdoutRead_.get(), nullptr, 0, nullptr, &available, nullptr)) {
                error = "target pipe closed (error " + std::to_string(::GetLastError()) + ")";
                return false;
            }
            if (available > 0) {
                char chunk[4096];
                DWORD read = 0;
                const DWORD toRead = available < sizeof(chunk) ? available : static_cast<DWORD>(sizeof(chunk));
                if (!::ReadFile(stdoutRead_.get(), chunk, toRead, &read, nullptr)) {
                    error = "ReadFile from target failed: " + std::to_string(::GetLastError());
                    return false;
                }
                buffer_.append(chunk, read);
                continue;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                error = "timed out waiting for target output";
                return false;
            }
            ::Sleep(2);
        }
    }

    ScopedHandle process_;
    ScopedHandle stdinWrite_;
    ScopedHandle stdoutRead_;
    DWORD pid_ = 0;
    std::uint32_t pageSize_ = 0;
    std::map<std::string, TargetBlock> blocks_;
    std::string buffer_;
};

constexpr DWORD kInspectAccess = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;

// Launches a target and opens an inspection handle, or fails the test.
#define START_TARGET(ctx, env, session, handle)                                    \
    REQUIRE(ctx, (env).targetAvailable);                                           \
    std::string launchError_;                                                      \
    auto session = TargetSession::launch((env).targetPath, launchError_);          \
    if (!session) {                                                                \
        (ctx).fail("could not start TestTarget: " + launchError_);                 \
        return;                                                                    \
    }                                                                              \
    ScopedHandle handle = session->open(kInspectAccess);                           \
    REQUIRE(ctx, handle)

// Sends a command and requires a reply starting with "OK".
#define TARGET_COMMAND(ctx, session, text, reply)                                  \
    std::string reply;                                                             \
    {                                                                              \
        std::string commandError_;                                                 \
        reply = (session)->command(text, commandError_);                           \
        if (reply.rfind("OK", 0) != 0) {                                           \
            (ctx).fail(std::string("target command '") + (text) + "' failed: " +   \
                       (reply.empty() ? commandError_ : reply));                   \
            return;                                                                \
        }                                                                          \
    }

// ---------------------------------------------------------------- tests without a target

void testProtectionClassification(TestContext& ctx, const TestEnvironment&) {
    using namespace protection;
    CHECK(ctx, NoAccess == PAGE_NOACCESS && ReadWrite == PAGE_READWRITE && Guard == PAGE_GUARD);

    CHECK(ctx, isReadable(ReadOnly));
    CHECK(ctx, isReadable(ReadWrite));
    CHECK(ctx, isReadable(WriteCopy));
    CHECK(ctx, isReadable(ExecuteRead));
    CHECK(ctx, isReadable(ExecuteReadWrite));
    CHECK(ctx, isReadable(ReadWrite | NoCache));
    CHECK(ctx, !isReadable(NoAccess));
    CHECK(ctx, !isReadable(Execute));
    CHECK(ctx, !isReadable(ReadWrite | Guard));
    CHECK(ctx, !isReadable(0));

    CHECK(ctx, isWritable(ReadWrite));
    CHECK(ctx, isWritable(WriteCopy));
    CHECK(ctx, isWritable(ExecuteReadWrite));
    CHECK(ctx, !isWritable(ReadOnly));
    CHECK(ctx, !isWritable(ExecuteRead));

    CHECK(ctx, isExecutable(Execute));
    CHECK(ctx, isExecutable(ExecuteWriteCopy));
    CHECK(ctx, !isExecutable(ReadWrite));

    CHECK(ctx, isCopyOnWrite(WriteCopy));
    CHECK(ctx, isCopyOnWrite(ExecuteWriteCopy));
    CHECK(ctx, !isCopyOnWrite(ReadWrite));
    CHECK(ctx, isGuard(ReadOnly | Guard));

    CHECK(ctx, protection::describe(ReadWrite) == "PAGE_READWRITE");
    CHECK(ctx, protection::describe(ReadWrite | Guard) == "PAGE_READWRITE|PAGE_GUARD");
    CHECK(ctx, protection::describe(0) == "0");
    CHECK(ctx, protection::describe(ReadOnly | 0x40000000u) == "PAGE_READONLY|0x40000000");
}

void testSystemMemoryInfo(TestContext& ctx, const TestEnvironment&) {
    const SystemMemoryInfo info = systemMemoryInfo();
    ctx.note("page=" + std::to_string(info.pageSize) + " granularity=" + std::to_string(info.allocationGranularity) +
             " user range=[" + hex(info.minimumApplicationAddress) + ", " + hex(info.maximumApplicationAddress) + "]");
    CHECK(ctx, info.pageSize == 4096);
    CHECK(ctx, info.allocationGranularity == 65536);
    CHECK(ctx, info.minimumApplicationAddress > 0);
    CHECK(ctx, info.maximumApplicationAddress > 0xFFFFFFFFull);
    CHECK(ctx, (info.maximumApplicationAddress + 1) % info.pageSize == 0);
}

void testSummarizeSyntheticRegions(TestContext& ctx, const TestEnvironment&) {
    using namespace protection;
    const std::vector<MemoryRegion> regions = {
        {0x10000, 0x1000, RegionState::Committed, RegionType::Private, ReadWrite, 0x10000, ReadWrite},
        {0x11000, 0x2000, RegionState::Committed, RegionType::Private, NoAccess, 0x10000, ReadWrite},
        {0x13000, 0x3000, RegionState::Committed, RegionType::Private, ReadWrite | Guard, 0x10000, ReadWrite},
        {0x16000, 0x4000, RegionState::Reserved, RegionType::Private, 0, 0x10000, ReadWrite},
        {0x1A000, 0x6000, RegionState::Free, RegionType::None, 0, 0, 0},
    };
    const RegionSummary summary = summarizeRegions(regions);
    CHECK(ctx, summary.regionCount == 5);
    CHECK(ctx, summary.committedCount == 3);
    CHECK(ctx, summary.committedBytes == 0x6000);
    CHECK(ctx, summary.reservedCount == 1);
    CHECK(ctx, summary.reservedBytes == 0x4000);
    CHECK(ctx, summary.freeCount == 1);
    CHECK(ctx, summary.freeBytes == 0x6000);
    CHECK(ctx, summary.readableCount == 1);
    CHECK(ctx, summary.readableBytes == 0x1000);
    CHECK(ctx, summary.inaccessibleCount == 2);
    CHECK(ctx, summary.inaccessibleBytes == 0x5000);
    CHECK(ctx, summarizeRegions({}).regionCount == 0);

    CHECK(ctx, regions[0].contains(0x10000) && regions[0].contains(0x10FFF) && !regions[0].contains(0x11000));
    CHECK(ctx, regions[0].end() == 0x11000);
    CHECK(ctx, regions[2].accessibility() == RegionAccessibility::Inaccessible);
    CHECK(ctx, regions[3].accessibility() == RegionAccessibility::NotCommitted);
}

void testArgumentErrors(TestContext& ctx, const TestEnvironment&) {
    auto nullQuery = queryRegion(nullptr, 0x10000);
    REQUIRE(ctx, !nullQuery.hasValue());
    CHECK(ctx, nullQuery.error().code == ErrorCode::InvalidArgument);

    auto pseudo = queryRegion(::GetCurrentProcess(), 0x10000);
    REQUIRE(ctx, !pseudo.hasValue());
    CHECK(ctx, pseudo.error().code == ErrorCode::InvalidArgument);

    auto nullEnumerate = enumerateRegions(nullptr);
    REQUIRE(ctx, !nullEnumerate.hasValue());
    CHECK(ctx, nullEnumerate.error().code == ErrorCode::InvalidArgument);

    auto nullAllocation = enumerateAllocation(nullptr, 0x10000);
    REQUIRE(ctx, !nullAllocation.hasValue());
    CHECK(ctx, nullAllocation.error().code == ErrorCode::InvalidArgument);
}

// ---------------------------------------------------------------- tests against TestTarget

void testQuerySimpleBlocks(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);

    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        const TargetBlock block = session->block(spec.name);
        REQUIRE(ctx, block.base != 0);
        auto region = queryRegion(handle.get(), block.base);
        REQUIRE_OK(ctx, region);

        const bool committed = (spec.allocationType & MEM_COMMIT) != 0;
        checkRegion(ctx, region.value(),
                    ExpectedRegion{block.base, session->pages(spec.pages),
                                   committed ? RegionState::Committed : RegionState::Reserved,
                                   committed ? spec.protection : 0u, block.base, spec.protection,
                                   RegionType::Private},
                    spec.name);
    }

    auto accessibilityOf = [&](const char* name) {
        auto region = queryRegion(handle.get(), session->block(name).base);
        return region ? region->accessibility() : RegionAccessibility::NotCommitted;
    };
    CHECK(ctx, accessibilityOf("rw") == RegionAccessibility::Readable);
    CHECK(ctx, accessibilityOf("ro") == RegionAccessibility::Readable);
    CHECK(ctx, accessibilityOf("noaccess") == RegionAccessibility::Inaccessible);
    CHECK(ctx, accessibilityOf("guard") == RegionAccessibility::Inaccessible);
    CHECK(ctx, accessibilityOf("reserved") == RegionAccessibility::NotCommitted);
}

void testQueryInteriorAddress(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const TargetBlock rw = session->block("rw");

    // VirtualQueryEx reports from the page containing the address to the end of the run.
    auto region = queryRegion(handle.get(), rw.base + session->pages(3) + 123);
    REQUIRE_OK(ctx, region);
    checkRegion(ctx, region.value(),
                ExpectedRegion{rw.base + session->pages(3), session->pages(rw.pages - 3), RegionState::Committed,
                               PAGE_READWRITE, rw.base, PAGE_READWRITE, RegionType::Private},
                "rw interior");

    // The last byte of the block still belongs to it.
    auto last = queryRegion(handle.get(), rw.base + session->pages(rw.pages) - 1);
    REQUIRE_OK(ctx, last);
    CHECK(ctx, last->allocationBase == rw.base);
    CHECK(ctx, last->end() == rw.base + session->pages(rw.pages));
}

void testQueryInvalidAddress(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address maximum = systemMemoryInfo().maximumApplicationAddress;

    auto above = queryRegion(handle.get(), maximum + 1);
    REQUIRE(ctx, !above.hasValue());
    CHECK(ctx, above.error().code == ErrorCode::InvalidAddress);

    auto kernel = queryRegion(handle.get(), 0xFFFF800000000000ull);
    REQUIRE(ctx, !kernel.hasValue());
    CHECK(ctx, kernel.error().code == ErrorCode::InvalidAddress);

    auto top = queryRegion(handle.get(), maximum);
    REQUIRE_OK(ctx, top);
    CHECK(ctx, top->contains(maximum));
}

void testAccessRequirements(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address rw = session->block("rw").base;

    // A handle without any query right is refused.
    ScopedHandle syncOnly = session->open(SYNCHRONIZE);
    REQUIRE(ctx, syncOnly);
    auto denied = queryRegion(syncOnly.get(), rw);
    REQUIRE(ctx, !denied.hasValue());
    ctx.note("expected failure: " + denied.error().describe());
    CHECK(ctx, denied.error().code == ErrorCode::AccessDenied);
    CHECK(ctx, denied.error().systemError == static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
    auto deniedEnumeration = enumerateRegions(syncOnly.get());
    REQUIRE(ctx, !deniedEnumeration.hasValue());
    CHECK(ctx, deniedEnumeration.error().code == ErrorCode::AccessDenied);

    // Documented requirement is PROCESS_QUERY_INFORMATION. Current Windows also
    // accepts PROCESS_QUERY_LIMITED_INFORMATION; record which one this system does.
    ScopedHandle limited = session->open(PROCESS_QUERY_LIMITED_INFORMATION);
    REQUIRE(ctx, limited);
    auto limitedQuery = queryRegion(limited.get(), rw);
    if (limitedQuery.hasValue()) {
        ctx.note("this system accepts PROCESS_QUERY_LIMITED_INFORMATION for VirtualQueryEx");
        CHECK(ctx, limitedQuery->baseAddress == rw);
    } else {
        ctx.note("this system requires PROCESS_QUERY_INFORMATION: " + limitedQuery.error().describe());
        CHECK(ctx, limitedQuery.error().code == ErrorCode::AccessDenied);
    }
}

std::vector<ExpectedRegion> expectedMixed(const TargetSession& session) {
    const Address base = session.block(layout::kMixedName).base;
    std::vector<ExpectedRegion> expected;
    for (const layout::MixedSegment& segment : layout::kMixedSegments) {
        expected.push_back(ExpectedRegion{base + session.pages(segment.firstPage), session.pages(segment.pageCount),
                                          segment.committed ? RegionState::Committed : RegionState::Reserved,
                                          segment.protection, base, layout::kMixedAllocationProtection,
                                          RegionType::Private});
    }
    return expected;
}

void testMixedAllocation(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block(layout::kMixedName).base;

    // Starting from an interior page of the reserved segment still yields the whole allocation.
    auto regions = enumerateAllocation(handle.get(), base + session->pages(5) + 17);
    REQUIRE_OK(ctx, regions);
    checkRegions(ctx, regions.value(), expectedMixed(*session), "mixed allocation");

    const RegionSummary summary = summarizeRegions(regions.value());
    CHECK(ctx, summary.committedBytes == session->pages(6));
    CHECK(ctx, summary.reservedBytes == session->pages(2));
    CHECK(ctx, summary.readableBytes == session->pages(4));
    CHECK(ctx, summary.inaccessibleBytes == session->pages(2));

    // An address inside a free region belongs to no allocation.
    auto all = enumerateRegions(handle.get());
    REQUIRE_OK(ctx, all);
    Address freeAddress = 0;
    for (const MemoryRegion& region : all.value()) {
        if (region.state == RegionState::Free && region.baseAddress != 0) {
            freeAddress = region.baseAddress;
            break;
        }
    }
    REQUIRE(ctx, freeAddress != 0);
    auto none = enumerateAllocation(handle.get(), freeAddress);
    REQUIRE(ctx, !none.hasValue());
    CHECK(ctx, none.error().code == ErrorCode::InvalidAddress);
}

void testEnumerateFullAddressSpace(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address userEnd = systemMemoryInfo().maximumApplicationAddress + 1;

    auto regions = enumerateRegions(handle.get());
    REQUIRE_OK(ctx, regions);
    const std::vector<MemoryRegion>& list = regions.value();
    REQUIRE(ctx, !list.empty());

    CHECK(ctx, list.front().baseAddress == 0);
    CHECK(ctx, list.back().end() == userEnd);
    bool contiguous = true;
    for (std::size_t i = 1; i < list.size(); ++i) {
        if (list[i].baseAddress != list[i - 1].end()) {
            contiguous = false;
            ctx.note("gap/overlap before " + describe(list[i]));
            break;
        }
    }
    CHECK(ctx, contiguous);

    // Every documented block appears as a region starting exactly at its base.
    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        const Address base = session->block(spec.name).base;
        bool found = false;
        for (const MemoryRegion& region : list) {
            if (region.baseAddress == base) {
                found = region.size == session->pages(spec.pages) && region.allocationBase == base;
                break;
            }
        }
        if (!found) {
            ctx.fail(std::string("block '") + spec.name + "' not found as an exact region");
        }
    }

    const RegionSummary summary = summarizeRegions(list);
    ctx.note(std::to_string(summary.regionCount) + " regions; committed " + std::to_string(summary.committedBytes) +
             " B, reserved " + std::to_string(summary.reservedBytes) + " B, readable " +
             std::to_string(summary.readableCount) + " regions, inaccessible " +
             std::to_string(summary.inaccessibleCount) + " regions");
    CHECK(ctx, summary.regionCount == list.size());
    CHECK(ctx, summary.freeBytes + summary.reservedBytes + summary.committedBytes == userEnd);
    CHECK(ctx, summary.readableCount + summary.inaccessibleCount == summary.committedCount);
    CHECK(ctx, summary.inaccessibleCount >= 3); // At least: noaccess, guard, mixed page 6-7.
}

void testEnumerateRangeAndFilter(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address mixed = session->block(layout::kMixedName).base;

    RegionEnumerationOptions range;
    range.startAddress = mixed;
    range.endAddress = mixed + session->pages(layout::kMixedPages);
    auto inRange = enumerateRegions(handle.get(), range);
    REQUIRE_OK(ctx, inRange);
    checkRegions(ctx, inRange.value(), expectedMixed(*session), "range over mixed");

    RegionEnumerationOptions all;
    auto everything = enumerateRegions(handle.get(), all);
    RegionEnumerationOptions nonFree;
    nonFree.includeFree = false;
    auto withoutFree = enumerateRegions(handle.get(), nonFree);
    REQUIRE_OK(ctx, everything);
    REQUIRE_OK(ctx, withoutFree);

    bool anyFree = false;
    for (const MemoryRegion& region : withoutFree.value()) {
        anyFree = anyFree || region.state == RegionState::Free;
    }
    CHECK(ctx, !anyFree);
    const RegionSummary full = summarizeRegions(everything.value());
    const RegionSummary filtered = summarizeRegions(withoutFree.value());
    CHECK(ctx, filtered.freeCount == 0);
    CHECK(ctx, filtered.regionCount < full.regionCount);
    // Our own blocks do not change between the two enumerations.
    CHECK(ctx, filtered.reservedCount + filtered.committedCount > 0);
}

void testEnumerationOptionErrors(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address userEnd = systemMemoryInfo().maximumApplicationAddress + 1;

    RegionEnumerationOptions empty;
    empty.startAddress = 0x20000;
    empty.endAddress = 0x20000;
    auto emptyResult = enumerateRegions(handle.get(), empty);
    REQUIRE(ctx, !emptyResult.hasValue());
    CHECK(ctx, emptyResult.error().code == ErrorCode::InvalidArgument);

    RegionEnumerationOptions zeroLimit;
    zeroLimit.maxRegions = 0;
    auto zeroResult = enumerateRegions(handle.get(), zeroLimit);
    REQUIRE(ctx, !zeroResult.hasValue());
    CHECK(ctx, zeroResult.error().code == ErrorCode::InvalidArgument);

    RegionEnumerationOptions tooHigh;
    tooHigh.startAddress = userEnd;
    auto highResult = enumerateRegions(handle.get(), tooHigh);
    REQUIRE(ctx, !highResult.hasValue());
    CHECK(ctx, highResult.error().code == ErrorCode::InvalidAddress);

    RegionEnumerationOptions limited;
    limited.maxRegions = 3;
    auto limitResult = enumerateRegions(handle.get(), limited);
    REQUIRE(ctx, !limitResult.hasValue());
    CHECK(ctx, limitResult.error().code == ErrorCode::LimitExceeded);

    RegionEnumerationOptions clamped;
    clamped.startAddress = userEnd - session->pageSize();
    clamped.endAddress = ~Address{0};
    auto clampResult = enumerateRegions(handle.get(), clamped);
    REQUIRE_OK(ctx, clampResult);
    REQUIRE(ctx, !clampResult->empty());
    CHECK(ctx, clampResult->back().end() == userEnd);
}

void testProtectSplitsAndMergesRegion(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const TargetBlock dynamic = session->block("dynamic");
    const auto expectedRun = [&](std::uint32_t first, std::uint32_t count, std::uint32_t protect) {
        return ExpectedRegion{dynamic.base + session->pages(first), session->pages(count), RegionState::Committed,
                              protect, dynamic.base, PAGE_READWRITE, RegionType::Private};
    };

    auto before = enumerateAllocation(handle.get(), dynamic.base);
    REQUIRE_OK(ctx, before);
    checkRegions(ctx, before.value(), {expectedRun(0, 4, PAGE_READWRITE)}, "dynamic before");

    TARGET_COMMAND(ctx, session, "protect dynamic 1 1 2", reply);
    CHECK(ctx, reply == "OK old=0x4"); // VirtualProtect reported the previous PAGE_READWRITE.

    auto split = enumerateAllocation(handle.get(), dynamic.base);
    REQUIRE_OK(ctx, split);
    checkRegions(ctx, split.value(),
                 {expectedRun(0, 1, PAGE_READWRITE), expectedRun(1, 1, PAGE_READONLY), expectedRun(2, 2, PAGE_READWRITE)},
                 "dynamic after page 1 -> PAGE_READONLY");

    TARGET_COMMAND(ctx, session, "protect dynamic 1 1 4", restore);
    CHECK(ctx, restore == "OK old=0x2");
    auto merged = enumerateAllocation(handle.get(), dynamic.base);
    REQUIRE_OK(ctx, merged);
    checkRegions(ctx, merged.value(), {expectedRun(0, 4, PAGE_READWRITE)}, "dynamic after restore");
}

void testGuardAndNoAccessChanges(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("dynamic").base;

    TARGET_COMMAND(ctx, session, "protect dynamic 0 4 104", toGuard);
    auto guarded = queryRegion(handle.get(), base);
    REQUIRE_OK(ctx, guarded);
    CHECK(ctx, guarded->protection == (PAGE_READWRITE | PAGE_GUARD));
    CHECK(ctx, guarded->size == session->pages(4));
    CHECK(ctx, guarded->accessibility() == RegionAccessibility::Inaccessible);

    TARGET_COMMAND(ctx, session, "protect dynamic 0 4 1", toNoAccess);
    CHECK(ctx, toNoAccess == "OK old=0x104");
    auto noAccess = queryRegion(handle.get(), base);
    REQUIRE_OK(ctx, noAccess);
    CHECK(ctx, noAccess->protection == static_cast<std::uint32_t>(PAGE_NOACCESS));
    CHECK(ctx, noAccess->accessibility() == RegionAccessibility::Inaccessible);

    TARGET_COMMAND(ctx, session, "protect dynamic 0 4 20", toExecuteRead);
    auto executeRead = queryRegion(handle.get(), base);
    REQUIRE_OK(ctx, executeRead);
    CHECK(ctx, executeRead->protection == static_cast<std::uint32_t>(PAGE_EXECUTE_READ));
    CHECK(ctx, executeRead->accessibility() == RegionAccessibility::Readable);
    CHECK(ctx, protection::isExecutable(executeRead->protection));

    // Allocation protection never changes after the reservation.
    CHECK(ctx, executeRead->allocationProtection == static_cast<std::uint32_t>(PAGE_READWRITE));
}

void testDecommitAndRecommit(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("dynamic").base;
    const auto run = [&](std::uint32_t first, std::uint32_t count, RegionState state, std::uint32_t protect) {
        return ExpectedRegion{base + session->pages(first), session->pages(count), state, protect, base,
                              PAGE_READWRITE, RegionType::Private};
    };

    TARGET_COMMAND(ctx, session, "decommit dynamic 2 2", decommitted);
    auto afterDecommit = enumerateAllocation(handle.get(), base);
    REQUIRE_OK(ctx, afterDecommit);
    checkRegions(ctx, afterDecommit.value(),
                 {run(0, 2, RegionState::Committed, PAGE_READWRITE), run(2, 2, RegionState::Reserved, 0)},
                 "dynamic after decommit of pages 2-3");

    TARGET_COMMAND(ctx, session, "commit dynamic 2 2 2", committed);
    auto afterCommit = enumerateAllocation(handle.get(), base);
    REQUIRE_OK(ctx, afterCommit);
    checkRegions(ctx, afterCommit.value(),
                 {run(0, 2, RegionState::Committed, PAGE_READWRITE), run(2, 2, RegionState::Committed, PAGE_READONLY)},
                 "dynamic after recommit of pages 2-3 as PAGE_READONLY");

    // Committing the reserved block turns its first page into a readable region.
    TARGET_COMMAND(ctx, session, "commit reserved 0 1 4", committedReserved);
    const TargetBlock reserved = session->block("reserved");
    auto reservedRegions = enumerateAllocation(handle.get(), reserved.base);
    REQUIRE_OK(ctx, reservedRegions);
    checkRegions(ctx, reservedRegions.value(),
                 {ExpectedRegion{reserved.base, session->pages(1), RegionState::Committed, PAGE_READWRITE,
                                 reserved.base, PAGE_NOACCESS, RegionType::Private},
                  ExpectedRegion{reserved.base + session->pages(1), session->pages(reserved.pages - 1),
                                 RegionState::Reserved, 0, reserved.base, PAGE_NOACCESS, RegionType::Private}},
                 "reserved after committing page 0");
}

void testReleaseBecomesFree(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("ro").base;

    TARGET_COMMAND(ctx, session, "release ro", released);
    auto region = queryRegion(handle.get(), base);
    REQUIRE_OK(ctx, region);
    CHECK(ctx, region->state == RegionState::Free);
    CHECK(ctx, region->type == RegionType::None);
    CHECK(ctx, region->protection == 0u);
    CHECK(ctx, region->allocationBase == 0u);
    CHECK(ctx, region->accessibility() == RegionAccessibility::NotCommitted);
    CHECK(ctx, region->contains(base));

    auto allocation = enumerateAllocation(handle.get(), base);
    REQUIRE(ctx, !allocation.hasValue());
    CHECK(ctx, allocation.error().code == ErrorCode::InvalidAddress);
}

void testRepeatedEnumerationIsStable(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);

    std::vector<std::vector<MemoryRegion>> baseline;
    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        auto regions = enumerateAllocation(handle.get(), session->block(spec.name).base);
        REQUIRE_OK(ctx, regions);
        baseline.push_back(regions.value());
    }

    const DWORD handlesBefore = [] {
        DWORD count = 0;
        ::GetProcessHandleCount(::GetCurrentProcess(), &count);
        return count;
    }();

    constexpr int kIterations = 25;
    int mismatches = 0;
    for (int i = 0; i < kIterations; ++i) {
        auto full = enumerateRegions(handle.get());
        REQUIRE_OK(ctx, full);
        std::size_t blockIndex = 0;
        for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
            auto regions = enumerateAllocation(handle.get(), session->block(spec.name).base);
            REQUIRE_OK(ctx, regions);
            const auto& expected = baseline[blockIndex++];
            bool same = regions->size() == expected.size();
            for (std::size_t r = 0; same && r < expected.size(); ++r) {
                const MemoryRegion& a = regions.value()[r];
                const MemoryRegion& b = expected[r];
                same = a.baseAddress == b.baseAddress && a.size == b.size && a.state == b.state &&
                       a.protection == b.protection && a.allocationBase == b.allocationBase;
            }
            mismatches += same ? 0 : 1;
        }
    }

    DWORD handlesAfter = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &handlesAfter);
    CHECK(ctx, mismatches == 0);
    CHECK(ctx, handlesAfter == handlesBefore);
}

void testExitedProcess(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const Address base = session->block("rw").base;

    TARGET_COMMAND(ctx, session, "exit 0", exited);
    REQUIRE(ctx, session->waitForExit(5000));

    // The handle is still valid, but the address space is gone.
    auto region = queryRegion(handle.get(), base);
    REQUIRE(ctx, !region.hasValue());
    ctx.note("expected failure: " + region.error().describe());
    CHECK(ctx, region.error().code == ErrorCode::ProcessTerminated);

    auto all = enumerateRegions(handle.get());
    REQUIRE(ctx, !all.hasValue());
    CHECK(ctx, all.error().code == ErrorCode::ProcessTerminated);

    auto allocation = enumerateAllocation(handle.get(), base);
    REQUIRE(ctx, !allocation.hasValue());
    CHECK(ctx, allocation.error().code == ErrorCode::ProcessTerminated);
}

const TestCase kTests[] = {
    {"Protection.Classification", testProtectionClassification},
    {"System.MemoryInfo", testSystemMemoryInfo},
    {"Summary.SyntheticRegions", testSummarizeSyntheticRegions},
    {"Query.ArgumentErrors", testArgumentErrors},
    {"Query.SimpleBlocks", testQuerySimpleBlocks},
    {"Query.InteriorAddress", testQueryInteriorAddress},
    {"Query.InvalidAddress", testQueryInvalidAddress},
    {"Query.AccessRequirements", testAccessRequirements},
    {"Allocation.MixedLayout", testMixedAllocation},
    {"Enumerate.FullAddressSpace", testEnumerateFullAddressSpace},
    {"Enumerate.RangeAndFilter", testEnumerateRangeAndFilter},
    {"Enumerate.OptionErrors", testEnumerationOptionErrors},
    {"Change.ProtectSplitsAndMerges", testProtectSplitsAndMergesRegion},
    {"Change.GuardNoAccessExecute", testGuardAndNoAccessChanges},
    {"Change.DecommitAndRecommit", testDecommitAndRecommit},
    {"Change.ReleaseBecomesFree", testReleaseBecomesFree},
    {"Reliability.RepeatedEnumerationStable", testRepeatedEnumerationIsStable},
    {"Termination.ExitedProcess", testExitedProcess},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    TestEnvironment env;
    env.targetPath = directoryOf(currentExecutablePath()) + L"\\TestTarget.exe";
    std::string filter;

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view argument = argv[i];
        if (argument == L"--target" && i + 1 < argc) {
            env.targetPath = argv[++i];
        } else if (argument == L"--filter" && i + 1 < argc) {
            filter = narrow(argv[++i]);
        } else {
            std::fprintf(stderr, "Usage: MemoryModuleTests.exe [--target <TestTarget.exe>] [--filter <substring>]\n");
            return 2;
        }
    }

    env.targetAvailable = ::GetFileAttributesW(env.targetPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("DAI Module B (Memory Region Inspection) tests\n");
    std::printf("TestTarget: %s%s\n\n", narrow(env.targetPath).c_str(),
                env.targetAvailable ? "" : "  [NOT FOUND - target-based tests will fail]");

    int run = 0;
    int failed = 0;
    for (const TestCase& test : kTests) {
        if (!filter.empty() && std::string_view(test.name).find(filter) == std::string_view::npos) {
            continue;
        }
        ++run;
        std::printf("[ RUN  ] %s\n", test.name);
        TestContext ctx;
        test.function(ctx, env);
        if (ctx.failures() == 0) {
            std::printf("[ PASS ] %s\n", test.name);
        } else {
            ++failed;
            std::printf("[ FAIL ] %s (%d failed checks)\n", test.name, ctx.failures());
        }
    }

    std::printf("\n%d tests run, %d passed, %d failed\n", run, run - failed, failed);
    return failed == 0 && run > 0 ? 0 : 1;
}
