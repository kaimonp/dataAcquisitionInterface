// TestHarness.h - Module K: shared test framework and TestTarget driver.
//
// Header-only, test code only (never linked into a module library). Provides:
//   - TestContext plus the CHECK / REQUIRE / REQUIRE_OK / REQUIRE_ERROR macros,
//   - runTests(): the common main loop (--target, --filter),
//   - TargetSession: TestTarget.exe --serve driven over stdin/stdout pipes, with
//     protocol-version check, block and structure addresses from the manifest,
//     typed command results and a transcript of every exchanged line,
//   - START_TARGET / TARGET_COMMAND helpers.
#pragma once

#include "dai/common/Result.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace dai::testing {

// ------------------------------------------------------------------ framework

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

struct TestEnvironment {
    std::wstring targetPath;
    bool targetAvailable = false;
};

using TestFunction = void (*)(TestContext&, const TestEnvironment&);

struct TestCase {
    const char* name;
    TestFunction function;
};

// ------------------------------------------------------------------ helpers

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

inline std::string narrow(std::wstring_view text) {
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

inline std::wstring currentExecutablePath() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(length);
    return buffer;
}

inline std::wstring directoryOf(const std::wstring& path) {
    const auto separator = path.find_last_of(L"\\/");
    return separator == std::wstring::npos ? std::wstring{L"."} : path.substr(0, separator);
}

inline std::string hex(std::uint64_t value) {
    char text[2 + 16 + 1];
    std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
    return text;
}

// ------------------------------------------------------------------ timing tolerance
//
// Speed-dependent checks ("finished within X ms", "made at least N runs") are
// scaled by DAI_TEST_TIMING_SCALE (default 1, clamped to 1..20) so slow shared
// machines such as CI runners do not fail them for reasons unrelated to the
// code. Correctness checks (ordering, no overlap, exact grids, nothing torn or
// lost) are never scaled.

inline double timingScale() {
    static const double scale = [] {
        char text[32] = {};
        const DWORD length = ::GetEnvironmentVariableA("DAI_TEST_TIMING_SCALE", text, sizeof(text));
        if (length == 0 || length >= sizeof(text)) {
            return 1.0;
        }
        const double value = std::atof(text);
        return value < 1.0 ? 1.0 : (value > 20.0 ? 20.0 : value);
    }();
    return scale;
}

// An upper time limit, widened by the timing scale.
template <typename Rep, typename Period>
std::chrono::duration<Rep, Period> within(std::chrono::duration<Rep, Period> limit) {
    return std::chrono::duration<Rep, Period>(static_cast<Rep>(static_cast<double>(limit.count()) * timingScale()));
}

// A plain-number upper limit (milliseconds, ratios), widened by the timing scale.
inline double withinValue(double limit) {
    return limit * timingScale();
}

// A minimum amount of progress, lowered by the timing scale (never below 1).
inline std::uint64_t atLeast(std::uint64_t minimum) {
    const auto scaled = static_cast<std::uint64_t>(static_cast<double>(minimum) / timingScale());
    return scaled < 1 ? 1 : scaled;
}

inline DWORD currentHandleCount() {
    DWORD count = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &count);
    return count;
}

// ------------------------------------------------------------------ target session

struct TargetBlock {
    std::uint64_t base = 0;
    std::uint32_t pages = 0;
};

// A documented structure (TestStructures.h) placed in the target: `count`
// elements, `stride` bytes apart, starting at `address`.
struct TargetStruct {
    std::uint64_t address = 0;
    std::uint32_t count = 0;
    std::uint32_t stride = 0;
};

struct LaunchOptions {
    // Safety cap passed as --exit-after-ms; 0 = no cap.
    DWORD exitAfterMs = 60000;
    // How long to wait for READY.
    DWORD readyTimeoutMs = 10000;
    // How long to wait for each command reply.
    DWORD replyTimeoutMs = 10000;
};

// Rights a consumer of Modules B/C holds: region queries + memory reads.
inline constexpr DWORD kInspectAccess = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;

// TestTarget.exe --serve with stdin/stdout redirected to pipes.
class TargetSession {
public:
    static std::unique_ptr<TargetSession> launch(const std::wstring& executable, std::string& error) {
        return launch(executable, LaunchOptions{}, error);
    }

