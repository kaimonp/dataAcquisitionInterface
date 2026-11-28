// MonitorTelemetry.cpp - Example application for the unified library (dai.lib).
//
// Attaches to a process, acquires one documented Telemetry record on a
// schedule, and prints each published snapshot until the time runs out or the
// target exits. Everything comes from #include "dai/dai.h" and dai.lib.
//
// Usage: MonitorTelemetry.exe <pid> <telemetry-address-hex> [duration-ms] [interval-ms]
//
// Try it against the controlled test target:
//   1. TestTarget.exe --serve --exit-after-ms 0
//      Note the pid line and "STRUCT Telemetry 0x... 1 40"; then type: live start 10
//   2. MonitorTelemetry.exe <pid> <address> 3000 100
//   3. Type "kill 3" in the TestTarget window and watch the monitor report it.

#include "dai/dai.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

namespace di = dai::interpretation;

// Documented Telemetry layout (40 bytes, alignment 8). See the target's documentation.
std::shared_ptr<const di::StructLayout> telemetryLayout() {
    auto layout = di::StructLayout::create("Telemetry", 40, 8,
                                           {di::scalarField("sequence", di::PrimitiveType::UInt64, 0),
                                            di::scalarField("tick", di::PrimitiveType::UInt64, 8),
                                            di::scalarField("value", di::PrimitiveType::Float64, 16).finite(),
                                            di::scalarField("checksum", di::PrimitiveType::UInt64, 24),
                                            di::scalarField("sequenceEnd", di::PrimitiveType::UInt64, 32)});
    return layout ? std::make_shared<const di::StructLayout>(std::move(layout).value()) : nullptr;
}

// The writer's sequence lock: even and equal at both ends means "not mid-update".
dai::Result<void> sequenceLockConsistent(const dai::Sample& sample) {
    const di::StructValue& telemetry = sample.front();
    const auto sequence = telemetry.find("sequence")->asUnsigned();
    const auto sequenceEnd = telemetry.find("sequenceEnd")->asUnsigned();
    if (*sequence % 2 != 0 || *sequence != *sequenceEnd) {
        return dai::makeError(dai::ErrorCode::ValidationFailed, "telemetry read during an update");
    }
    return {};
}

int fail(const dai::Error& error) {
    std::fprintf(stderr, "error: %s\n", error.describe().c_str());
    return 1;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: MonitorTelemetry.exe <pid> <telemetry-address-hex> [duration-ms] [interval-ms]\n");
        return 2;
    }
    const auto pid = static_cast<dai::process::ProcessId>(std::strtoul(argv[1], nullptr, 10));
    const std::uint64_t address = std::strtoull(argv[2], nullptr, 16);
    const long durationMs = argc > 3 ? std::strtol(argv[3], nullptr, 10) : 3000;
    const long intervalMs = argc > 4 ? std::strtol(argv[4], nullptr, 10) : 100;
    std::printf("dai %s - monitoring pid %u, Telemetry at 0x%llX\n", dai::kVersionString, pid,
                static_cast<unsigned long long>(address));

    auto session = dai::AcquisitionSession::attach(pid);
    if (!session) {
        return fail(session.error());
    }
    std::printf("attached: %ls (%s)\n", session.value()->target().imagePath.c_str(),
                dai::process::toString(session.value()->target().architecture));

    dai::AcquisitionPoint point;
    point.name = "telemetry";
    point.address = address;
    point.layout = telemetryLayout();
    point.interval = std::chrono::milliseconds(intervalMs);
    point.staleAfter = std::chrono::milliseconds(intervalMs * 3);
    point.validate = sequenceLockConsistent;
    point.attemptsPerRun = 3;
    auto channel = session.value()->addPoint(point);
    if (!channel) {
        return fail(channel.error());
    }
    if (auto started = session.value()->start(); !started) {
        return fail(started.error());
    }

    const auto deadline = dai::transport::Clock::now() + std::chrono::milliseconds(durationMs);
    std::uint64_t last = 0;
    while (dai::transport::Clock::now() < deadline) {
        auto next = channel.value()->waitForNewer(last, std::chrono::milliseconds(intervalMs * 5));
        if (!next) {
            if (next.error().code == dai::ErrorCode::ChannelClosed) {
                std::printf("channel closed: %s\n", next.error().describe().c_str());
                break;
            }
            std::printf("no update (%s)\n", next.error().describe().c_str());
            continue;
        }
        const auto& snapshot = next.value();
        last = snapshot.sequence();
        if (snapshot.isValid()) {
            const di::StructValue& telemetry = snapshot.value()->front();
            std::printf("#%llu tick=%llu value=%g\n", static_cast<unsigned long long>(snapshot.sequence()),
                        static_cast<unsigned long long>(*telemetry.find("tick")->asUnsigned()),
                        *telemetry.find("value")->asFloat());
        } else {
            std::printf("#%llu FAILED: %s\n", static_cast<unsigned long long>(snapshot.sequence()),
                        snapshot.error()->describe().c_str());
        }
    }

    const dai::SessionStatus status = session.value()->status();
    std::printf("process: %s", dai::process::toString(status.process.state));
    if (status.process.exitCode) {
        std::printf(" (exit code %u)", *status.process.exitCode);
    }
    const dai::PointStatus& p = status.points.front();
    std::printf("\nruns=%llu successes=%llu failures=%llu suppressed repeats=%llu stopped by failures=%s\n",
                static_cast<unsigned long long>(p.task.runs), static_cast<unsigned long long>(p.task.successes),
                static_cast<unsigned long long>(p.task.failures),
                static_cast<unsigned long long>(p.channel.failuresSuppressed), p.stoppedByFailures ? "yes" : "no");
    return 0;
}
