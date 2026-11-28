// dai consumer check - proves the packaged library works for an independent application.
//
// Nothing here comes from the dai repository except the installed package: no
// test target, no test headers, no build settings. The program starts a copy
// of itself as the target process ("--child"), which keeps a sequence-locked
// Reading record in its own memory, then uses the public API end to end:
//   A attach  B region check  C read  D interpret + validate  E schedule  F consume
// and finally kills the child and checks that the failure is reported and the
// work stops.
//
// <windows.h> is deliberately included first, without NOMINMAX,
// WIN32_LEAN_AND_MEAN or UNICODE, like a typical Windows application.
#include <windows.h>

#include "dai/dai.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

namespace {

namespace di = dai::interpretation;
using std::chrono::milliseconds;

// The record the child publishes (documented layout: 32 bytes, alignment 8).
struct Reading {
    std::uint64_t sequence;    // odd while being written
    std::uint64_t counter;     // increments every update
    double value;              // counter * 0.5
    std::uint64_t sequenceEnd; // equals sequence when stable
};
static_assert(sizeof(Reading) == 32, "documented layout");

// ---------------------------------------------------------------- child: the target process

int runChild() {
    auto* reading = static_cast<volatile Reading*>(
        ::VirtualAlloc(nullptr, sizeof(Reading), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (reading == nullptr) {
        return 3;
    }
    std::atomic<bool> stop{false};
    std::thread writer([reading, &stop] {
        std::uint64_t counter = 0;
        while (!stop) {
            const std::uint64_t odd = reading->sequence + 1;
            reading->sequence = odd;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            ++counter;
            reading->counter = counter;
            reading->value = static_cast<double>(counter) * 0.5;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            reading->sequenceEnd = odd + 1;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            reading->sequence = odd + 1;
            ::Sleep(1);
        }
    });
    std::printf("READY %lu 0x%llX\n", ::GetCurrentProcessId(),
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(reading)));
    std::fflush(stdout);
    char line[64];
    while (std::fgets(line, sizeof(line), stdin) != nullptr) {
    } // Until the parent closes the pipe (or kills this process).
    stop = true;
    writer.join();
    return 0;
}

// ---------------------------------------------------------------- parent: the application

int failed(const char* step, const std::string& detail) {
    std::printf("FAIL  %s: %s\n", step, detail.c_str());
    return 1;
}

void pass(const char* step, const std::string& detail = {}) {
    std::printf("PASS  %s%s%s\n", step, detail.empty() ? "" : ": ", detail.c_str());
}

std::shared_ptr<const di::StructLayout> readingLayout() {
    auto layout = di::StructLayout::create("Reading", sizeof(Reading), alignof(Reading),
                                           {di::scalarField("sequence", di::PrimitiveType::UInt64, 0),
                                            di::scalarField("counter", di::PrimitiveType::UInt64, 8),
                                            di::scalarField("value", di::PrimitiveType::Float64, 16).finite(),
                                            di::scalarField("sequenceEnd", di::PrimitiveType::UInt64, 24)});
    return layout ? std::make_shared<const di::StructLayout>(std::move(layout).value()) : nullptr;
}

// Cross-field rule: not mid-update, and value matches counter.
dai::Result<void> consistent(const dai::Sample& sample) {
    const di::StructValue& r = sample.front();
    const auto sequence = r.find("sequence")->asUnsigned();
    const auto sequenceEnd = r.find("sequenceEnd")->asUnsigned();
    const auto counter = r.find("counter")->asUnsigned();
    const auto value = r.find("value")->asFloat();
    if (*sequence % 2 != 0 || *sequence != *sequenceEnd || *value != static_cast<double>(*counter) * 0.5) {
        return dai::makeError(dai::ErrorCode::ValidationFailed, "reading caught mid-update");
    }
    return {};
}

int runParent(const std::wstring& self) {
    // ---- the package itself
    if (std::string(dai::kVersionString) != EXPECTED_DAI_VERSION) {
        return failed("version", std::string("header says ") + dai::kVersionString + ", find_package said " +
                                     EXPECTED_DAI_VERSION);
    }
    pass("version", dai::kVersionString);

    // ---- start the target (this program, --child) with pipes
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE outRead = nullptr, outWrite = nullptr, inRead = nullptr, inWrite = nullptr;
    if (!::CreatePipe(&outRead, &outWrite, &inheritable, 0) || !::CreatePipe(&inRead, &inWrite, &inheritable, 0)) {
        return failed("pipes", "CreatePipe failed");
    }
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = inRead;
    startup.hStdOutput = outWrite;
    startup.hStdError = outWrite;
    PROCESS_INFORMATION child{};
    std::wstring commandLine = L"\"" + self + L"\" --child";
    if (!::CreateProcessW(self.c_str(), &commandLine[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                          &startup, &child)) {
        return failed("start target", "CreateProcessW failed");
    }
    ::CloseHandle(child.hThread);
    ::CloseHandle(inRead);
    ::CloseHandle(outWrite);

    std::string line;
    char c = 0;
    DWORD got = 0;
    while (line.size() < 200 && ::ReadFile(outRead, &c, 1, &got, nullptr) && got == 1 && c != '\n') {
        line += c;
    }
    unsigned long pid = 0;
    unsigned long long address = 0;
    if (sscanf_s(line.c_str(), "READY %lu 0x%llX", &pid, &address) != 2) {
        ::TerminateProcess(child.hProcess, 1);
        return failed("start target", "unexpected output '" + line + "'");
    }
    pass("start target", "pid " + std::to_string(pid));

    // ---- A: attach
    dai::SessionConfig config;
    config.maxConsecutiveFailures = 5;
    auto session = dai::AcquisitionSession::attach(pid, config);
    if (!session) {
        return failed("attach", session.error().describe());
    }
    pass("attach", "x64 target " + std::to_string(session.value()->target().pid));

    // ---- B + C + D + E: one scheduled acquisition point (region checked by addPoint)
    dai::AcquisitionPoint point;
    point.name = "reading";
    point.address = address;
    point.layout = readingLayout();
    point.interval = milliseconds(5);
    point.staleAfter = milliseconds(250);
    point.validate = consistent;
    point.attemptsPerRun = 3;
    auto channel = session.value()->addPoint(point);
    if (!channel) {
        return failed("add point", channel.error().describe());
    }
    if (auto started = session.value()->start(); !started) {
        return failed("start", started.error().describe());
    }
    pass("add point + start", "region verified, 5 ms schedule");

    // ---- F: consume 20 snapshots
    std::uint64_t last = 0;
    std::uint64_t lastCounter = 0;
    int received = 0;
    while (received < 20) {
        auto next = channel.value()->waitForNewer(last, milliseconds(5000));
        if (!next) {
            return failed("consume", next.error().describe());
        }
        last = next->sequence();
        if (!next->isValid()) {
            continue; // A refused torn sample is allowed; it is never delivered as data.
        }
        if (auto check = consistent(*next->value()); !check) {
            return failed("consume", "inconsistent data delivered");
        }
        const std::uint64_t counter = *next->value()->front().find("counter")->asUnsigned();
        if (counter < lastCounter) {
            return failed("consume", "counter went backwards");
        }
        lastCounter = counter;
        ++received;
    }
    if (channel.value()->freshness(channel.value()->latest()) != dai::transport::Freshness::Fresh) {
        return failed("consume", "latest data not fresh");
    }
    pass("consume", "20 consistent snapshots, counter " + std::to_string(lastCounter));

    // ---- target dies: failure reported once, work stops
    ::TerminateProcess(child.hProcess, 7);
    ::WaitForSingleObject(child.hProcess, 5000);
    for (;;) {
        auto next = channel.value()->waitForNewer(last, milliseconds(5000));
        if (!next) {
            if (next.error().code != dai::ErrorCode::ChannelClosed ||
                next.error().context.find("ProcessTerminated") == std::string::npos) {
                return failed("target exit", next.error().describe());
            }
            break;
        }
        last = next->sequence();
    }
    // The channel closes during the 5th failed run; that run is counted by the
    // task only after it returns. stop() waits for the worker, so the status
    // read afterwards is final (no run in flight).
    if (auto stopped = session.value()->stop(); !stopped) {
        return failed("target exit", "stop: " + stopped.error().describe());
    }
    const dai::SessionStatus status = session.value()->status();
    const dai::PointStatus& p = status.points.front();
    // Exactly 5 consecutive ProcessTerminated runs, coalesced into one failure
    // snapshot (an earlier, refused torn sample may add to the totals).
    const bool terminatedFailures = p.task.lastError && p.task.lastError->code == dai::ErrorCode::ProcessTerminated;
    if (status.process.state != dai::process::ConnectionState::Terminated || status.process.exitCode != 7u ||
        !p.stoppedByFailures || !terminatedFailures || p.task.consecutiveFailures != 5u ||
        p.channel.consecutiveFailures != 5u || p.channel.failuresSuppressed < 4u) {
        return failed("target exit",
                      std::string("process ") + dai::process::toString(status.process.state) + " exit " +
                          (status.process.exitCode ? std::to_string(*status.process.exitCode) : std::string("none")) +
                          ", stoppedByFailures " + (p.stoppedByFailures ? "yes" : "no") + ", task lastError " +
                          (p.task.lastError ? p.task.lastError->describe() : std::string("none")) +
                          ", task consecutiveFailures " + std::to_string(p.task.consecutiveFailures) +
                          ", channel consecutiveFailures " + std::to_string(p.channel.consecutiveFailures) +
                          ", suppressed " + std::to_string(p.channel.failuresSuppressed));
    }
    pass("target exit", "exit code 7 reported, point stopped after 5 failures, consumers told once");
    ::CloseHandle(inWrite);
    ::CloseHandle(outRead);
    ::CloseHandle(child.hProcess);
    std::printf("dai consumer check: PASS\n");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc > 1 && std::wcscmp(argv[1], L"--child") == 0) {
        return runChild();
    }
    wchar_t path[MAX_PATH * 4];
    const DWORD length = ::GetModuleFileNameW(nullptr, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
    return runParent(std::wstring(path, length));
}