    static std::unique_ptr<TargetSession> launch(const std::wstring& executable, const LaunchOptions& options,
                                                 std::string& error) {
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
        std::wstring commandLine =
            L"\"" + executable + L"\" --serve --exit-after-ms " + std::to_wstring(options.exitAfterMs);
        if (!::CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                              nullptr, nullptr, &startup, &info)) {
            error = "CreateProcessW failed: " + std::to_string(::GetLastError());
            return nullptr;
        }

        // Only the child may hold these ends; otherwise the output pipe never
        // reports end-of-file and the reader thread could not finish.
        inRead.reset();
        outWrite.reset();

        auto session = std::unique_ptr<TargetSession>(new TargetSession());
        session->replyTimeoutMs_ = options.replyTimeoutMs;
        session->process_.reset(info.hProcess);
        ::CloseHandle(info.hThread);
        session->pid_ = info.dwProcessId;
        session->stdinWrite_ = std::move(inWrite);
        session->stdoutRead_ = std::move(outRead);
        session->startReader();

        std::string line;
        for (;;) {
            if (!session->readLine(line, options.readyTimeoutMs, error)) {
                error = "waiting for READY: " + error;
                return nullptr;
            }
            std::istringstream input(line);
            std::string keyword;
            input >> keyword;
            if (keyword == "READY") {
                break;
            }
            if (keyword == "PROTOCOL") {
                input >> session->protocol_;
                if (session->protocol_ != layout::kProtocolVersion) {
                    error = "target speaks protocol " + std::to_string(session->protocol_) + ", harness expects " +
                            std::to_string(layout::kProtocolVersion) + " (rebuild TestTarget)";
                    return nullptr;
                }
            } else if (keyword == "PAGESIZE") {
                input >> session->pageSize_;
            } else if (keyword == "REGION") {
                std::string name, baseText;
                TargetBlock block;
                input >> name >> baseText >> block.pages;
                block.base = std::stoull(baseText, nullptr, 16);
                session->blocks_[name] = block;
            } else if (keyword == "STRUCT") {
                std::string type, addressText;
                TargetStruct placed;
                input >> type >> addressText >> placed.count >> placed.stride;
                placed.address = std::stoull(addressText, nullptr, 16);
                session->structs_[type] = placed;
            } else if (keyword == "ERR") {
                error = "target failed to build its layout: " + line;
                return nullptr;
            }
        }
        if (session->protocol_ == 0) {
            error = "target sent no PROTOCOL line (protocol 1 target; rebuild TestTarget)";
            return nullptr;
        }
        if (session->pageSize_ == 0 || session->blocks_.size() != std::size(layout::kSimpleBlocks) + 1 ||
            session->structs_.size() != 3) {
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
        // The process is gone, so its output pipe is broken and the reader ends.
        if (reader_.joinable()) {
            reader_.join();
        }
    }

    TargetSession(const TargetSession&) = delete;
    TargetSession& operator=(const TargetSession&) = delete;

    DWORD pid() const { return pid_; }
    std::uint32_t protocol() const { return protocol_; }
    std::uint32_t pageSize() const { return pageSize_; }
    std::uint64_t pages(std::uint64_t count) const { return count * pageSize_; }

    TargetBlock block(const std::string& name) const {
        const auto found = blocks_.find(name);
        return found == blocks_.end() ? TargetBlock{} : found->second;
    }

    TargetStruct structure(const std::string& type) const {
        const auto found = structs_.find(type);
        return found == structs_.end() ? TargetStruct{} : found->second;
    }

