// ProcessModuleTests.cpp - Independent test executable for Module A (Process Management).
//
// No test framework: each test is a function that records failed checks.
// Usage:
//   ProcessModuleTests.exe [--target <path-to-TestTarget.exe>] [--filter <substring>]
// By default TestTarget.exe is expected next to this executable.
// Exit code: 0 when every test passes, 1 otherwise.

#include "dai/process/ProcessConnection.h"
#include "dai/process/ProcessEnumerator.h"
#include "dai/process/ProcessQuery.h"
#include "dai/process/UniqueHandle.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace dai;
using namespace dai::process;
using namespace std::chrono_literals;

namespace {

// ---------------------------------------------------------------- framework

class TestContext {
public:
    void check(bool condition, const char* expression, const char* file, int line) {
        if (!condition) {
            ++failures_;
            std::printf("    CHECK FAILED: %s (%s:%d)\n", expression, file, line);
        }
    }
    void note(const std::string& text) { std::printf("    note: %s\n", text.c_str()); }
    int failures() const { return failures_; }

private:
    int failures_ = 0;
};

#define CHECK(ctx, condition) (ctx).check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

// Stops the current test when the condition fails (later checks would be meaningless).
#define REQUIRE(ctx, condition)                                                    \
    do {                                                                           \
        const bool requireOk_ = static_cast<bool>(condition);                      \
        (ctx).check(requireOk_, #condition, __FILE__, __LINE__);                   \
        if (!requireOk_) {                                                         \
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

std::wstring fileNameOf(const std::wstring& path) {
    const auto separator = path.find_last_of(L"\\/");
    return separator == std::wstring::npos ? path : path.substr(separator + 1);
}

std::wstring directoryOf(const std::wstring& path) {
    const auto separator = path.find_last_of(L"\\/");
    return separator == std::wstring::npos ? std::wstring{L"."} : path.substr(0, separator);
}

bool equalsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    return ::CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                  static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool containsPid(const std::vector<ProcessEntry>& entries, ProcessId pid) {
    for (const ProcessEntry& entry : entries) {
        if (entry.pid == pid) {
            return true;
        }
    }
    return false;
}

DWORD currentHandleCount() {
    DWORD count = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &count);
    return count;
}

void noteError(TestContext& ctx, const std::optional<Error>& error) {
    if (error) {
        ctx.note("last error: " + error->describe());
    }
}

// A PID well above every PID in the snapshot. PIDs are multiples of 4 (the
// kernel ignores the low two bits), so the result is kept 4-aligned.
ProcessId unusedProcessId(const std::vector<ProcessEntry>& entries) {
    ProcessId highest = 0;
    for (const ProcessEntry& entry : entries) {
        if (entry.pid > highest) {
            highest = entry.pid;
        }
    }
    return (highest + 0x10000u) & ~ProcessId{3};
}

// Owns a TestTarget child process. Starts it suspended so tests can connect
// before it can possibly exit (no timing races), then resume() it.
class ChildProcess {
public:
    ChildProcess() = default;
    ChildProcess(ChildProcess&&) noexcept = default;
    ChildProcess& operator=(ChildProcess&&) = delete;
    ~ChildProcess() { terminateIfRunning(); }

    static Result<ChildProcess> launchSuspended(const std::wstring& executable, const std::wstring& arguments) {
        std::wstring commandLine = L"\"" + executable + L"\" " + arguments;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!::CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                              CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
            const auto systemError = static_cast<std::uint32_t>(::GetLastError());
            return Error{ErrorCode::SystemError, systemError, "CreateProcessW(" + narrow(executable) + ")"};
        }
        ChildProcess child;
        child.process_.reset(info.hProcess);
        child.thread_.reset(info.hThread);
        child.pid_ = info.dwProcessId;
        return child;
    }

    ProcessId pid() const { return pid_; }
    HANDLE handle() const { return process_.get(); }
    bool resume() { return ::ResumeThread(thread_.get()) != static_cast<DWORD>(-1); }
    bool terminate(UINT exitCode) {
        return ::TerminateProcess(process_.get(), exitCode) != FALSE &&
               ::WaitForSingleObject(process_.get(), 5000) == WAIT_OBJECT_0;
    }

private:
    void terminateIfRunning() {
        if (process_ && ::WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) {
            ::TerminateProcess(process_.get(), 1);
            ::WaitForSingleObject(process_.get(), 5000);
        }
    }

    UniqueHandle process_;
    UniqueHandle thread_;
    ProcessId pid_ = 0;
};

// ---------------------------------------------------------------- tests

void testUniqueHandleLifetime(TestContext& ctx, const TestEnvironment&) {
    const DWORD before = currentHandleCount();
    {
        UniqueHandle event{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        REQUIRE(ctx, event.valid());
        CHECK(ctx, currentHandleCount() == before + 1);

        UniqueHandle moved{std::move(event)};
        CHECK(ctx, !event.valid()); // NOLINT(bugprone-use-after-move): verifying moved-from state.
        CHECK(ctx, moved.valid());
        CHECK(ctx, currentHandleCount() == before + 1);
    }
    CHECK(ctx, currentHandleCount() == before);

    UniqueHandle invalid{INVALID_HANDLE_VALUE};
    CHECK(ctx, !invalid.valid());

    UniqueHandle released{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    REQUIRE(ctx, released.valid());
    HANDLE raw = released.release();
    CHECK(ctx, !released.valid());
    CHECK(ctx, ::CloseHandle(raw) != FALSE);

    UniqueHandle closed{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    REQUIRE(ctx, closed.valid());
    CHECK(ctx, closed.close().hasValue());
    CHECK(ctx, !closed.valid());
    CHECK(ctx, closed.close().hasValue()); // Closing an empty handle succeeds.
    CHECK(ctx, currentHandleCount() == before);
}

void testEnumerateContainsCurrentProcess(TestContext& ctx, const TestEnvironment&) {
    auto processes = enumerateProcesses();
    REQUIRE(ctx, processes.hasValue());
    CHECK(ctx, processes->size() > 1);

    const ProcessId self = ::GetCurrentProcessId();
    bool found = false;
    for (const ProcessEntry& entry : processes.value()) {
        if (entry.pid == self) {
            found = true;
            CHECK(ctx, equalsIgnoreCase(entry.executableName, fileNameOf(currentExecutablePath())));
            CHECK(ctx, entry.threadCount >= 1);
        }
    }
    CHECK(ctx, found);
}

void testEnumerateAccessible(TestContext& ctx, const TestEnvironment&) {
    auto all = enumerateProcesses();
    auto accessible = enumerateAccessibleProcesses(ProcessAccess::QueryLimited);
    REQUIRE(ctx, all.hasValue());
    REQUIRE(ctx, accessible.hasValue());
    CHECK(ctx, containsPid(accessible.value(), ::GetCurrentProcessId()));
    CHECK(ctx, !containsPid(accessible.value(), 0));
    ctx.note("snapshot: " + std::to_string(all->size()) + " processes, accessible (QueryLimited): " +
             std::to_string(accessible->size()));

    auto invalid = enumerateAccessibleProcesses(static_cast<ProcessAccess>(99));
    REQUIRE(ctx, !invalid.hasValue());
    CHECK(ctx, invalid.error().code == ErrorCode::InvalidArgument);
}

void testFindById(TestContext& ctx, const TestEnvironment&) {
    auto self = findProcessById(::GetCurrentProcessId());
    REQUIRE(ctx, self.hasValue());
    CHECK(ctx, self->pid == ::GetCurrentProcessId());

    auto processes = enumerateProcesses();
    REQUIRE(ctx, processes.hasValue());
    auto missing = findProcessById(unusedProcessId(processes.value()));
    REQUIRE(ctx, !missing.hasValue());
    CHECK(ctx, missing.error().code == ErrorCode::ProcessNotFound);
}

void testFindByName(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 10000");
    REQUIRE(ctx, child.hasValue());

    auto exact = findProcessesByName(L"TestTarget.exe");
    REQUIRE(ctx, exact.hasValue());
    CHECK(ctx, containsPid(exact.value(), child->pid()));

    auto mixedCase = findProcessesByName(L"testTARGET.EXE");
    REQUIRE(ctx, mixedCase.hasValue());
    CHECK(ctx, containsPid(mixedCase.value(), child->pid()));

    auto none = findProcessesByName(L"DaiNoSuchProcess_7f3a.exe");
    REQUIRE(ctx, none.hasValue());
    CHECK(ctx, none->empty());

    auto empty = findProcessesByName(L"");
    REQUIRE(ctx, !empty.hasValue());
    CHECK(ctx, empty.error().code == ErrorCode::InvalidArgument);
}

void testConnectRejectsPidZero(TestContext& ctx, const TestEnvironment&) {
    ProcessConnection connection;
    auto result = connection.connect(0);
    REQUIRE(ctx, !result.hasValue());
    CHECK(ctx, result.error().code == ErrorCode::InvalidArgument);
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
    CHECK(ctx, connection.lastError().has_value());
}

void testConnectNonexistentPid(TestContext& ctx, const TestEnvironment&) {
    auto processes = enumerateProcesses();
    REQUIRE(ctx, processes.hasValue());

    ProcessConnection connection;
    auto result = connection.connect(unusedProcessId(processes.value()));
    REQUIRE(ctx, !result.hasValue());
    CHECK(ctx, result.error().code == ErrorCode::ProcessNotFound);
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
    CHECK(ctx, connection.nativeHandle() == nullptr);
}

void testConnectAccessDenied(TestContext& ctx, const TestEnvironment&) {
    // PID 4 is the System process. A standard (non-elevated) user cannot open it
    // with PROCESS_VM_READ.
    ProcessConnection connection{ProcessConnectionConfig{ProcessAccess::Inspect, false}};
    auto result = connection.connect(4);
    if (result.hasValue()) {
        ctx.note("System process opened (elevated session); AccessDenied path not exercised");
        return;
    }
    ctx.note("expected failure: " + result.error().describe());
    CHECK(ctx, result.error().code == ErrorCode::AccessDenied);
    CHECK(ctx, result.error().systemError == static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
}

void testConnectSelfMetadata(TestContext& ctx, const TestEnvironment&) {
    ProcessConnection connection{ProcessConnectionConfig{ProcessAccess::QueryLimited, true}};
    auto result = connection.connect(::GetCurrentProcessId());
    noteError(ctx, connection.lastError());
    REQUIRE(ctx, result.hasValue());

    const ConnectionStatus status = connection.status();
    CHECK(ctx, status.state == ConnectionState::Connected);
    CHECK(ctx, status.pid == ::GetCurrentProcessId());
    CHECK(ctx, !status.exitCode.has_value());
    CHECK(ctx, connection.nativeHandle() != nullptr);
    CHECK(ctx, !connection.lastError().has_value());

    REQUIRE(ctx, connection.metadata().has_value());
    const ProcessMetadata& metadata = *connection.metadata();
    ctx.note("image path: " + narrow(metadata.imagePath));
    CHECK(ctx, metadata.pid == ::GetCurrentProcessId());
    CHECK(ctx, equalsIgnoreCase(fileNameOf(metadata.imagePath), fileNameOf(currentExecutablePath())));
    CHECK(ctx, metadata.architecture == hostArchitecture());
    CHECK(ctx, !metadata.isWow64);
    CHECK(ctx, metadata.creationTime != 0);

    DWORD expectedSession = 0;
    REQUIRE(ctx, ::ProcessIdToSessionId(::GetCurrentProcessId(), &expectedSession));
    CHECK(ctx, metadata.sessionId == expectedSession);

    auto state = connection.refreshState();
    REQUIRE(ctx, state.hasValue());
    CHECK(ctx, state.value() == ConnectionState::Connected);
}

void testQueryMetadataRejectsNullHandle(TestContext& ctx, const TestEnvironment&) {
    auto result = queryProcessMetadata(nullptr);
    REQUIRE(ctx, !result.hasValue());
    CHECK(ctx, result.error().code == ErrorCode::InvalidArgument);
}

void testStateGuards(TestContext& ctx, const TestEnvironment&) {
    ProcessConnection connection;
    REQUIRE(ctx, connection.connect(::GetCurrentProcessId()).hasValue());

    auto second = connection.connect(::GetCurrentProcessId());
    REQUIRE(ctx, !second.hasValue());
    CHECK(ctx, second.error().code == ErrorCode::AlreadyConnected);
    CHECK(ctx, connection.status().state == ConnectionState::Connected); // Unchanged.

    auto reconfigure = connection.configure(ProcessConnectionConfig{ProcessAccess::Inspect, false});
    REQUIRE(ctx, !reconfigure.hasValue());
    CHECK(ctx, reconfigure.error().code == ErrorCode::AlreadyConnected);

    connection.disconnect();
    connection.disconnect(); // Idempotent.
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
    CHECK(ctx, connection.status().pid == 0);
    CHECK(ctx, connection.nativeHandle() == nullptr);
    CHECK(ctx, !connection.metadata().has_value());
    CHECK(ctx, connection.lastError().has_value()); // Preserved across disconnect.

    auto wait = connection.waitForExit(10ms);
    REQUIRE(ctx, !wait.hasValue());
    CHECK(ctx, wait.error().code == ErrorCode::NotConnected);

    auto state = connection.refreshState();
    REQUIRE(ctx, state.hasValue());
    CHECK(ctx, state.value() == ConnectionState::Disconnected);

    CHECK(ctx, connection.configure(ProcessConnectionConfig{ProcessAccess::Inspect, false}).hasValue());
    CHECK(ctx, connection.config().access == ProcessAccess::Inspect);

    auto badConfig = connection.configure(ProcessConnectionConfig{static_cast<ProcessAccess>(99), false});
    REQUIRE(ctx, !badConfig.hasValue());
    CHECK(ctx, badConfig.error().code == ErrorCode::InvalidArgument);
}

void testMoveTransfersConnection(TestContext& ctx, const TestEnvironment&) {
    ProcessConnection original;
    REQUIRE(ctx, original.connect(::GetCurrentProcessId()).hasValue());
    const NativeHandle handle = original.nativeHandle();

    ProcessConnection moved{std::move(original)};
    CHECK(ctx, moved.status().state == ConnectionState::Connected);
    CHECK(ctx, moved.nativeHandle() == handle);
    CHECK(ctx, moved.metadata().has_value());
    // NOLINTNEXTLINE(bugprone-use-after-move): verifying moved-from state.
    CHECK(ctx, original.status().state == ConnectionState::Disconnected);
    CHECK(ctx, original.nativeHandle() == nullptr);

    ProcessConnection assigned;
    assigned = std::move(moved);
    CHECK(ctx, assigned.nativeHandle() == handle);
    CHECK(ctx, moved.nativeHandle() == nullptr); // NOLINT(bugprone-use-after-move)
}

void testConnectToTestTarget(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 10000");
    REQUIRE(ctx, child.hasValue());

    ProcessConnection connection{ProcessConnectionConfig{ProcessAccess::Inspect, true}};
    auto result = connection.connect(child->pid());
    noteError(ctx, connection.lastError());
    REQUIRE(ctx, result.hasValue());
    REQUIRE(ctx, child->resume());

    CHECK(ctx, connection.status().pid == child->pid());
    REQUIRE(ctx, connection.metadata().has_value());
    CHECK(ctx, equalsIgnoreCase(fileNameOf(connection.metadata()->imagePath), L"TestTarget.exe"));
    CHECK(ctx, connection.metadata()->architecture == ProcessArchitecture::X64);

    auto state = connection.refreshState();
    REQUIRE(ctx, state.hasValue());
    CHECK(ctx, state.value() == ConnectionState::Connected);
}

void testTerminationSelfExit(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 200 --exit-code 42");
    REQUIRE(ctx, child.hasValue());

    ProcessConnection connection;
    REQUIRE(ctx, connection.connect(child->pid()).hasValue());
    REQUIRE(ctx, child->resume());

    auto wait = connection.waitForExit(15s);
    noteError(ctx, connection.lastError());
    REQUIRE(ctx, wait.hasValue());

    const ConnectionStatus status = connection.status();
    CHECK(ctx, status.state == ConnectionState::Terminated);
    REQUIRE(ctx, status.exitCode.has_value());
    CHECK(ctx, *status.exitCode == 42u);

    // Terminated is sticky; the handle stays open until disconnect().
    auto state = connection.refreshState();
    REQUIRE(ctx, state.hasValue());
    CHECK(ctx, state.value() == ConnectionState::Terminated);
    CHECK(ctx, connection.nativeHandle() != nullptr);
    CHECK(ctx, connection.waitForExit(0ms).hasValue());

    auto reconnect = connection.connect(child->pid());
    REQUIRE(ctx, !reconnect.hasValue());
    CHECK(ctx, reconnect.error().code == ErrorCode::AlreadyConnected);

    connection.disconnect();
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
    CHECK(ctx, !connection.status().exitCode.has_value());
}

void testTerminationExternalKill(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 60000");
    REQUIRE(ctx, child.hasValue());

    ProcessConnection connection;
    REQUIRE(ctx, connection.connect(child->pid()).hasValue());
    REQUIRE(ctx, child->resume());
    REQUIRE(ctx, child->terminate(99));

    auto wait = connection.waitForExit(5s);
    REQUIRE(ctx, wait.hasValue());
    REQUIRE(ctx, connection.status().exitCode.has_value());
    CHECK(ctx, *connection.status().exitCode == 99u);
}

void testTerminationDetectedByPolling(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 200 --exit-code 7");
    REQUIRE(ctx, child.hasValue());

    ProcessConnection connection;
    REQUIRE(ctx, connection.connect(child->pid()).hasValue());
    REQUIRE(ctx, child->resume());

    const auto deadline = std::chrono::steady_clock::now() + 15s;
    ConnectionState state = ConnectionState::Connected;
    int polls = 0;
    while (state == ConnectionState::Connected && std::chrono::steady_clock::now() < deadline) {
        auto refreshed = connection.refreshState();
        REQUIRE(ctx, refreshed.hasValue());
        state = refreshed.value();
        ++polls;
        if (state == ConnectionState::Connected) {
            std::this_thread::sleep_for(20ms);
        }
    }
    ctx.note("terminated after " + std::to_string(polls) + " polls");
    CHECK(ctx, state == ConnectionState::Terminated);
    REQUIRE(ctx, connection.status().exitCode.has_value());
    CHECK(ctx, *connection.status().exitCode == 7u);
}

void testConnectAfterExitFails(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 60000");
    REQUIRE(ctx, child.hasValue());
    REQUIRE(ctx, child->terminate(5));

    // The child's handle (held by the test) keeps the exited process object
    // alive, so OpenProcess succeeds but connect() must still refuse it.
    ProcessConnection connection;
    auto result = connection.connect(child->pid());
    REQUIRE(ctx, !result.hasValue());
    ctx.note("expected failure: " + result.error().describe());
    CHECK(ctx, result.error().code == ErrorCode::ProcessTerminated);
    CHECK(ctx, connection.status().state == ConnectionState::Disconnected);
}

void testWaitForExitTimeout(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 60000");
    REQUIRE(ctx, child.hasValue());

    ProcessConnection connection;
    REQUIRE(ctx, connection.connect(child->pid()).hasValue());
    REQUIRE(ctx, child->resume());

    auto wait = connection.waitForExit(50ms);
    REQUIRE(ctx, !wait.hasValue());
    CHECK(ctx, wait.error().code == ErrorCode::Timeout);
    CHECK(ctx, connection.status().state == ConnectionState::Connected);
    REQUIRE(ctx, connection.lastError().has_value());
    CHECK(ctx, connection.lastError()->code == ErrorCode::Timeout);

    auto negative = connection.waitForExit(-1ms);
    REQUIRE(ctx, !negative.hasValue());
    CHECK(ctx, negative.error().code == ErrorCode::InvalidArgument);
}

void testRepeatedConnectNoHandleLeak(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    auto child = ChildProcess::launchSuspended(env.targetPath, L"--exit-after-ms 60000");
    REQUIRE(ctx, child.hasValue());
    REQUIRE(ctx, child->resume());

    constexpr int kCycles = 200;
    ProcessConnection connection{ProcessConnectionConfig{ProcessAccess::Inspect, false}};

    // Warm-up: the first calls may load DLLs or allocate lazily-created handles.
    REQUIRE(ctx, connection.connect(child->pid()).hasValue());
    connection.disconnect();
    REQUIRE(ctx, enumerateProcesses().hasValue());

    const DWORD before = currentHandleCount();
    int failures = 0;
    for (int i = 0; i < kCycles; ++i) {
        if (!connection.connect(child->pid()).hasValue()) {
            ++failures;
            continue;
        }
        auto state = connection.refreshState();
        if (!state.hasValue() || state.value() != ConnectionState::Connected) {
            ++failures;
        }
        connection.disconnect();
    }
    for (int i = 0; i < 20; ++i) {
        if (!enumerateProcesses().hasValue()) {
            ++failures;
        }
    }
    const DWORD after = currentHandleCount();
    ctx.note("handle count before=" + std::to_string(before) + " after=" + std::to_string(after));
    CHECK(ctx, failures == 0);
    CHECK(ctx, after == before);
}

const TestCase kTests[] = {
    {"UniqueHandle.Lifetime", testUniqueHandleLifetime},
    {"Enumerator.ContainsCurrentProcess", testEnumerateContainsCurrentProcess},
    {"Enumerator.AccessibleFilter", testEnumerateAccessible},
    {"Enumerator.FindById", testFindById},
    {"Enumerator.FindByName", testFindByName},
    {"Query.RejectsNullHandle", testQueryMetadataRejectsNullHandle},
    {"Connection.RejectsPidZero", testConnectRejectsPidZero},
    {"Connection.NonexistentPid", testConnectNonexistentPid},
    {"Connection.AccessDenied", testConnectAccessDenied},
    {"Connection.SelfMetadata", testConnectSelfMetadata},
    {"Connection.StateGuards", testStateGuards},
    {"Connection.MoveTransfersOwnership", testMoveTransfersConnection},
    {"Connection.TestTarget", testConnectToTestTarget},
    {"Termination.SelfExit", testTerminationSelfExit},
    {"Termination.ExternalKill", testTerminationExternalKill},
    {"Termination.DetectedByPolling", testTerminationDetectedByPolling},
    {"Termination.ConnectAfterExitFails", testConnectAfterExitFails},
    {"Termination.WaitTimeout", testWaitForExitTimeout},
    {"Reliability.RepeatedConnectNoHandleLeak", testRepeatedConnectNoHandleLeak},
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
            std::fprintf(stderr, "Usage: ProcessModuleTests.exe [--target <TestTarget.exe>] [--filter <substring>]\n");
            return 2;
        }
    }

    env.targetAvailable = ::GetFileAttributesW(env.targetPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("DAI Module A (Process Management) tests\n");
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