    // Sends one command and returns the reply line (or an empty string with `error` set).
    std::string command(const std::string& line, std::string& error) {
        transcript_.push_back("> " + line);
        if (!stdinWrite_) {
            error = "target input is closed";
            return {};
        }
        const std::string text = line + "\n";
        DWORD written = 0;
        if (!::WriteFile(stdinWrite_.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
            written != text.size()) {
            error = "WriteFile to target failed: " + std::to_string(::GetLastError());
            transcript_.push_back("! " + error);
            return {};
        }
        std::string reply;
        if (!readLine(reply, replyTimeoutMs_, error)) {
            transcript_.push_back("! " + error);
            return {};
        }
        transcript_.push_back("< " + reply);
        return reply;
    }

    // Typed variant: the text after "OK" on success. An "ERR <code> <text>"
    // reply becomes SystemError carrying the target's Win32 code; a transport
    // problem (pipe closed, timeout) becomes SystemError with code 0.
    Result<std::string> send(const std::string& line) {
        std::string error;
        const std::string reply = command(line, error);
        if (reply.rfind("OK", 0) == 0) {
            return reply.size() > 3 ? reply.substr(3) : std::string{};
        }
        if (reply.rfind("ERR ", 0) == 0) {
            std::istringstream input(reply.substr(4));
            std::uint32_t code = 0;
            input >> code;
            std::string text;
            std::getline(input, text);
            return Error{ErrorCode::SystemError, code, "target refused '" + line + "':" + text};
        }
        return Error{ErrorCode::SystemError, 0,
                     "no reply to '" + line + "': " + (reply.empty() ? error : "unexpected '" + reply + "'")};
    }

    // Closes the target's stdin; a serving target then exits with its exit code.
    void closeInput() { stdinWrite_.reset(); }

    // Exit code once the process has exited; empty while it runs.
    std::optional<DWORD> exitCode() const {
        DWORD code = 0;
        if (!process_ || !::GetExitCodeProcess(process_.get(), &code) || code == STILL_ACTIVE) {
            return std::nullopt;
        }
        return code;
    }

    // Every command sent ("> "), reply received ("< ") and failure ("! ").
    const std::vector<std::string>& transcript() const { return transcript_; }
    std::string transcriptText() const {
        std::string text;
        for (const std::string& line : transcript_) {
            text += "      " + line + "\n";
        }
        return text;
    }

    bool waitForExit(DWORD timeoutMs) const {
        return ::WaitForSingleObject(process_.get(), timeoutMs) == WAIT_OBJECT_0;
    }

    // A handle with exactly the requested rights, like a real consumer would hold.
    ScopedHandle open(DWORD access) const { return ScopedHandle{::OpenProcess(access, FALSE, pid_)}; }

private:
    TargetSession() = default;

    // A dedicated thread blocks on the output pipe and queues complete lines,
    // so a reply is seen as soon as it arrives (no polling, no timer-resolution
    // delay) and readLine can still time out.
    void startReader() {
        reader_ = std::thread([this] {
            char chunk[4096];
            std::string partial;
            for (;;) {
                DWORD read = 0;
                if (!::ReadFile(stdoutRead_.get(), chunk, sizeof(chunk), &read, nullptr) || read == 0) {
                    break; // ERROR_BROKEN_PIPE: the target closed its output (exited).
                }
                partial.append(chunk, read);
                std::lock_guard<std::mutex> lock(mutex_);
                for (auto newline = partial.find('\n'); newline != std::string::npos; newline = partial.find('\n')) {
                    std::string line = partial.substr(0, newline);
                    partial.erase(0, newline + 1);
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    lines_.push_back(std::move(line));
                }
                available_.notify_all();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            outputClosed_ = true;
            available_.notify_all();
        });
    }

    bool readLine(std::string& line, DWORD timeoutMs, std::string& error) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool ready = available_.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                               [this] { return !lines_.empty() || outputClosed_; });
        if (!ready) {
            error = "timed out after " + std::to_string(timeoutMs) + " ms waiting for target output";
            return false;
        }
        if (lines_.empty()) {
            error = "target output closed (process exited)";
            return false;
        }
        line = std::move(lines_.front());
        lines_.pop_front();
        return true;
    }

    ScopedHandle process_;
    ScopedHandle stdinWrite_;
    ScopedHandle stdoutRead_;
    DWORD pid_ = 0;
    std::uint32_t protocol_ = 0;
    std::uint32_t pageSize_ = 0;
    DWORD replyTimeoutMs_ = 10000;
    std::map<std::string, TargetBlock> blocks_;
    std::map<std::string, TargetStruct> structs_;
    std::vector<std::string> transcript_;

    std::thread reader_;
    std::mutex mutex_;
    std::condition_variable available_;
    std::deque<std::string> lines_; // Guarded by mutex_.
    bool outputClosed_ = false;     // Guarded by mutex_.
};

// ------------------------------------------------------------------ runner

// Common main loop. Options: --target <TestTarget.exe> (default: next to the
// test executable), --filter <substring>. Returns the process exit code.
inline int runTests(const char* title, const TestCase* begin, const TestCase* end, int argc, wchar_t* argv[]) {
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
            std::fprintf(stderr, "Usage: <tests>.exe [--target <TestTarget.exe>] [--filter <substring>]\n");
            return 2;
        }
    }

    env.targetAvailable = ::GetFileAttributesW(env.targetPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("%s\n", title);
    if (timingScale() != 1.0) {
        std::printf("Timing tolerance scale: %.1f (DAI_TEST_TIMING_SCALE)\n", timingScale());
    }
    std::printf("TestTarget: %s%s\n\n", narrow(env.targetPath).c_str(),
                env.targetAvailable ? "" : "  [NOT FOUND - target-based tests will fail]");

    int run = 0;
    int failed = 0;
    for (const TestCase* test = begin; test != end; ++test) {
        if (!filter.empty() && std::string_view(test->name).find(filter) == std::string_view::npos) {
            continue;
        }
        ++run;
        std::printf("[ RUN  ] %s\n", test->name);
        TestContext ctx;
        test->function(ctx, env);
        if (ctx.failures() == 0) {
            std::printf("[ PASS ] %s\n", test->name);
        } else {
            ++failed;
            std::printf("[ FAIL ] %s (%d failed checks)\n", test->name, ctx.failures());
        }
    }

    std::printf("\n%d tests run, %d passed, %d failed\n", run, run - failed, failed);
    return failed == 0 && run > 0 ? 0 : 1;
}

} // namespace dai::testing

// ------------------------------------------------------------------ macros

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

// Requires a successful Result; prints its error otherwise.
#define REQUIRE_OK(ctx, result)                                                    \
    do {                                                                           \
        if (!(result).hasValue()) {                                                \
            (ctx).fail(std::string(#result) + " failed: " + (result).error().describe() + \
                       " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")");   \
            return;                                                                \
        }                                                                          \
    } while (false)

// Requires a failed Result with the given ErrorCode.
#define REQUIRE_ERROR(ctx, result, expectedCode)                                   \
    do {                                                                           \
        if ((result).hasValue()) {                                                 \
            (ctx).fail(std::string(#result) + " succeeded; expected " +            \
                       ::dai::toString(expectedCode) + " (" + __FILE__ + ":" +     \
                       std::to_string(__LINE__) + ")");                            \
            return;                                                                \
        }                                                                          \
        if ((result).error().code != (expectedCode)) {                             \
            (ctx).fail(std::string(#result) + ": expected " +                      \
                       ::dai::toString(expectedCode) + ", got " +                  \
                       (result).error().describe() + " (" + __FILE__ + ":" +       \
                       std::to_string(__LINE__) + ")");                            \
        }                                                                          \
    } while (false)

// Launches a target and opens an inspection handle, or fails the test.
#define START_TARGET(ctx, env, session, handle)                                    \
    REQUIRE(ctx, (env).targetAvailable);                                           \
    std::string launchError_;                                                      \
    auto session = ::dai::testing::TargetSession::launch((env).targetPath, launchError_); \
    if (!session) {                                                                \
        (ctx).fail("could not start TestTarget: " + launchError_);                 \
        return;                                                                    \
    }                                                                              \
    ::dai::testing::ScopedHandle handle = session->open(::dai::testing::kInspectAccess); \
    REQUIRE(ctx, handle)

// Sends a command and requires a reply starting with "OK".
#define TARGET_COMMAND(ctx, session, text, reply)                                  \
    std::string reply;                                                             \
    {                                                                              \
        std::string commandError_;                                                 \
        reply = (session)->command(text, commandError_);                           \
        if (reply.rfind("OK", 0) != 0) {                                           \
            (ctx).fail(std::string("target command '") + (text) + "' failed: " +   \
                       (reply.empty() ? commandError_ : reply) + "\n    transcript:\n" + \
                       (session)->transcriptText());                               \
            return;                                                                \
        }                                                                          \
    }
